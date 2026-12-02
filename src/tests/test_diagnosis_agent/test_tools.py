"""Fault injection at the actual HTTP boundary and query scope enforcement."""

import json
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace

import httpx
from flowsql_diagnosis_agent.config import Issue, Request
from flowsql_diagnosis_agent.store import Store, fingerprint
from flowsql_diagnosis_agent.tools import Backend, Tools, constrained, includes_filter

ROOT = Path(__file__).resolve().parents[3]


class ToolTest(unittest.IsolatedAsyncioTestCase):
    def test_scope_filter_cannot_be_removed_or_weakened_by_or(self):
        required = {"fid": "latency", "rule": {"type": "range", "value": [10, 20]}}
        other = {"fid": "latency", "rule": {"type": "range", "value": [0, 30]}}
        self.assertTrue(includes_filter([required, other], required))
        self.assertTrue(
            includes_filter([{"op": "and", "filters": [required, other]}], required)
        )
        self.assertFalse(includes_filter([other], required))
        self.assertFalse(
            includes_filter([{"op": "or", "filters": [required, other]}], required)
        )

    async def asyncSetUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.store = Store(
            Path(self.directory.name) / "state.sqlite",
            {"sessions": 10, "messages": 10, "events": 100, "disk_bytes": 10000000},
        )
        self.source = {"source_id": "dns", "source_revision": "current"}
        self.session, _ = self.store.create(
            "alice",
            Request(
                request_id="create",
                text="DNS",
                context={
                    "scopes": {
                        "test": {
                            "source_ref": self.source,
                            "npm_run_id": "run",
                            "dns_ids": [1, 8],
                        }
                    }
                },
            ),
        )
        self.sid, self.run = self.session["session_id"], self.session["run_id"]
        self.session["source_fields"] = {
            fingerprint(self.source): {
                "__npm_run_id": "run-field",
                "dns_id": "id-field",
            }
        }
        with self.store.db:
            self.store.put(self.session)
        self.writes = 0
        self.lost = True
        self.requests = []

        def handler(request):
            body = json.loads(request.content)
            self.requests.append(body)
            if body["name"] == "query":
                self.writes += 1
                if self.lost:
                    raise httpx.ReadError("lost response")
            return httpx.Response(
                200,
                json={
                    "status": "completed",
                    "operation_id": "op",
                    "result_ref": "result",
                },
            )

        self.backend = Backend(
            "http://fixture", "private-token", httpx.MockTransport(handler)
        )
        catalog = []
        for path in [
            "config/agent-data-access/api.schema.json",
            "config/diagnosis-artifacts/api.schema.json",
        ]:
            contract = json.loads((ROOT / path).read_text())
            for tool in contract["tools"]:
                tool["inputSchema"]["definitions"] = {
                    **contract.get("definitions", {}),
                    **tool["inputSchema"].get("definitions", {}),
                }
                catalog.append(tool)
        self.tools = Tools(
            self.store, "alice", self.sid, self.run, self.backend, catalog
        )
        self.arguments = {
            "request_id": "q",
            "source_ref": self.source,
            "workflow": [
                {
                    "type": "filter",
                    "filters": [
                        {
                            "fid": "run-field",
                            "rule": {"type": "comparison", "op": "eq", "value": "run"},
                        },
                        {
                            "fid": "id-field",
                            "rule": {"type": "one of", "value": [1, 8]},
                        },
                    ],
                },
                {"type": "view", "query": [{"op": "raw", "fields": ["id-field"]}]},
            ],
        }

    async def asyncTearDown(self):
        await self.backend.close()
        self.store.close()
        self.directory.cleanup()

    async def test_invalid_arguments_explain_constraint_without_echo(self):
        self.arguments["workflow"][1]["query"] *= 2
        self.arguments["request_id"] = "sensitive-sentinel"
        with self.assertRaises(Issue) as caught:
            await self.tools.call("invalid", "query", self.arguments)
        self.assertEqual(caught.exception.code, "INVALID_TOOL_ARGUMENTS")
        self.assertEqual(
            caught.exception.details,
            {"path": ["workflow", 1, "query"], "constraint": "maxItems", "expected": 1},
        )
        self.assertNotIn("sensitive-sentinel", json.dumps(caught.exception.details))
        self.assertEqual(self.requests, [])

    async def test_query_boundary_enforces_saved_selection_before_any_http(self):
        required = {
            "fid": "id-field",
            "rule": {"type": "comparison", "op": "eq", "value": 1},
        }
        self.session["context"]["scopes"]["test"]["filters"] = [required]
        self.store.put(self.session)
        with self.assertRaises(Issue) as missing:
            await self.tools.call("missing-selection", "query", self.arguments)
        self.assertEqual(missing.exception.code, "SCOPE_VIOLATION")
        original = self.arguments["workflow"][0]["filters"]
        original.append(
            {
                "op": "or",
                "filters": [
                    required,
                    {
                        "fid": "id-field",
                        "rule": {"type": "comparison", "op": "eq", "value": 8},
                    },
                ],
            }
        )
        with self.assertRaises(Issue) as widened:
            await self.tools.call("widened-selection", "query", self.arguments)
        self.assertEqual(widened.exception.code, "SCOPE_VIOLATION")
        self.assertEqual(self.requests, [])
        original[-1] = required
        self.tools.boundary("query", self.arguments)

    async def query_investigation(self, *, limit=80, lost=False, cancel=False):
        from flowsql_diagnosis_agent.runtime import Investigation

        await self.backend.close()
        self.requests.clear()

        def handle(request):
            body = json.loads(request.content)
            self.requests.append(body)
            name = body["name"]
            if name == "query":
                if lost:
                    raise httpx.ReadError("response lost")
                result = {"status": "running", "operation_id": "op"}
            elif name == "get_operation":
                if cancel:
                    self.store.update("alice", self.sid, self.run, state="cancelling")
                result = {"status": "completed", "result_ref": "result"}
            elif name == "read_result":
                result = {
                    "result_ref": "result",
                    "fields": [],
                    "rows": [[None, 8]],
                    "has_more": False,
                }
            elif name == "save_evidence":
                result = {"status": "completed", "evidence_id": "evidence"}
            else:
                self.fail(name)
            return httpx.Response(200, json=result)

        self.backend = Backend("http://fixture", "token", httpx.MockTransport(handle))
        self.tools.backend = self.backend
        return Investigation(
            self.store,
            SimpleNamespace(budget={"seconds": 10, "tool_calls": limit}),
            "alice",
            self.sid,
            self.run,
            self.tools,
            SimpleNamespace(data={"codex": {"pricing": None}}),
            "",
            None,
            model=object(),
        )

    async def test_query_completes_evidence_with_original_identity(self):
        investigation = await self.query_investigation()
        result = await investigation.dispatch(
            "query-call",
            "query_evidence",
            {"request_id": "q", "scope": "test", "raw": ["id-field"]},
        )
        self.assertEqual(result["evidence_id"], "evidence")
        self.assertEqual(result["rows"], [[None, 8]])
        self.assertEqual(investigation.usage["tool_calls"], 4)
        self.assertEqual(
            [r["name"] for r in self.requests],
            ["query", "get_operation", "read_result", "save_evidence"],
        )
        self.assertEqual(
            self.requests[0]["arguments"]["request_id"],
            self.requests[1]["arguments"]["request_id"],
        )
        expanded = self.requests[0]["arguments"]
        self.assertEqual(expanded["source_ref"], self.source)
        self.assertEqual(expanded["workflow"], self.arguments["workflow"])
        self.assertIn(
            {"kind": "evidence_id", "id": "evidence"},
            self.store.get("alice", self.sid)["artifacts"],
        )

    async def test_query_completion_obeys_budget_and_cancellation(self):
        for options, expected, names in [
            (
                {"limit": 3},
                "BUDGET_EXHAUSTED",
                ["query", "get_operation", "read_result"],
            ),
            ({"cancel": True}, "CANCEL_REQUESTED", ["query", "get_operation"]),
        ]:
            with self.subTest(options=options):
                self.store.update("alice", self.sid, self.run, state="running")
                investigation = await self.query_investigation(**options)
                with self.assertRaisesRegex(Issue, expected):
                    await investigation.dispatch(
                        str(options),
                        "query_evidence",
                        {
                            "request_id": str(len(names)),
                            "scope": "test",
                            "raw": ["id-field"],
                        },
                    )
                self.assertEqual([r["name"] for r in self.requests], names)

    async def test_query_lost_response_stops_completion(self):
        investigation = await self.query_investigation(lost=True)
        with self.assertRaisesRegex(Issue, "OPERATION_RECONCILIATION_REQUIRED"):
            await investigation.dispatch(
                "lost-query",
                "query_evidence",
                {"request_id": "q", "scope": "test", "raw": ["id-field"]},
            )
        self.assertEqual([r["name"] for r in self.requests], ["query"])
        self.assertEqual(self.store.operations(self.sid)[0]["state"], "unknown")

    async def test_compact_query_maps_aggregates_without_expanding_scope(self):
        investigation = await self.query_investigation()
        await investigation.dispatch(
            "aggregate",
            "query_evidence",
            {
                "request_id": "counts",
                "scope": "test",
                "aggregates": [["id-field", "count", "n"]],
                "group_by": ["id-field"],
                "conditions": [
                    ["value-field", "is not null", None],
                    ["status-field", "eq", "matched"],
                ],
            },
        )
        arguments = self.requests[0]["arguments"]
        self.assertEqual(arguments["source_ref"], self.source)
        self.assertEqual(
            arguments["workflow"][0]["filters"][:2],
            self.arguments["workflow"][0]["filters"],
        )
        self.assertEqual(
            arguments["workflow"][0]["filters"][2:],
            [
                {"fid": "value-field", "rule": {"type": "is not null"}},
                {
                    "fid": "status-field",
                    "rule": {"type": "comparison", "op": "eq", "value": "matched"},
                },
            ],
        )
        self.assertEqual(
            arguments["workflow"][1]["query"],
            [
                {
                    "op": "aggregate",
                    "groupBy": ["id-field"],
                    "measures": [
                        {"field": "id-field", "agg": "count", "asFieldKey": "n"}
                    ],
                }
            ],
        )

    async def test_compact_query_rejects_unknown_scope_and_mixed_shape(self):
        investigation = await self.query_investigation()
        for arguments, code in [
            (
                {"request_id": "q", "scope": "outside", "raw": ["id-field"]},
                "SCOPE_REQUIRED",
            ),
            (
                {
                    "request_id": "q",
                    "scope": "test",
                    "raw": ["id-field"],
                    "aggregates": [["id-field", "count", "n"]],
                },
                "INVALID_TOOL_ARGUMENTS",
            ),
        ]:
            with self.subTest(code=code), self.assertRaisesRegex(Issue, code):
                await investigation.dispatch("invalid", "query_evidence", arguments)
        self.assertEqual(self.requests, [])

    async def test_lost_response_reconciles_original_identity(self):
        with self.assertRaisesRegex(Issue, "OPERATION_RECONCILIATION_REQUIRED"):
            await self.tools.call("call", "query", self.arguments)
        original = json.loads(self.store.operations(self.sid)[0]["arguments"])[
            "request_id"
        ]
        result = await self.tools.call("call", "query", self.arguments)
        self.assertEqual(result["result_ref"], "result")
        self.assertEqual(self.writes, 1)
        self.assertEqual(
            self.requests[-1],
            {"name": "get_operation", "arguments": {"request_id": original}},
        )
        self.assertEqual(self.store.operations(self.sid)[0]["state"], "completed")

    async def test_scope_cannot_hide_in_disjunction(self):
        self.arguments["workflow"][0]["filters"] = [
            {"op": "or", "filters": self.arguments["workflow"][0]["filters"]}
        ]
        with self.assertRaisesRegex(Issue, "SCOPE_VIOLATION"):
            await self.tools.call("bad", "query", self.arguments)
        self.assertEqual(self.writes, 0)

    async def test_cancel_prevents_new_operations(self):
        self.store.update("alice", self.sid, self.run, state="cancelling")
        with self.assertRaisesRegex(Issue, "CANCEL_REQUESTED"):
            await self.tools.call("late", "query", self.arguments)
        self.assertEqual(self.writes, 0)

    async def test_alias_conflict_and_outside_reference(self):
        self.lost = False
        await self.tools.call("a", "query", self.arguments)
        self.arguments["limit"] = 1
        with self.assertRaisesRegex(Issue, "REQUEST_CONFLICT"):
            await self.tools.call("b", "query", self.arguments)
        with self.assertRaisesRegex(Issue, "REFERENCE_OUTSIDE_SESSION"):
            await self.tools.call("c", "get_evidence", {"evidence_id": "other-session"})

    async def test_unknown_write_not_found_is_never_replayed(self):
        with self.assertRaisesRegex(Issue, "OPERATION_RECONCILIATION_REQUIRED"):
            await self.tools.call("lost", "query", self.arguments)
        await self.backend.close()
        self.backend = Backend(
            "http://fixture",
            "token",
            httpx.MockTransport(
                lambda request: httpx.Response(
                    404, json={"error": {"code": "NOT_FOUND"}}
                )
            ),
        )
        self.tools.backend = self.backend
        with self.assertRaisesRegex(Issue, "OPERATION_RECONCILIATION_REQUIRED"):
            await self.tools.reconcile_all()
        self.assertEqual(self.writes, 1)

    async def test_report_conflict_preserves_expected_revision(self):
        session = self.store.get("alice", self.sid)
        session["artifacts"].append({"kind": "report_id", "id": "report"})
        session["report_revisions"] = {"report": 1}
        with self.store.db:
            self.store.put(session)
        # Schema-valid report taken from the current public definition, with no evidence claims.
        report = {
            "title": "事实与缺口",
            "context": {
                "revision": "a",
                "purpose": "test",
                "observation": "historical",
            },
            "evidence_ids": [],
            "blocks": [],
            "findings": [],
            "author": {"kind": "model"},
        }
        with self.assertRaisesRegex(Issue, "REPORT_REVISION_REQUIRED"):
            self.tools.boundary(
                "save_report",
                {
                    "request_id": "edit",
                    "report_id": "report",
                    "expected_revision": 2,
                    "report": report,
                },
            )
        await self.backend.close()
        self.backend = Backend(
            "http://fixture",
            "token",
            httpx.MockTransport(
                lambda request: httpx.Response(
                    409, json={"error": {"code": "REVISION_CONFLICT"}}
                )
            ),
        )
        self.tools.backend = self.backend
        with self.assertRaisesRegex(Issue, "REVISION_CONFLICT"):
            await self.tools.call(
                "edit",
                "save_report",
                {
                    "request_id": "edit",
                    "report_id": "report",
                    "expected_revision": 1,
                    "report": report,
                },
            )
        self.assertEqual(
            json.loads(self.store.operations(self.sid)[0]["arguments"])[
                "expected_revision"
            ],
            1,
        )

    async def test_rejected_description_reaches_model_without_success_projection(self):
        from flowsql_diagnosis_agent.runtime import model_result

        with self.assertRaises(Issue) as rejected:
            await self.tools.call(
                "wrong-source",
                "describe_source",
                {"source_ref": self.source | {"source_revision": "outside"}},
            )
        self.assertEqual(rejected.exception.code, "SCOPE_REQUIRED")
        response = {"error": {"code": rejected.exception.code}}
        self.assertEqual(model_result("describe_source", response), response)
        self.assertEqual(self.requests, [])
        self.assertEqual(self.store.operations(self.sid), [])

    def test_model_projection_preserves_meaning(self):
        from flowsql_diagnosis_agent.runtime import model_result

        original = {
            "description": {
                "fields": [{"field_id": "latency"}],
                "semantics": {
                    "context": {
                        "binding": {"duplicate": "x" * 10000},
                        "reference_context": [
                            {
                                "document": {"other_source": "y" * 10000},
                                "exact_reference": "related@1",
                            }
                        ],
                        "revision": 1,
                    },
                    "structure": {"duplicate": "x" * 10000},
                    "description": {
                        "document": {
                            "unit": {
                                "origin": "producer",
                                "state": "declared",
                                "value": "ns",
                            },
                            "null_meaning": {
                                "origin": "producer",
                                "state": "declared",
                                "value": "unknown, never zero",
                            },
                            "zero": {
                                "origin": "producer",
                                "state": "declared",
                                "value": 0,
                            },
                            "unknown": {
                                "origin": "producer",
                                "state": "unknown",
                                "value": None,
                            },
                            "local": {
                                "origin": "human",
                                "state": "declared",
                                "value": "local definition",
                            },
                        }
                    },
                    "gaps": [{"reason": "identity unknown"}],
                    "basis": {"source_revision": "exact"},
                },
            }
        }
        result = model_result("describe_source", original)
        document = result["description"]["semantics"]["description"]["document"]
        self.assertEqual(document["unit"], "ns")
        self.assertEqual(document["zero"], 0)
        self.assertEqual(
            document["unknown"],
            {"origin": "producer", "state": "unknown", "value": None},
        )
        self.assertEqual(document["local"]["origin"], "human")
        self.assertEqual(
            result["description"]["fields"], original["description"]["fields"]
        )
        self.assertEqual(
            result["description"]["semantics"]["gaps"],
            original["description"]["semantics"]["gaps"],
        )
        self.assertGreater(len(json.dumps(original)), 5 * len(json.dumps(result)))
        self.assertIn(
            "document",
            original["description"]["semantics"]["context"]["reference_context"][0],
        )

    def test_result_projection_retains_exact_values_and_basis(self):
        from flowsql_diagnosis_agent.runtime import model_result

        original = {
            "basis": {
                "source": {
                    "source_ref": self.source,
                    "description": {"repeated": "x" * 10000},
                },
                "effective_workflow": self.arguments["workflow"],
                "observed_source": {"source_revision": "current"},
            },
            "integrity_header": "x" * 10000,
            "row_json": ["[null,0]"],
            "rows": [[None, {"type": "int64", "value": "0"}]],
            "fields": [{"field_id": "a"}, {"field_id": "b"}],
            "content_sha256": "canonical-sha",
            "total_rows": 1,
            "has_more": False,
        }
        projected = model_result("read_result", original)
        self.assertEqual(projected["rows"], original["rows"])
        self.assertEqual(
            projected["basis"]["effective_workflow"],
            original["basis"]["effective_workflow"],
        )
        self.assertEqual(projected["basis"]["source"]["source_ref"], self.source)
        self.assertEqual(projected["content_sha256"], "canonical-sha")
        self.assertNotIn("integrity_header", projected)
        self.assertIn("integrity_header", original)

    def test_missing_run_bound(self):
        self.assertFalse(
            constrained(
                [
                    {
                        "op": "or",
                        "filters": [
                            {
                                "fid": "run",
                                "rule": {
                                    "type": "comparison",
                                    "op": "eq",
                                    "value": "a",
                                },
                            },
                            {
                                "fid": "run",
                                "rule": {
                                    "type": "comparison",
                                    "op": "eq",
                                    "value": "b",
                                },
                            },
                        ],
                    }
                ],
                "run",
                ["a"],
            )
        )


if __name__ == "__main__":
    unittest.main()
