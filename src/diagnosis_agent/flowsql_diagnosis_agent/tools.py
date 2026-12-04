"""Controlled HTTP tools with a durable intent ledger and no blind mutation retry."""

from __future__ import annotations

import copy
import json
import re

import httpx
import jsonschema

from .config import Issue
from .context import add_binding, source_binding
from .store import encode, fingerprint

ACCESS_WRITES = {"query", "submit_analysis", "derive_result", "correlate_results"}
ARTIFACT_WRITES = {"save_evidence", "save_report", "save_selection", "export_report"}
WRITES = ACCESS_WRITES | ARTIFACT_WRITES
OPERATION_ACTIVE = {"queued", "running", "cancelling"}
AUTH_ERRORS = {
    "UNAUTHORIZED",
    "FORBIDDEN",
    "AUTHENTICATION_REQUIRED",
    "PERMISSION_DENIED",
    "CREDENTIAL_UNAVAILABLE",
}


class Backend:
    def __init__(self, url, token, transport=None):
        self.token = token
        self.client = httpx.AsyncClient(
            base_url=url,
            timeout=httpx.Timeout(35, connect=3),
            follow_redirects=False,
            trust_env=False,
            transport=transport,
        )

    async def request(self, name=None, arguments=None):
        try:
            async with self.client.stream(
                "GET" if name is None else "POST",
                "/data-access/tools" if name is None else "/data-access/call",
                json=None
                if name is None
                else {"name": name, "arguments": arguments or {}},
                headers={
                    "Authorization": "Bearer " + self.token,
                    "Accept": "application/json",
                },
            ) as response:
                content = bytearray()
                async for chunk in response.aiter_bytes():
                    content.extend(chunk)
                    if len(content) > 1048576:
                        raise Issue("UPSTREAM_RESPONSE_LIMIT", 502)
                result = json.loads(content)
                if response.status_code >= 400:
                    code = result.get("error", {}).get("code", "UPSTREAM_UNAVAILABLE")
                    if not isinstance(code, str) or not re.fullmatch(
                        "[A-Z_]{1,80}", code
                    ):
                        code = "UPSTREAM_UNAVAILABLE"
                    if response.status_code in (401, 403):
                        raise Issue("AUTHORIZATION_REQUIRED", 403)
                    raise Issue(code, response.status_code)
                if not isinstance(result, dict):
                    raise Issue("UPSTREAM_PROTOCOL_ERROR", 502)
                return result
        except (httpx.HTTPError, ValueError):
            raise Issue("UPSTREAM_UNAVAILABLE", 503) from None

    async def close(self):
        await self.client.aclose()


def includes_filter(filters, required):
    """Require an unchanged conjunct; every OR arm must imply the same constraint."""
    return any(
        item == required
        or (item.get("op") == "and" and includes_filter(item["filters"], required))
        or (
            item.get("op") == "or"
            and item["filters"]
            and all(includes_filter([part], required) for part in item["filters"])
        )
        for item in filters
    )


def input_schema(schema):
    """Keep only referenced definitions, avoiding repeated unrelated output schemas."""
    schema = copy.deepcopy(schema)
    definitions = schema.pop("definitions", {})
    needed = {}

    def visit(value):
        if isinstance(value, dict):
            reference = value.get("$ref", "")
            if reference.startswith("#/definitions/"):
                name = reference.split("/")[-1]
                if name not in needed:
                    needed[name] = definitions[name]
                    visit(needed[name])
            for item in value.values():
                visit(item)
        elif isinstance(value, list):
            for item in value:
                visit(item)

    visit(schema)
    if needed:
        schema["definitions"] = needed
    return schema


class Tools:
    def __init__(self, store, principal, sid, run, backend, catalog):
        self.store, self.principal, self.sid, self.run = store, principal, sid, run
        self.backend = backend
        self.catalog = {
            item["name"]: {**item, "inputSchema": input_schema(item["inputSchema"])}
            for item in catalog
        }

    def session(self):
        return self.store.get(self.principal, self.sid)

    def remember(self, result):
        session = self.session()
        for key in (
            "result_ref",
            "operation_id",
            "evidence_id",
            "report_id",
            "selection_id",
            "lease_id",
        ):
            if isinstance(result.get(key), str):
                reference = {"kind": key, "id": result[key]}
                if key == "report_id" and "revision" in result:
                    reference["revision"] = result["revision"]
                if reference not in session["artifacts"]:
                    session["artifacts"].append(reference)
        self.store.put(session)

    def boundary(self, name, arguments):
        session = self.session()
        if session["run_id"] != self.run or session["state"] == "cancelling":
            raise Issue("CANCEL_REQUESTED")
        if name not in self.catalog:
            raise Issue("TOOL_NOT_ALLOWED", 403)
        error = jsonschema.exceptions.best_match(
            jsonschema.Draft4Validator(self.catalog[name]["inputSchema"]).iter_errors(
                arguments
            )
        )
        if error is not None:
            raise Issue(
                "INVALID_TOOL_ARGUMENTS",
                400,
                {
                    "path": list(error.absolute_path),
                    "constraint": error.validator,
                    "expected": error.validator_value,
                },
            )
        context = session["context"]
        if (
            name == "list_sources"
            and arguments.get("domain_id", context["domain_id"]) != context["domain_id"]
        ):
            raise Issue("FORBIDDEN", 403)
        if name == "query":
            if fingerprint(arguments["source_ref"]) not in session.get(
                "source_fields", {}
            ):
                raise Issue("DESCRIBE_SOURCE_REQUIRED", 400)
            bindings = [
                b
                for b in context["source_bindings"]
                if b["source_ref"]["source_id"] == arguments["source_ref"]["source_id"]
            ]
            current = [
                b for b in bindings if b["source_ref"] == arguments["source_ref"]
            ]
            if bindings and not current:
                raise Issue("SOURCE_BINDING_STALE", 409)
            filters = [
                f
                for node in arguments["workflow"]
                if node["type"] == "filter"
                for f in node["filters"]
            ]
            if current and not any(
                all(includes_filter(filters, f) for f in b["constraints"])
                for b in current
            ):
                raise Issue("FOCUS_VIOLATION", 403)
        if name in {"preflight_analysis", "submit_analysis"} and arguments[
            "operation_ref"
        ] not in context["focus"].get("analysis_refs", []):
            raise Issue("ANALYSIS_AUTHORIZATION_REQUIRED", 403)
        for key in (
            "result_ref",
            "left_result_ref",
            "right_result_ref",
            "evidence_id",
            "report_id",
            "selection_id",
            "operation_id",
            "lease_id",
        ):
            if key not in arguments:
                continue
            kind = (
                "result_ref" if key in {"left_result_ref", "right_result_ref"} else key
            )
            known = {
                item["id"] for item in session["artifacts"] if item["kind"] == kind
            }
            known.update(b[kind] for b in context["selection_bindings"] if kind in b)
            if kind == "selection_id":
                known.update(context["focus"]["selection_refs"])
            if arguments[key] not in known:
                raise Issue("REFERENCE_OUTSIDE_SESSION", 403)
        evidence_ids = arguments.get("input_evidence_ids", [])
        if name == "save_report":
            report = arguments["report"]
            evidence_ids = [*evidence_ids, *report.get("evidence_ids", [])]
        known_evidence = {
            item["id"] for item in session["artifacts"] if item["kind"] == "evidence_id"
        }
        known_evidence.update(b["evidence_id"] for b in context["selection_bindings"])
        if not set(evidence_ids) <= known_evidence:
            raise Issue("REFERENCE_OUTSIDE_SESSION", 403)
        if name == "save_report" and arguments.get("report_id"):
            current = session.get("report_revisions", {}).get(arguments["report_id"])
            if current != arguments["expected_revision"]:
                raise Issue("REPORT_REVISION_REQUIRED", 409)

    def alias(self, alias):
        for item in self.store.operations(self.sid):
            args = json.loads(item["arguments"])
            if item["run_id"] == self.run and alias in (
                item["alias"],
                args.get("request_id"),
            ):
                return args.get("request_id")
        raise Issue("REQUEST_OUTSIDE_SESSION", 403)

    def project(self, record, result=None, error=None):
        name = record["tool"]
        arguments = json.loads(record["arguments"])
        status = (
            "running"
            if result is None
            else result.get("status", "completed")
            if name in WRITES
            else "completed"
        )
        if status == "cancelling":
            status = "running"
        elif status == "reconcile_required":
            status = "interrupted"
        if error is not None:
            status = "interrupted" if error.status >= 500 else "failed"
        references = [
            {
                "kind": key,
                "id": result[key],
                **(
                    {"revision": result["revision"]}
                    if key == "report_id" and "revision" in result
                    else {}
                ),
            }
            for key in (
                "operation_id",
                "result_ref",
                "evidence_id",
                "report_id",
                "selection_id",
            )
            if result and isinstance(result.get(key), str)
        ]
        details = {
            "tool": name,
            "call_id": record["call_id"],
            "arguments": arguments,
            "timing": "client_observed",
            "phase": "request"
            if result is None
            else "operation"
            if name in WRITES
            else "response",
        }
        if result is not None:
            details.update(
                result_status=result.get("status"),
                operation_id=result.get("operation_id"),
                failure_code=result.get("error_code"),
                result_unconfirmed=result.get("status") == "reconcile_required",
            )
        if error is not None:
            details["failure_code"] = error.code
        session = self.session()
        activity = self.store.activity(
            session,
            "tool:" + record["call_id"],
            "tool",
            status,
            name,
            self.catalog[name].get("description", name),
            references,
            details,
            run_id=record["run_id"],
            context_revision=record["context_revision"],
        )
        if name == "save_evidence" and status == "completed" and result is not None:
            self.store.activity(
                session,
                "evidence:" + result["evidence_id"],
                "evidence",
                "completed",
                "已保存证据",
                "供后续判断与复核引用",
                references,
                {"tool_activity_id": activity["activity_id"]},
                run_id=record["run_id"],
                context_revision=record["context_revision"],
            )
        return activity

    def checked(self, record, result):
        state = (
            "running"
            if result.get("status") in OPERATION_ACTIVE
            else "unknown"
            if result.get("status") == "reconcile_required"
            else "completed"
        )
        self.store.db.execute(
            "UPDATE operations SET state=?,result=? WHERE sid=? AND run_id=? AND call_id=?",
            (state, encode(result), self.sid, record["run_id"], record["call_id"]),
        )
        self.remember(result)
        self.project(record, result)
        return state

    def observe_operation(self, arguments, result):
        for record in self.store.operations(self.sid):
            if record["tool"] not in WRITES:
                continue
            request = json.loads(record["arguments"])
            if arguments.get("request_id") == request["request_id"] or (
                arguments.get("operation_id") is not None
                and json.loads(record["result"] or "{}").get("operation_id")
                == arguments["operation_id"]
            ):
                self.checked(record, result)
                break

    async def reconcile(self, record, cancelling=False):
        name = record["tool"]
        args = json.loads(record["arguments"])
        if name not in WRITES:
            # Reads may be repeated; lease/cancel uncertainty is not silently replayed.
            if name in {
                "acquire_result_lease",
                "release_result_lease",
                "cancel_operation",
                "cancel_artifact_export",
            }:
                raise Issue("OPERATION_RECONCILIATION_REQUIRED")
            result = await self.backend.request(name, args)
        else:
            check = (
                "get_operation" if name in ACCESS_WRITES else "get_artifact_operation"
            )
            try:
                result = await self.backend.request(
                    check, {"request_id": args["request_id"]}
                )
            except Issue as error:
                if error.code == "NOT_FOUND":
                    raise Issue("OPERATION_RECONCILIATION_REQUIRED") from None
                raise
            if cancelling and result.get("status") in OPERATION_ACTIVE:
                cancel = (
                    "cancel_operation"
                    if name in ACCESS_WRITES
                    else "cancel_artifact_export"
                    if name == "export_report"
                    else None
                )
                if cancel:
                    await self.backend.request(
                        cancel, {"operation_id": result["operation_id"]}
                    )
                    result = await self.backend.request(
                        check, {"request_id": args["request_id"]}
                    )
        with self.store.db:
            state = self.checked(record, result)
        if state == "running":
            raise Issue("OPERATION_STILL_RUNNING")
        if state == "unknown":
            raise Issue("OPERATION_RECONCILIATION_REQUIRED")
        return result

    async def reconcile_all(self, cancelling=False):
        for record in self.store.operations(self.sid, unfinished=True):
            await self.reconcile(record, cancelling)

    async def call(self, call_id, name, arguments):
        arguments = copy.deepcopy(arguments)
        self.boundary(name, arguments)
        previous = next(
            (
                r
                for r in self.store.operations(self.sid)
                if r["run_id"] == self.run and r["call_id"] == call_id
            ),
            None,
        )
        if previous:
            return (
                json.loads(previous["result"])
                if previous["state"] == "completed"
                else await self.reconcile(previous)
            )
        alias = arguments.get("request_id")
        if name in WRITES:
            arguments["request_id"] = "da." + self.run + "." + fingerprint(alias)[:20]
            other = next(
                (
                    r
                    for r in self.store.operations(self.sid)
                    if r["run_id"] == self.run
                    and r["alias"] == alias
                    and r["tool"] in WRITES
                ),
                None,
            )
            if other:
                if other["tool"] != name or other["arguments"] != encode(arguments):
                    raise Issue("REQUEST_CONFLICT")
                return (
                    json.loads(other["result"])
                    if other["state"] == "completed"
                    else await self.reconcile(other)
                )
        elif alias is not None:
            arguments["request_id"] = self.alias(alias)
        record = {
            "tool": name,
            "arguments": encode(arguments),
            "call_id": call_id,
            "run_id": self.run,
            "context_revision": self.session()["context_revision"],
        }
        with self.store.db:
            self.store.db.execute(
                "INSERT INTO operations VALUES(?,?,?,?,?,?,?,?,?)",
                (
                    self.sid,
                    self.run,
                    call_id,
                    alias,
                    name,
                    encode(arguments),
                    "prepared",
                    None,
                    self.session()["context_revision"],
                ),
            )
            session = self.session()
            self.store.event(
                session,
                "TOOL_CALL_START",
                {
                    "tool": name,
                    "call_id": call_id,
                    "context_revision": session["context_revision"],
                },
            )
            self.project(record)
        try:
            result = await self.backend.request(name, arguments)
        except Issue as error:
            with self.store.db:
                self.store.db.execute(
                    "UPDATE operations SET state=?,result=? WHERE sid=? AND run_id=? AND call_id=?",
                    (
                        "unknown" if error.status >= 500 else "completed",
                        encode({"error": {"code": error.code}}),
                        self.sid,
                        self.run,
                        call_id,
                    ),
                )
                activity = self.project(record, error=error)
                self.store.event(
                    self.session(),
                    "TOOL_CALL_END",
                    {
                        "tool": name,
                        "call_id": call_id,
                        "status": activity["status"],
                        "error": error.code,
                    },
                )
            if error.status >= 500:
                raise Issue("OPERATION_RECONCILIATION_REQUIRED") from None
            raise
        with self.store.db:
            state = (
                "running"
                if name in WRITES and result.get("status") in OPERATION_ACTIVE
                else "completed"
            )
            if name in WRITES and result.get("status") == "reconcile_required":
                state = "unknown"
            self.store.db.execute(
                "UPDATE operations SET state=?,result=? WHERE sid=? AND run_id=? AND call_id=?",
                (state, encode(result), self.sid, self.run, call_id),
            )
            self.remember(result)
            session = self.session()
            if name == "describe_source":
                session.setdefault("source_fields", {})[
                    fingerprint(arguments["source_ref"])
                ] = {f["name"]: f["field_id"] for f in result["description"]["fields"]}
                if not any(
                    b["source_ref"]["source_id"] == arguments["source_ref"]["source_id"]
                    for b in session["context"]["source_bindings"]
                ):
                    add_binding(
                        session["context"],
                        source_binding(
                            {
                                "source_ref": arguments["source_ref"],
                                "description": result["description"],
                            },
                            [],
                            "discovery",
                        ),
                    )
            if name == "get_report":
                session.setdefault("report_revisions", {})[result["report_id"]] = (
                    result["revision"]
                )
            self.store.event(
                session,
                "TOOL_CALL_END",
                {
                    "tool": name,
                    "call_id": call_id,
                    "status": result.get("status", "completed"),
                },
            )
            self.project(record, result)
            if name in {
                "get_operation",
                "get_artifact_operation",
                "cancel_operation",
                "cancel_artifact_export",
            }:
                self.observe_operation(arguments, result)
        if state == "unknown":
            raise Issue("OPERATION_RECONCILIATION_REQUIRED")
        return result
