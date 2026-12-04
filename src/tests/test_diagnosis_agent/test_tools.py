"""Fault injection at the actual HTTP boundary and query scope enforcement."""

import json
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace

import httpx
from flowsql_diagnosis_agent.config import Control, Issue, Request
from flowsql_diagnosis_agent.store import Store, fingerprint
from flowsql_diagnosis_agent.tools import Backend, Tools, includes_filter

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
        self.context = {
            "domain_id": "owned",
            "revision": 1,
            "focus": {"question": "DNS", "entities": [], "selection_refs": []},
            "selection_bindings": [],
            "source_bindings": [
                {
                    "binding_id": "selected",
                    "source_ref": self.source,
                    "role": "focus",
                    "description_refs": [],
                    "constraints": [
                        {
                            "fid": "run-field",
                            "rule": {"type": "comparison", "op": "eq", "value": "run"},
                        },
                        {
                            "fid": "id-field",
                            "rule": {"type": "one of", "value": [1, 8]},
                        },
                    ],
                }
            ],
        }
        self.session, _ = self.store.create(
            "alice", Request(request_id="create", text="DNS"), self.context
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
        self.session["context"]["source_bindings"][0]["constraints"].append(required)
        self.store.put(self.session)
        with self.assertRaises(Issue) as missing:
            await self.tools.call("missing-selection", "query", self.arguments)
        self.assertEqual(missing.exception.code, "FOCUS_VIOLATION")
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
        self.assertEqual(widened.exception.code, "FOCUS_VIOLATION")
        self.assertEqual(self.requests, [])
        original[-1] = required
        self.tools.boundary("query", self.arguments)

    async def query_investigation(
        self,
        *,
        limit=80,
        lost=False,
        cancel=False,
        pause=False,
        initial_status="running",
        checked_status="completed",
    ):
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
                result = {"status": initial_status, "operation_id": "op"}
            elif name == "get_operation":
                if cancel:
                    self.store.update("alice", self.sid, self.run, state="cancelling")
                if pause:
                    self.store.control(
                        "alice",
                        self.sid,
                        "pause",
                        Control(request_id="pause", expected_context_revision=1),
                    )
                result = {"status": checked_status, "result_ref": "result"}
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
            SimpleNamespace(
                budget={"seconds": 10, "tool_calls": limit},
                data_policy="Fixture data only",
            ),
            "alice",
            self.sid,
            self.run,
            self.tools,
            SimpleNamespace(data={"codex": {"pricing": None}}),
            __import__(
                "flowsql_diagnosis_agent.skills", fromlist=["SkillRegistry"]
            ).SkillRegistry(ROOT),
            None,
            model=object(),
        )

    async def read_batch(self, intervention=None):
        import asyncio

        from flowsql_diagnosis_agent.config import Message
        from langchain_core.messages import AIMessage

        investigation = await self.query_investigation()
        await self.backend.close()
        ready, release = asyncio.Event(), asyncio.Event()
        active, peak = 0, 0
        described = []

        async def handle(request):
            nonlocal active, peak
            body = json.loads(request.content)
            if body["name"] == "list_access_domains":
                return httpx.Response(200, json={"domains": [{"domain_id": "owned"}]})
            self.assertEqual(body["name"], "describe_source")
            reference = body["arguments"]["source_ref"]
            described.append(reference["source_id"])
            active += 1
            peak = max(peak, active)
            if len(described) == 4:
                ready.set()
            try:
                await release.wait()
                return httpx.Response(
                    200,
                    json={
                        "source_ref": reference,
                        "description": {
                            "fields": [{"name": "customer", "field_id": "f0"}]
                        },
                    },
                )
            finally:
                active -= 1

        self.backend = Backend("http://fixture", "token", httpx.MockTransport(handle))
        self.tools.backend = self.backend
        calls = [
            {
                "id": str(i),
                "name": "describe_source",
                "args": {
                    "source_ref": {
                        "source_id": "extra-" + str(i),
                        "source_revision": "current",
                    }
                },
            }
            for i in range(5)
        ]
        task = asyncio.create_task(
            investigation.run_tools(
                {"messages": [AIMessage(content="", tool_calls=calls)]}
            )
        )
        try:
            await asyncio.wait_for(ready.wait(), 1)
            if intervention == "steer":
                self.store.enqueue(
                    "alice",
                    self.sid,
                    Message(
                        request_id="focus",
                        text="客户 A",
                        expected_context_revision=1,
                        context={"focus": {"entities": [{"customer": "A"}]}},
                    ),
                )
            elif intervention == "pause":
                self.store.control(
                    "alice",
                    self.sid,
                    "pause",
                    Control(request_id="pause", expected_context_revision=1),
                )
        finally:
            release.set()
            if not ready.is_set():
                await task
        if intervention == "pause":
            with self.assertRaisesRegex(Issue, "PAUSE_REQUESTED"):
                await task
        else:
            await task
        self.assertEqual(active, 0)
        self.assertEqual(peak, 4)
        self.assertEqual(len(described), 4 if intervention else 5)
        operations = [
            r for r in self.store.operations(self.sid) if r["tool"] == "describe_source"
        ]
        self.assertTrue(
            all(
                r["state"] == "completed" and r["context_revision"] == 1
                for r in operations
            )
        )
        state = self.store.get("alice", self.sid)
        self.assertEqual(len(state["context"]["source_bindings"]), len(described) + 1)
        if intervention == "steer":
            self.assertEqual(state["context_revision"], 2)
            self.assertEqual(state["context"]["focus"]["entities"], [{"customer": "A"}])
        else:
            self.assertEqual(state["context_revision"], 1)

    async def test_independent_reads_overlap_with_bounded_parallelism(self):
        await self.read_batch()

    async def test_read_group_applies_steering_only_after_all_inflight_reads(self):
        await self.read_batch("steer")

    async def test_pause_finishes_read_group_without_scheduling_next_group(self):
        await self.read_batch("pause")

    async def test_read_errors_and_budget_leave_no_background_tasks(self):
        import asyncio

        from langchain_core.messages import AIMessage

        investigation = await self.query_investigation(limit=2)
        await self.backend.close()
        active, completed, peak = 0, 0, 0

        async def handle(request):
            nonlocal active, completed, peak
            active += 1
            peak = max(peak, active)
            try:
                await asyncio.sleep(0.02)
                completed += 1
                return httpx.Response(
                    200,
                    json={
                        "description": {
                            "fields": [{"name": "customer", "field_id": "f0"}]
                        }
                    },
                )
            finally:
                active -= 1

        self.backend = Backend("http://fixture", "token", httpx.MockTransport(handle))
        self.tools.backend = self.backend
        calls = [
            {
                "id": str(i),
                "name": "describe_source",
                "args": {
                    "source_ref": {
                        "source_id": "budget-" + str(i),
                        "source_revision": "current",
                    }
                },
            }
            for i in range(4)
        ]
        with self.assertRaisesRegex(Issue, "BUDGET_EXHAUSTED"):
            await investigation.run_tools(
                {"messages": [AIMessage(content="", tool_calls=calls)]}
            )
        self.assertEqual((active, completed, peak), (0, 2, 2))
        self.assertEqual(investigation.usage["tool_calls"], 2)
        self.assertEqual(len(self.store.operations(self.sid)), 2)

    async def test_parallel_permission_failure_waits_for_started_reads(self):
        import asyncio

        from langchain_core.messages import AIMessage

        investigation = await self.query_investigation()
        await self.backend.close()
        active, completed = 0, 0

        async def handle(request):
            nonlocal active, completed
            identity = json.loads(request.content)["arguments"]["source_ref"][
                "source_id"
            ]
            active += 1
            try:
                await asyncio.sleep(0.02)
                completed += 1
                if identity == "denied":
                    return httpx.Response(403, json={"error": {"code": "FORBIDDEN"}})
                return httpx.Response(
                    200,
                    json={
                        "description": {
                            "fields": [{"name": "customer", "field_id": "f0"}]
                        }
                    },
                )
            finally:
                active -= 1

        self.backend = Backend("http://fixture", "token", httpx.MockTransport(handle))
        self.tools.backend = self.backend
        calls = [
            {
                "id": identity,
                "name": "describe_source",
                "args": {
                    "source_ref": {"source_id": identity, "source_revision": "current"}
                },
            }
            for identity in ("one", "denied", "three", "four", "unstarted")
        ]
        with self.assertRaisesRegex(Issue, "AUTHORIZATION_REQUIRED"):
            await investigation.run_tools(
                {"messages": [AIMessage(content="", tool_calls=calls)]}
            )
        self.assertEqual((active, completed), (0, 4))
        operations = self.store.operations(self.sid)
        self.assertEqual(len(operations), 4)
        self.assertEqual(self.store.operations(self.sid, unfinished=True), [])
        denied = next(item for item in operations if item["call_id"] == "denied")
        self.assertEqual(
            json.loads(denied["result"]), {"error": {"code": "AUTHORIZATION_REQUIRED"}}
        )
        activities = self.store.activities("alice", self.sid)["items"]
        self.assertEqual(
            sorted(item["status"] for item in activities),
            ["completed", "completed", "completed", "failed"],
        )
        self.assertEqual(
            next(item for item in activities if item["status"] == "failed")["details"][
                "failure_code"
            ],
            "AUTHORIZATION_REQUIRED",
        )

    async def test_cancel_parallel_reads_waits_for_all_children(self):
        import asyncio

        from langchain_core.messages import AIMessage

        investigation = await self.query_investigation()
        await self.backend.close()
        active = 0
        ready, release = asyncio.Event(), asyncio.Event()

        async def handle(request):
            nonlocal active
            active += 1
            if active == 4:
                ready.set()
            try:
                await release.wait()
                return httpx.Response(200, json={"description": {"fields": []}})
            finally:
                active -= 1

        self.backend = Backend("http://fixture", "token", httpx.MockTransport(handle))
        self.tools.backend = self.backend
        calls = [
            {
                "id": str(i),
                "name": "describe_source",
                "args": {
                    "source_ref": {
                        "source_id": "cancel-" + str(i),
                        "source_revision": "current",
                    }
                },
            }
            for i in range(5)
        ]
        task = asyncio.create_task(
            investigation.run_tools(
                {"messages": [AIMessage(content="", tool_calls=calls)]}
            )
        )
        try:
            await asyncio.wait_for(ready.wait(), 1)
            self.store.control(
                "alice",
                self.sid,
                "cancel",
                Control(request_id="cancel", expected_context_revision=1),
            )
            task.cancel()
            with self.assertRaises(asyncio.CancelledError):
                await task
            self.assertEqual(active, 0)
            self.assertEqual(len(self.store.operations(self.sid)), 4)
        finally:
            release.set()
            if not task.done():
                task.cancel()
                await asyncio.gather(task, return_exceptions=True)

    async def test_same_source_and_dependent_queries_are_serial(self):
        import asyncio

        from langchain_core.messages import AIMessage

        investigation = await self.query_investigation()
        await self.backend.close()
        active, peak, descriptions, writes = 0, 0, 0, 0
        reference = {"source_id": "orders", "source_revision": "current"}

        async def handle(request):
            nonlocal active, peak, descriptions, writes
            body = json.loads(request.content)
            name = body["name"]
            active += 1
            peak = max(peak, active)
            try:
                await asyncio.sleep(0.01)
                if name == "describe_source":
                    descriptions += 1
                    result = {
                        "description": {
                            "fields": [{"name": "customer", "field_id": "f0"}]
                        }
                    }
                elif name == "query":
                    self.assertEqual(descriptions, 2)
                    writes += 1
                    result = {
                        "status": "completed",
                        "operation_id": "op-" + str(writes),
                        "result_ref": "result-" + str(writes),
                    }
                elif name == "read_result":
                    result = {
                        "result_ref": body["arguments"]["result_ref"],
                        "fields": [],
                        "rows": [],
                        "has_more": False,
                    }
                elif name == "save_evidence":
                    result = {
                        "status": "completed",
                        "evidence_id": "evidence-" + str(writes),
                    }
                else:
                    self.fail(name)
                return httpx.Response(200, json=result)
            finally:
                active -= 1

        self.backend = Backend("http://fixture", "token", httpx.MockTransport(handle))
        self.tools.backend = self.backend
        calls = [
            {
                "id": "describe-" + str(i),
                "name": "describe_source",
                "args": {"source_ref": reference},
            }
            for i in range(2)
        ]
        calls += [
            {
                "id": "query-" + str(i),
                "name": "query_evidence",
                "args": {
                    "request_id": "q" + str(i),
                    "source_ref": reference,
                    "raw": ["f0"],
                },
            }
            for i in range(2)
        ]
        await investigation.run_tools(
            {"messages": [AIMessage(content="", tool_calls=calls)]}
        )
        self.assertEqual((active, peak, writes), (0, 1, 2))
        self.assertEqual(self.store.operations(self.sid, unfinished=True), [])

    async def test_query_completes_evidence_with_original_identity(self):
        investigation = await self.query_investigation()
        result = await investigation.dispatch(
            "query-call",
            "query_evidence",
            {"request_id": "q", "source_ref": self.source, "raw": ["id-field"]},
        )
        self.assertEqual(result["evidence_id"], "evidence")
        evidence = [
            item
            for item in self.store.activities("alice", self.sid)["items"]
            if item["kind"] == "evidence"
        ]
        self.assertEqual(len(evidence), 1)
        self.assertEqual(evidence[0]["status"], "completed")
        self.assertIn(
            {"kind": "evidence_id", "id": "evidence"}, evidence[0]["references"]
        )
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
        self.assertEqual(self.store.operations(self.sid)[0]["context_revision"], 1)

    async def test_pause_finishes_inflight_query_and_preserves_evidence(self):
        investigation = await self.query_investigation(pause=True)
        result = await investigation.dispatch(
            "inflight",
            "query_evidence",
            {"request_id": "q", "source_ref": self.source, "raw": ["id-field"]},
        )
        self.assertEqual(result["evidence_id"], "evidence")
        self.assertEqual(self.store.get("alice", self.sid)["state"], "pausing")
        self.assertEqual(
            [r["name"] for r in self.requests],
            ["query", "get_operation", "read_result", "save_evidence"],
        )
        self.assertEqual(self.store.operations(self.sid, unfinished=True), [])
        with self.assertRaisesRegex(Issue, "PAUSE_REQUESTED"):
            investigation.check_boundary()

    async def test_pause_with_unknown_write_requires_reconciliation(self):
        from flowsql_diagnosis_agent.server import Service

        with self.assertRaisesRegex(Issue, "OPERATION_RECONCILIATION_REQUIRED"):
            await self.tools.call("lost-pause", "query", self.arguments)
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
        self.store.control(
            "alice",
            self.sid,
            "pause",
            Control(request_id="pause", expected_context_revision=1),
        )
        service = Service(SimpleNamespace(), self.store, None, None)
        await service.finish_control(
            "alice",
            self.sid,
            self.run,
            self.tools,
            SimpleNamespace(usage={}, waiting=None),
            "pause",
        )
        state = self.store.get("alice", self.sid)
        self.assertEqual(state["state"], "interrupted")
        self.assertEqual(state["error"], "PAUSE_RECONCILIATION_REQUIRED")
        self.assertEqual(self.writes, 1)
        control = next(
            a
            for a in self.store.activities("alice", self.sid)["items"]
            if a["details"].get("control_action") == "pause"
        )
        self.assertEqual(control["status"], "interrupted")

    async def test_query_waits_for_cancelling_and_stops_on_required_reconciliation(
        self,
    ):
        investigation = await self.query_investigation(initial_status="cancelling")
        result = await investigation.dispatch(
            "cancelling",
            "query_evidence",
            {
                "request_id": "cancelled-race",
                "source_ref": self.source,
                "raw": ["id-field"],
            },
        )
        self.assertEqual(result["evidence_id"], "evidence")
        self.assertIn("get_operation", [request["name"] for request in self.requests])
        self.requests.clear()
        investigation = await self.query_investigation(
            checked_status="reconcile_required"
        )
        with self.assertRaisesRegex(Issue, "OPERATION_RECONCILIATION_REQUIRED"):
            await investigation.dispatch(
                "needs-check",
                "query_evidence",
                {
                    "request_id": "needs-check",
                    "source_ref": self.source,
                    "raw": ["id-field"],
                },
            )
        self.assertEqual(
            [request["name"] for request in self.requests], ["query", "get_operation"]
        )

    async def test_actual_skill_adoption_freezes_content_and_public_findings_require_evidence(
        self,
    ):
        investigation = await self.query_investigation()
        with self.assertRaisesRegex(Issue, "SKILL_NOT_APPLICABLE"):
            await investigation.dispatch(
                "dns",
                "adopt_skill",
                {"skill_id": "flowsql-dns-diagnosis", "reason": "验证适用边界"},
            )
        session = self.store.get("alice", self.sid)
        session["source_fields"][
            fingerprint({"source_id": "orders", "source_revision": "current"})
        ] = {"customer_id": "f0", "amount": "f1"}
        session["context"]["source_bindings"].append(
            {
                "source_ref": {"source_id": "orders", "source_revision": "current"},
                "constraints": [],
                "role": "discovery",
            }
        )
        with self.store.db:
            self.store.put(session)
        result = await investigation.dispatch(
            "adopt",
            "adopt_skill",
            {
                "skill_id": "flowsql-source-correlation",
                "reason": "核对订单与客户两侧的实体键和未匹配对象",
            },
        )
        adopted = self.store.get("alice", self.sid)["adopted_skills"][
            "flowsql-source-correlation"
        ]
        self.assertEqual(result["content_hash"], adopted["content_hash"])
        self.assertIn("未匹配", adopted["content"])
        reopened = Store(self.store.path, self.store.limits)
        try:
            self.assertEqual(
                reopened.get("alice", self.sid)["adopted_skills"][
                    "flowsql-source-correlation"
                ],
                adopted,
            )
        finally:
            reopened.close()
        investigation.skills.contents["flowsql-source-correlation"]["content"] = (
            "changed-after-adoption"
        )
        self.assertIn(
            adopted["content"],
            investigation.instructions(self.store.get("alice", self.sid)),
        )
        self.assertNotIn(
            "changed-after-adoption",
            investigation.instructions(self.store.get("alice", self.sid)),
        )
        fact = {
            "kind": "finding",
            "title": "销售事实",
            "purpose": "核对实际结果",
            "text": "有一条保存结果",
            "category": "fact",
            "references": [{"kind": "evidence_id", "id": "foreign"}],
        }
        with self.assertRaisesRegex(Issue, "REFERENCE_OUTSIDE_SESSION"):
            await investigation.dispatch("forged", "publish_activity", fact)
        session = self.store.get("alice", self.sid)
        session["artifacts"].append({"kind": "evidence_id", "id": "owned"})
        with self.store.db:
            self.store.put(session)
        fact["references"][0]["id"] = "owned"
        await investigation.dispatch("fact", "publish_activity", fact)
        activities = self.store.activities("alice", self.sid)["items"]
        self.assertEqual([item["kind"] for item in activities], ["skill", "finding"])
        self.assertEqual(
            activities[0]["purpose"], "核对订单与客户两侧的实体键和未匹配对象"
        )
        self.assertEqual(
            activities[1]["references"], [{"kind": "evidence_id", "id": "owned"}]
        )
        self.assertNotIn("response_rcode", investigation.instructions(session))

    async def test_same_source_multiple_ranges_require_explicit_binding(self):
        import copy

        other = copy.deepcopy(self.context["source_bindings"][0])
        other["binding_id"] = "other"
        other["constraints"][0]["rule"]["value"] = "other-run"
        self.session["context"]["source_bindings"].append(other)
        self.store.put(self.session)
        investigation = await self.query_investigation()
        arguments = {"request_id": "q", "source_ref": self.source, "raw": ["id-field"]}
        with self.assertRaisesRegex(Issue, "BINDING_REQUIRED"):
            await investigation.dispatch("ambiguous", "query_evidence", arguments)
        with self.assertRaisesRegex(Issue, "BINDING_NOT_FOUND"):
            await investigation.dispatch(
                "unknown", "query_evidence", {**arguments, "binding_id": "foreign"}
            )
        self.assertEqual(self.requests, [])
        await investigation.dispatch(
            "bound", "query_evidence", {**arguments, "binding_id": "other"}
        )
        self.assertEqual(
            self.requests[0]["arguments"]["workflow"][0]["filters"],
            other["constraints"],
        )

    async def test_correlation_uses_owned_references_and_durable_write_identity(self):
        self.session["artifacts"] = [
            {"kind": "result_ref", "id": ref} for ref in ("left", "right")
        ]
        self.store.put(self.session)
        arguments = {
            "request_id": "association",
            "left_result_ref": "left",
            "right_result_ref": "right",
            "operation": "left_join",
            "keys": [{"left_field_id": "f0", "right_field_id": "f0"}],
            "projection": [{"side": "left", "field_id": "f1", "as": "value"}],
        }
        with self.assertRaisesRegex(Issue, "REFERENCE_OUTSIDE_SESSION"):
            await self.tools.call(
                "foreign",
                "correlate_results",
                {**arguments, "right_result_ref": "foreign"},
            )
        self.assertEqual(self.requests, [])
        self.lost = False
        result = await self.tools.call("associate", "correlate_results", arguments)
        self.assertEqual(
            self.requests[0]["arguments"]["request_id"],
            "da." + self.run + "." + fingerprint("association")[:20],
        )
        replay = await self.tools.call("associate", "correlate_results", arguments)
        self.assertEqual(result, replay)
        self.assertEqual(len(self.requests), 1)
        self.assertEqual(self.store.operations(self.sid)[0]["context_revision"], 1)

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
                            "source_ref": self.source,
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
                {"request_id": "q", "source_ref": self.source, "raw": ["id-field"]},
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
                "source_ref": self.source,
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
                {
                    "request_id": "q",
                    "source_ref": {
                        "source_id": "outside",
                        "source_revision": "current",
                    },
                    "raw": ["id-field"],
                },
                "DESCRIBE_SOURCE_REQUIRED",
            ),
            (
                {
                    "request_id": "q",
                    "source_ref": self.source,
                    "raw": ["id-field"],
                    "aggregates": [["id-field", "count", "n"]],
                },
                "INVALID_TOOL_ARGUMENTS",
            ),
        ]:
            with self.subTest(code=code), self.assertRaisesRegex(Issue, code):
                await investigation.dispatch("invalid", "query_evidence", arguments)
        self.assertEqual(self.requests, [])

    async def test_activities_distinguish_submission_from_execution_and_saved_evidence(
        self,
    ):
        states = iter(["queued", "failed"])

        def handle(_request):
            status = next(states)
            return httpx.Response(
                200,
                json={
                    "status": status,
                    "operation_id": "op",
                    **({"error_code": "QUERY_FAILED"} if status == "failed" else {}),
                },
            )

        self.tools.backend = Backend(
            "http://fixture", "token", httpx.MockTransport(handle)
        )
        await self.tools.call("start", "query", self.arguments)
        page = self.store.activities("alice", self.sid)
        query = page["items"][0]
        self.assertEqual(query["status"], "queued")
        self.assertIsNone(query["ended_at"])
        await self.tools.call(
            "check", "get_operation", {"request_id": self.arguments["request_id"]}
        )
        page = self.store.activities("alice", self.sid)
        updated = next(
            item
            for item in page["items"]
            if item["activity_id"] == query["activity_id"]
        )
        self.assertEqual(updated["status"], "failed")
        self.assertEqual(updated["details"]["failure_code"], "QUERY_FAILED")
        self.assertIsNotNone(updated["ended_at"])
        self.assertEqual(updated["context_revision"], 1)
        self.assertEqual(updated["details"]["arguments"]["source_ref"], self.source)
        check = next(
            item for item in page["items"] if item["details"]["call_id"] == "check"
        )
        self.assertEqual(check["status"], "completed")
        self.assertEqual(check["details"]["result_status"], "failed")
        self.assertFalse(any(item["kind"] == "evidence" for item in page["items"]))
        await self.tools.backend.close()

    async def test_cancelling_and_reconciliation_required_keep_original_operation(self):
        observed = []
        status = "cancelling"

        def handle(request):
            body = json.loads(request.content)
            observed.append(body["name"])
            return httpx.Response(200, json={"status": status, "operation_id": "op"})

        self.tools.backend = Backend(
            "http://fixture", "token", httpx.MockTransport(handle)
        )
        await self.tools.call("pending-cancel", "query", self.arguments)
        self.assertEqual(self.store.operations(self.sid)[0]["state"], "running")
        first = self.store.activities("alice", self.sid)["items"][0]
        self.assertEqual(first["status"], "running")
        self.assertEqual(first["details"]["result_status"], "cancelling")
        status = "cancelled"
        await self.tools.call(
            "check-cancel",
            "get_operation",
            {"request_id": self.arguments["request_id"]},
        )
        self.assertEqual(
            self.store.activities("alice", self.sid)["items"][0]["status"], "cancelled"
        )
        status = "reconcile_required"
        args = {**self.arguments, "request_id": "uncertain"}
        for _ in range(2):
            with self.assertRaisesRegex(Issue, "OPERATION_RECONCILIATION_REQUIRED"):
                await self.tools.call("uncertain", "query", args)
        self.assertEqual(observed.count("query"), 2)
        uncertain = next(
            item
            for item in self.store.activities("alice", self.sid)["items"]
            if item["details"]["call_id"] == "uncertain"
        )
        self.assertEqual(uncertain["status"], "interrupted")
        self.assertTrue(uncertain["details"]["result_unconfirmed"])
        await self.tools.backend.close()

    async def test_lost_response_reconciles_original_identity(self):
        with self.assertRaisesRegex(Issue, "OPERATION_RECONCILIATION_REQUIRED"):
            await self.tools.call("call", "query", self.arguments)
        interrupted = self.store.activities("alice", self.sid)["items"][0]
        self.assertEqual(interrupted["status"], "interrupted")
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
        activity = self.store.activities("alice", self.sid)["items"][0]
        self.assertEqual(activity["activity_id"], interrupted["activity_id"])
        self.assertEqual(activity["status"], "completed")

    async def test_scope_cannot_hide_in_disjunction(self):
        self.arguments["workflow"][0]["filters"] = [
            {"op": "or", "filters": self.arguments["workflow"][0]["filters"]}
        ]
        with self.assertRaisesRegex(Issue, "FOCUS_VIOLATION"):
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

    async def test_new_source_description_and_query_are_allowed_but_authority_stays_in_f1(
        self,
    ):
        from flowsql_diagnosis_agent.runtime import model_result

        self.lost = False
        new_source = {"source_id": "customers", "source_revision": "current"}

        async def described(name, arguments=None):
            if arguments["source_ref"]["source_id"] == "denied":
                raise Issue("AUTHORIZATION_REQUIRED", 403)
            return {
                "source_ref": new_source,
                "description": {"fields": [{"field_id": "f0", "name": "customer"}]},
            }

        self.tools.backend = SimpleNamespace(request=described)
        await self.tools.call(
            "describe-new", "describe_source", {"source_ref": new_source}
        )
        self.assertEqual(len(self.tools.session()["context"]["source_bindings"]), 2)
        self.tools.boundary(
            "query",
            {
                "request_id": "new",
                "source_ref": new_source,
                "workflow": [
                    {"type": "view", "query": [{"op": "raw", "fields": ["f0"]}]}
                ],
            },
        )
        with self.assertRaises(Issue) as rejected:
            await self.tools.call(
                "denied",
                "describe_source",
                {"source_ref": {"source_id": "denied", "source_revision": "r"}},
            )
        self.assertEqual(rejected.exception.code, "AUTHORIZATION_REQUIRED")
        response = {"error": {"code": rejected.exception.code}}
        self.assertEqual(model_result("describe_source", response), response)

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


if __name__ == "__main__":
    unittest.main()
