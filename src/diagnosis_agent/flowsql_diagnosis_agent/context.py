"""Question, authorized domain and source-specific focus are separate contracts."""

from __future__ import annotations

import copy
import json
from functools import lru_cache
from pathlib import Path

import jsonschema
from pydantic import BaseModel, ConfigDict, Field, ValidationError, field_validator

from .config import Issue, validate_filters
from .store import encode, fingerprint


class StrictInput(BaseModel):
    model_config = ConfigDict(extra="forbid", strict=True)


class SourceReference(StrictInput):
    source_id: str = Field(min_length=1, max_length=1024)
    source_revision: str = Field(min_length=1, max_length=1024)


class FocusInput(StrictInput):
    question: str | None = Field(default=None, min_length=1, max_length=16384)
    time: dict | None = None
    entities: list[dict] = Field(default_factory=list, max_length=128)
    selection_refs: list[str] = Field(default_factory=list, max_length=32)
    analysis_refs: list[str] = Field(default_factory=list, max_length=32)


class HandoffInput(StrictInput):
    source_ref: SourceReference
    filters: list[dict] = Field(default_factory=list, max_length=256)
    workflow: list[dict] | None = None
    limit: int | None = Field(default=None, ge=0)
    offset: int | None = Field(default=None, ge=0)
    revision: str | None = Field(default=None, min_length=1, max_length=128)
    chart: dict | None = None
    role: str = Field(default="focus", min_length=1, max_length=128)

    @field_validator("filters")
    @classmethod
    def filters_valid(cls, value):
        validate_filters(value)
        return value


class ContextInput(StrictInput):
    domain_id: str | None = Field(default=None, min_length=1, max_length=1024)
    focus: FocusInput | None = None
    handoffs: list[HandoffInput] = Field(default_factory=list, max_length=16)


def parse_context(value):
    try:
        if len(encode(value or {}).encode()) > 32768:
            raise ValueError("context exceeds 32 KiB")
        return ContextInput.model_validate({} if value is None else value)
    except (ValidationError, ValueError):
        raise Issue("INVALID_CONTEXT", 422) from None


@lru_cache(maxsize=1)
def query_schema():
    root = Path(__file__).parent / "resources"
    if not root.exists():
        root = Path(__file__).resolve().parents[3]
    contract = json.loads(
        (root / "config/agent-data-access/api.schema.json").read_text()
    )
    return next(t["inputSchema"] for t in contract["tools"] if t["name"] == "query")


def workflow_filters(workflow):
    return [
        f
        for node in workflow
        for f in node.get("filters", [])
        if node["type"] == "filter"
    ]


def source_binding(source, constraints, role):
    binding = {
        "source_ref": copy.deepcopy(source["source_ref"]),
        "constraints": copy.deepcopy(constraints),
        "role": role,
    }
    binding["binding_id"] = "binding:" + fingerprint(binding)
    basis = source["description"].get("semantics", {}).get("basis")
    binding["description_refs"] = [copy.deepcopy(basis)] if basis is not None else []
    return binding


def add_binding(context, binding):
    source_id = binding["source_ref"]["source_id"]
    if binding["role"] != "discovery":
        context["source_bindings"] = [
            b
            for b in context["source_bindings"]
            if b["source_ref"]["source_id"] != source_id or b["role"] != "discovery"
        ]
    for index, previous in enumerate(context["source_bindings"]):
        if (
            previous["source_ref"]["source_id"] == source_id
            and previous["role"] == binding["role"]
        ):
            context["source_bindings"][index] = binding
            return
    context["source_bindings"].append(binding)


async def prepare_context(value, question, backend, previous=None):
    """Validate requested focus using the authenticated backend; never accept grants."""
    requested = parse_context(value)
    domains = (await backend.request("list_access_domains"))["domains"]
    if not domains:
        raise Issue("DOMAIN_UNAVAILABLE", 422)
    domain_id = requested.domain_id or (previous["domain_id"] if previous else None)
    if domain_id is None:
        if len(domains) != 1:
            raise Issue("DOMAIN_REQUIRED", 422)
        domain_id = domains[0]["domain_id"]
    if domain_id not in {domain["domain_id"] for domain in domains}:
        raise Issue("FORBIDDEN", 403)
    if previous and domain_id != previous["domain_id"]:
        raise Issue("DOMAIN_CHANGE_REQUIRES_NEW_SESSION", 409)
    context = (
        copy.deepcopy(previous)
        if previous
        else {
            "domain_id": domain_id,
            "revision": 0,
            "focus": {"question": question, "entities": [], "selection_refs": []},
            "source_bindings": [],
            "selection_bindings": [],
        }
    )
    if value is None and previous is not None:
        return context
    context["revision"] += 1
    if requested.focus is not None:
        patch = requested.focus.model_dump(exclude_unset=True, exclude_none=True)
        context["focus"].update(patch)
        if "time" in requested.focus.model_fields_set and requested.focus.time is None:
            context["focus"].pop("time", None)
    for requested_handoff in requested.handoffs:
        handoff = requested_handoff.model_dump(exclude_none=True)
        source = await backend.request(
            "describe_source", {"source_ref": handoff["source_ref"]}
        )
        constraints = copy.deepcopy(handoff["filters"])
        if "workflow" in handoff:
            query = {
                "request_id": "validate-handoff",
                **{
                    key: handoff[key]
                    for key in ("source_ref", "workflow", "limit", "offset")
                    if key in handoff
                },
            }
            if not jsonschema.Draft4Validator(query_schema()).is_valid(query):
                raise Issue("INVALID_HANDOFF", 422)
            constraints.extend(workflow_filters(handoff["workflow"]))
        fields = {field["field_id"] for field in source["description"]["fields"]}

        def validate_fields(filters, known=fields):
            for item in filters:
                if "op" in item:
                    validate_fields(item["filters"])
                elif item["fid"] not in known:
                    raise Issue("HANDOFF_FIELD_CHANGED", 409)

        validate_fields(constraints)
        aliases = set()
        for node in handoff.get("workflow", []):
            if node["type"] == "view":
                view = node["query"][0]
                if view["op"] == "raw":
                    referenced = view["fields"]
                elif view["op"] == "aggregate" and all(
                    isinstance(group, str) for group in view["groupBy"]
                ):
                    referenced = [
                        *view["groupBy"],
                        *(
                            m["field"]
                            for m in view["measures"]
                            if m["field"] != "*" or m["agg"] != "count"
                        ),
                    ]
                    aliases.update(m["asFieldKey"] for m in view["measures"])
                else:
                    raise Issue("UNSUPPORTED_HANDOFF", 422)
                if not set(referenced) <= fields:
                    raise Issue("HANDOFF_FIELD_CHANGED", 409)
            elif node["type"] == "sort" and not set(node["by"]) <= fields | aliases:
                raise Issue("HANDOFF_FIELD_CHANGED", 409)
        constraints = list({encode(item): item for item in constraints}.values())
        add_binding(context, source_binding(source, constraints, handoff["role"]))
        context["handoffs"] = [
            item
            for item in context.get("handoffs", [])
            if item["source_ref"]["source_id"] != handoff["source_ref"]["source_id"]
            or item["role"] != handoff["role"]
        ]
        context["handoffs"].append(handoff)
    selection_roles = {"selection:" + ref for ref in context["focus"]["selection_refs"]}
    context["source_bindings"] = [
        b
        for b in context["source_bindings"]
        if not b["role"].startswith("selection:")
        or b["role"].split("/", 1)[0] in selection_roles
    ]
    selection_bindings = []
    for selection_id in context["focus"]["selection_refs"]:
        selection = await backend.request(
            "get_selection", {"selection_id": selection_id}
        )
        evidence = await backend.request(
            "get_evidence", {"evidence_id": selection["evidence_id"], "limit": 1}
        )

        def bind_inputs(basis, role):
            if "calculation" in basis:
                bind_inputs(basis["calculation"]["input_basis"], role + "/input")
            elif "correlation" in basis:
                for index, item in enumerate(basis["correlation"]["inputs"]):
                    bind_inputs(
                        item["basis"], role + ("/left" if index == 0 else "/right")
                    )
            else:
                constraints = workflow_filters(basis["effective_workflow"]["workflow"])
                add_binding(context, source_binding(basis["source"], constraints, role))

        bind_inputs(evidence["basis"], "selection:" + selection_id)
        selection_bindings.append(
            {
                key: copy.deepcopy(selection[key])
                for key in ("selection_id", "evidence_id", "report_id", "field_lineage")
                if key in selection
            }
        )
    context["selection_bindings"] = selection_bindings
    if len(encode(context).encode()) > 65536:
        raise Issue("CONTEXT_LIMIT", 413)
    return context
