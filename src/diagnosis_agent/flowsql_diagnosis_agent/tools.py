"""Controlled HTTP tools with a durable intent ledger and no blind mutation retry."""

from __future__ import annotations

import copy
import json
import re

import httpx
import jsonschema

from .config import Issue
from .store import encode, fingerprint

ACCESS_WRITES = {"query", "submit_analysis", "derive_result"}
ARTIFACT_WRITES = {"save_evidence", "save_report", "save_selection", "export_report"}
WRITES = ACCESS_WRITES | ARTIFACT_WRITES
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


def constrained(filters, field, values):
    """A conjunction implies a bound only if one conjunct enforces it; all OR arms must."""
    for item in filters:
        if item.get("op") == "and" and constrained(item["filters"], field, values):
            return True
        if (
            item.get("op") == "or"
            and item["filters"]
            and all(constrained([part], field, values) for part in item["filters"])
        ):
            return True
        if item.get("fid") != field:
            continue
        rule = item["rule"]
        if (
            rule["type"] == "comparison"
            and rule.get("op") == "eq"
            and rule.get("value") in values
        ):
            return True
        if (
            rule["type"] == "one of"
            and rule.get("value")
            and set(rule["value"]) <= set(values)
        ):
            return True
    return False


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
        scopes = session["context"].get("scopes", {})
        if name in {
            "query",
            "describe_source",
            "preflight_analysis",
            "submit_analysis",
        }:
            allowed = [
                s for s in scopes.values() if s["source_ref"] == arguments["source_ref"]
            ]
            if not allowed:
                raise Issue("SCOPE_REQUIRED", 403)
            if name == "query":
                fields = session.get("source_fields", {}).get(
                    fingerprint(arguments["source_ref"])
                )
                if fields is None:
                    raise Issue("DESCRIBE_SOURCE_REQUIRED", 400)
                filters = [
                    f
                    for node in arguments["workflow"]
                    if node["type"] == "filter"
                    for f in node["filters"]
                ]
                if not any(
                    constrained(filters, fields["__npm_run_id"], [s["npm_run_id"]])
                    and (
                        not s.get("dns_ids")
                        or constrained(filters, fields["dns_id"], s["dns_ids"])
                    )
                    and all(includes_filter(filters, f) for f in s.get("filters", []))
                    for s in allowed
                ):
                    raise Issue("SCOPE_VIOLATION", 403)
            if name in {"preflight_analysis", "submit_analysis"} and arguments[
                "operation_ref"
            ] not in session["context"].get("analyses", []):
                raise Issue("ANALYSIS_AUTHORIZATION_REQUIRED", 403)
        for key in (
            "result_ref",
            "evidence_id",
            "report_id",
            "selection_id",
            "operation_id",
            "lease_id",
        ):
            if key not in arguments:
                continue
            known = {item["id"] for item in session["artifacts"] if item["kind"] == key}
            known.update(session["context"].get(key + "s", []))
            if arguments[key] not in known:
                raise Issue("REFERENCE_OUTSIDE_SESSION", 403)
        evidence_ids = arguments.get("input_evidence_ids", [])
        if name == "save_report":
            report = arguments["report"]
            evidence_ids = [*evidence_ids, *report.get("evidence_ids", [])]
        known_evidence = {
            item["id"] for item in session["artifacts"] if item["kind"] == "evidence_id"
        }
        known_evidence.update(session["context"].get("evidence_ids", []))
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
            if cancelling and result.get("status") in {
                "queued",
                "running",
                "cancel_requested",
            }:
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
        state = (
            "running"
            if result.get("status") in {"queued", "running", "cancel_requested"}
            else "completed"
        )
        with self.store.db:
            self.store.db.execute(
                "UPDATE operations SET state=?,result=? WHERE sid=? AND run_id=? AND call_id=?",
                (state, encode(result), self.sid, record["run_id"], record["call_id"]),
            )
            self.remember(result)
        if state == "running":
            raise Issue("OPERATION_STILL_RUNNING")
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
        with self.store.db:
            self.store.db.execute(
                "INSERT INTO operations VALUES(?,?,?,?,?,?,?,?)",
                (
                    self.sid,
                    self.run,
                    call_id,
                    alias,
                    name,
                    encode(arguments),
                    "prepared",
                    None,
                ),
            )
            session = self.session()
            self.store.event(
                session, "TOOL_CALL_START", {"tool": name, "call_id": call_id}
            )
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
            if error.status >= 500:
                raise Issue("OPERATION_RECONCILIATION_REQUIRED") from None
            raise
        with self.store.db:
            state = (
                "running"
                if name in WRITES
                and result.get("status") in {"queued", "running", "cancel_requested"}
                else "completed"
            )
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
        return result
