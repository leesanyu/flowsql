"""Behavior anchors for ownership, serial execution, durable replay and limits."""

import json
import tempfile
import unittest
from pathlib import Path

from flowsql_diagnosis_agent.config import Control, Issue, Message, Request
from flowsql_diagnosis_agent.store import Store


class SkillRegistryTest(unittest.TestCase):
    def test_installed_methods_capabilities_and_real_source_applicability(self):
        from flowsql_diagnosis_agent.skills import SkillRegistry
        from flowsql_diagnosis_agent.store import fingerprint

        root = Path(__file__).resolve().parents[3]
        registry = SkillRegistry(root)
        capabilities = {
            tool["name"]
            for name in ("agent-data-access", "diagnosis-artifacts")
            for tool in json.loads(
                (root / "config" / name / "api.schema.json").read_text()
            )["tools"]
        }
        items = registry.list(capabilities)
        self.assertEqual(
            {item["skill_id"] for item in items},
            {
                "flowsql-dns-diagnosis",
                "flowsql-source-correlation",
                "flowsql-baseline-comparison",
            },
        )
        self.assertTrue(
            all(
                item["available"] and item["applicability_state"] == "needs_description"
                for item in items
            )
        )
        unavailable = registry.detail(
            "flowsql-source-correlation", capabilities - {"correlate_results"}
        )
        self.assertFalse(unavailable["available"])
        self.assertEqual(unavailable["missing_capabilities"], ["correlate_results"])
        session = {
            "source_fields": {
                fingerprint({"source_id": "sales", "source_revision": "current"}): {
                    "customer": "f0",
                    "amount": "f1",
                }
            },
            "context": {
                "source_bindings": [
                    {
                        "source_ref": {
                            "source_id": "sales",
                            "source_revision": "current",
                        },
                        "constraints": [],
                    }
                ]
            },
        }
        self.assertEqual(
            registry.detail("flowsql-dns-diagnosis", capabilities, session)[
                "applicability_state"
            ],
            "not_applicable",
        )
        session["source_fields"][
            fingerprint({"source_id": "dns", "source_revision": "current"})
        ] = {
            "dns_id": "f1",
            "outcome": "f2",
            "latency_ns": "f3",
        }
        session["context"]["source_bindings"].append(
            {
                "source_ref": {"source_id": "dns", "source_revision": "current"},
                "constraints": [],
            }
        )
        for item in registry.list(capabilities, session):
            self.assertEqual(item["applicability_state"], "ready")
        session["context"]["source_bindings"][1]["source_ref"]["source_revision"] = (
            "changed"
        )
        self.assertEqual(
            registry.detail("flowsql-source-correlation", capabilities, session)[
                "applicability_state"
            ],
            "needs_description",
        )
        self.assertEqual(
            registry.detail("flowsql-dns-diagnosis", capabilities, session)[
                "applicability_state"
            ],
            "not_applicable",
        )
        with self.assertRaisesRegex(Issue, "SKILL_NOT_FOUND"):
            registry.detail("not-installed", capabilities)

    def test_hash_binds_method_content_and_readers_cannot_mutate_registry(self):
        import hashlib
        import shutil

        from flowsql_diagnosis_agent.skills import SkillRegistry
        from flowsql_diagnosis_agent.store import encode

        root = Path(__file__).resolve().parents[3]
        registry = SkillRegistry(root)
        skill = registry.detail("flowsql-dns-diagnosis", set())
        self.assertIn("完整事务", skill["content"])
        self.assertEqual(
            skill["content_hash"],
            hashlib.sha256(
                encode(
                    {
                        "descriptor": registry.definitions[
                            skill["skill_id"]
                        ].model_dump(),
                        "documents": skill["documents"],
                    }
                ).encode()
            ).hexdigest(),
        )
        skill["documents"].clear()
        self.assertTrue(registry.detail(skill["skill_id"], set())["documents"])
        with tempfile.TemporaryDirectory() as temporary:
            copied = Path(temporary)
            shutil.copytree(root / "skills", copied / "skills")
            (copied / "config/diagnosis-skills").mkdir(parents=True)
            shutil.copyfile(
                root / "config/diagnosis-skills/catalog.json",
                copied / "config/diagnosis-skills/catalog.json",
            )
            path = copied / "skills/flowsql-dns-diagnosis/references/investigation.md"
            path.write_text(path.read_text() + "\n新的调查方法依据。\n")
            self.assertNotEqual(
                SkillRegistry(copied).detail(skill["skill_id"], set())["content_hash"],
                skill["content_hash"],
            )


class ContextTest(unittest.IsolatedAsyncioTestCase):
    async def asyncSetUp(self):
        from flowsql_diagnosis_agent.context import prepare_context

        self.prepare = prepare_context
        self.calls = []
        self.domains = [
            {"domain_id": "owned", "label": "业务数据", "catalog_revision": "catalog"}
        ]

        async def request(name, arguments=None):
            arguments = arguments or {}
            self.calls.append((name, arguments))
            if name == "list_access_domains":
                return {"domains": self.domains}
            self.assertEqual(name, "describe_source")
            reference = arguments["source_ref"]
            if reference["source_id"] == "denied":
                raise Issue("FORBIDDEN", 403)
            return {
                "source_ref": reference,
                "description": {
                    "fields": [
                        {"field_id": "f0", "name": "customer"},
                        {"field_id": "f1", "name": "amount"},
                    ],
                    "semantics": {
                        "basis": {"dictionary_ref": reference["source_id"] + "@current"}
                    },
                },
            }

        from types import SimpleNamespace

        self.backend = SimpleNamespace(request=request)

    async def test_question_needs_no_table_or_dns_scope_and_domain_is_authoritative(
        self,
    ):
        context = await self.prepare(None, "为什么销售下降？", self.backend)
        self.assertEqual(context["domain_id"], "owned")
        self.assertEqual(
            context["focus"],
            {"question": "为什么销售下降？", "entities": [], "selection_refs": []},
        )
        self.assertEqual(context["source_bindings"], [])
        self.assertEqual(self.calls, [("list_access_domains", {})])
        with self.assertRaisesRegex(Issue, "FORBIDDEN"):
            await self.prepare({"domain_id": "other"}, "q", self.backend)
        with self.assertRaisesRegex(Issue, "INVALID_CONTEXT"):
            await self.prepare({"source_bindings": []}, "q", self.backend)
        self.domains = []
        with self.assertRaisesRegex(Issue, "DOMAIN_UNAVAILABLE"):
            await self.prepare(None, "q", self.backend)
        self.domains = [{"domain_id": "one"}, {"domain_id": "two"}]
        with self.assertRaisesRegex(Issue, "DOMAIN_REQUIRED"):
            await self.prepare(None, "q", self.backend)
        chosen = await self.prepare({"domain_id": "two"}, "q", self.backend)
        self.assertEqual(chosen["domain_id"], "two")

    async def test_handoff_constraints_and_roles_preserve_other_sources(self):
        import copy

        reference = {"source_id": "sales", "source_revision": "revision"}
        constraint = {
            "fid": "f0",
            "rule": {"type": "comparison", "op": "eq", "value": "customer"},
        }
        request = {
            "handoffs": [
                {
                    "source_ref": reference,
                    "role": "before",
                    "filters": [constraint],
                }
            ]
        }
        first = await self.prepare(request, "q", self.backend)
        original = copy.deepcopy(first)
        self.assertEqual(first["source_bindings"][0]["constraints"], [constraint])
        self.assertEqual(
            first["source_bindings"][0]["description_refs"],
            [{"dictionary_ref": "sales@current"}],
        )
        request["handoffs"][0]["role"] = "after"
        second = await self.prepare(request, "followup", self.backend, first)
        third = await self.prepare(
            {
                "handoffs": [
                    {
                        "source_ref": {
                            "source_id": "customers",
                            "source_revision": "revision",
                        }
                    }
                ]
            },
            "followup",
            self.backend,
            second,
        )
        self.assertEqual(len(third["source_bindings"]), 3)
        self.assertEqual(len({b["binding_id"] for b in third["source_bindings"]}), 3)
        self.assertEqual(first, original)
        self.assertEqual(third["focus"]["question"], "q")
        self.assertEqual(third["revision"], 3)
        multiple = await self.prepare(
            {
                "handoffs": [
                    *request["handoffs"],
                    {
                        "source_ref": {
                            "source_id": "customers",
                            "source_revision": "revision",
                        }
                    },
                ]
            },
            "q",
            self.backend,
        )
        self.assertEqual(len(multiple["source_bindings"]), 2)
        continued = await self.prepare(None, "next", self.backend, third)
        self.assertEqual(continued, third)
        self.assertIsNot(continued, third)
        request["handoffs"][0]["filters"][0]["fid"] = "unknown"
        with self.assertRaisesRegex(Issue, "HANDOFF_FIELD_CHANGED"):
            await self.prepare(request, "q", self.backend)
        request["handoffs"][0]["source_ref"]["source_id"] = "denied"
        with self.assertRaisesRegex(Issue, "FORBIDDEN"):
            await self.prepare(request, "q", self.backend)

    async def test_workflow_filters_cannot_disappear_and_unknown_inputs_fail(self):
        constraint = {"fid": "f1", "rule": {"type": "range", "value": [10, 20]}}
        handoff = {
            "source_ref": {"source_id": "sales", "source_revision": "r"},
            "workflow": [
                {"type": "filter", "filters": [constraint]},
                {"type": "view", "query": [{"op": "raw", "fields": ["f0", "f1"]}]},
            ],
        }
        context = await self.prepare({"handoffs": [handoff]}, "q", self.backend)
        self.assertEqual(context["source_bindings"][0]["constraints"], [constraint])
        for value in (
            {"scopes": {}},
            {"focus": {"selection_refs": [42]}},
            {
                "handoffs": [
                    {
                        **handoff,
                        "filters": [{"fid": "f1", "rule": {"type": "sql"}}],
                    }
                ]
            },
        ):
            with self.assertRaisesRegex(Issue, "INVALID_CONTEXT"):
                await self.prepare(value, "q", self.backend)
        handoff["workflow"][1]["query"][0]["fields"] = ["computed"]
        with self.assertRaisesRegex(Issue, "HANDOFF_FIELD_CHANGED"):
            await self.prepare({"handoffs": [handoff]}, "q", self.backend)
        handoff["workflow"][1]["query"] = [
            {"op": "histogram", "field": "f1", "bins": 10}
        ]
        with self.assertRaisesRegex(Issue, "UNSUPPORTED_HANDOFF"):
            await self.prepare({"handoffs": [handoff]}, "q", self.backend)

    async def test_focus_replaces_unbounded_discovery_and_updates_same_role(self):
        from flowsql_diagnosis_agent.context import source_binding

        reference = {"source_id": "sales", "source_revision": "revision"}
        previous = await self.prepare(None, "q", self.backend)
        description = await self.backend.request(
            "describe_source", {"source_ref": reference}
        )
        previous["source_bindings"].append(source_binding(description, [], "discovery"))
        handoff = {
            "source_ref": reference,
            "filters": [
                {
                    "fid": "f0",
                    "rule": {"type": "comparison", "op": "eq", "value": "customer-a"},
                }
            ],
        }
        focused = await self.prepare(
            {"handoffs": [handoff]}, "q", self.backend, previous
        )
        self.assertEqual(len(focused["source_bindings"]), 1)
        self.assertEqual(focused["source_bindings"][0]["role"], "focus")
        self.assertEqual(len(focused["source_bindings"][0]["constraints"]), 1)
        handoff["filters"][0]["rule"]["value"] = "customer-b"
        changed = await self.prepare(
            {"handoffs": [handoff]}, "q", self.backend, focused
        )
        self.assertEqual(len(changed["source_bindings"]), 1)
        self.assertEqual(
            changed["source_bindings"][0]["constraints"][0]["rule"]["value"],
            "customer-b",
        )
        self.assertNotEqual(
            changed["source_bindings"][0]["binding_id"],
            focused["source_bindings"][0]["binding_id"],
        )

    async def test_explicit_null_clears_time_focus_without_losing_entities(self):
        initial = await self.prepare(
            {
                "focus": {
                    "time": {"description": "昨天"},
                    "entities": [{"customer": "A"}],
                }
            },
            "q",
            self.backend,
        )
        cleared = await self.prepare(
            {"focus": {"time": None}}, "q", self.backend, initial
        )
        self.assertNotIn("time", cleared["focus"])
        self.assertEqual(cleared["focus"]["entities"], [{"customer": "A"}])
        self.assertEqual(initial["focus"]["time"], {"description": "昨天"})

    async def test_associated_selection_preserves_inputs_without_invented_filters(self):
        import copy
        from types import SimpleNamespace

        original_backend = self.backend
        first = await self.prepare(None, "q", original_backend)
        lineage = [
            {
                "field_id": "f0",
                "input_result_ref": "left",
                "input_field_id": "f2",
                "side": "left",
            }
        ]
        selected = {
            "selection_id": "selected",
            "evidence_id": "saved",
            "report_id": "report",
            "field_lineage": lineage,
        }

        def basis(name, value):
            return {
                "source": {
                    "source_ref": {"source_id": name, "source_revision": "old"},
                    "description": {"fields": []},
                },
                "effective_workflow": {
                    "workflow": [
                        {
                            "type": "filter",
                            "filters": [
                                {
                                    "fid": "time",
                                    "rule": {
                                        "type": "comparison",
                                        "op": "eq",
                                        "value": value,
                                    },
                                }
                            ],
                        }
                    ]
                },
            }

        async def request(name, args=None):
            if name == "get_selection":
                if args["selection_id"] != "selected":
                    raise Issue("NOT_FOUND", 404)
                return selected
            if name == "get_evidence":
                self.assertEqual(args, {"evidence_id": "saved", "limit": 1})
                return {
                    "basis": {
                        "calculation": {
                            "input_basis": {
                                "correlation": {
                                    "inputs": [
                                        {"basis": basis("same", "before")},
                                        {
                                            "basis": {
                                                "correlation": {
                                                    "inputs": [
                                                        {
                                                            "basis": basis(
                                                                "same", "after"
                                                            )
                                                        },
                                                        {
                                                            "basis": basis(
                                                                "other", "after"
                                                            )
                                                        },
                                                    ]
                                                }
                                            }
                                        },
                                    ]
                                }
                            }
                        }
                    }
                }
            return await original_backend.request(name, args)

        before = copy.deepcopy(first)
        context = await self.prepare(
            {"focus": {"selection_refs": ["selected"]}},
            "followup",
            SimpleNamespace(request=request),
            first,
        )
        self.assertEqual(len(context["source_bindings"]), 3)
        self.assertEqual(
            [b["constraints"][0]["rule"]["value"] for b in context["source_bindings"]],
            ["before", "after", "after"],
        )
        self.assertEqual(context["selection_bindings"], [selected])
        selected.pop("report_id")
        direct = await self.prepare(
            {"focus": {"selection_refs": ["selected"]}},
            "followup",
            SimpleNamespace(request=request),
            first,
        )
        self.assertEqual(direct["selection_bindings"], [selected])
        self.assertEqual(direct["source_bindings"], context["source_bindings"])

        self.assertEqual(first, before)
        with self.assertRaisesRegex(Issue, "NOT_FOUND"):
            await self.prepare(
                {"focus": {"selection_refs": ["foreign"]}},
                "q",
                SimpleNamespace(request=request),
                first,
            )


class ContractTest(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.path = Path(self.directory.name) / "state.sqlite"
        self.limits = {
            "sessions": 3,
            "messages": 3,
            "events": 8,
            "disk_bytes": 10485760,
        }
        self.store = Store(self.path, self.limits)
        self.request = Request(request_id="create", text="调查DNS")
        self.context = {
            "domain_id": "owned",
            "revision": 1,
            "focus": {"question": "调查DNS", "entities": [], "selection_refs": []},
            "source_bindings": [],
            "selection_bindings": [],
        }

    def tearDown(self):
        self.store.close()
        self.directory.cleanup()

    def test_activity_pages_survive_event_window_and_restart(self):
        session, _ = self.store.create("alice", self.request, self.context)
        sid = session["session_id"]
        for index in range(12):
            with self.store.db:
                self.store.activity(
                    session,
                    str(index),
                    "tool",
                    "queued",
                    "已提交查询",
                    details={"operation_id": str(index)},
                )
        self.assertEqual(session["activity_sequence"], 12)
        with self.assertRaisesRegex(Issue, "RESYNC_REQUIRED"):
            self.store.events("alice", sid, 0)
        first = self.store.activities("alice", sid, 0, 5)
        self.assertEqual(
            [item["sequence"] for item in first["items"]], list(range(1, 6))
        )
        original = first["items"][0]
        with self.store.db:
            updated = self.store.activity(
                session,
                "0",
                "tool",
                "completed",
                "查询完成",
                references=[{"kind": "result_ref", "id": "result"}],
            )
        self.assertEqual(updated["activity_id"], original["activity_id"])
        self.assertEqual(updated["sequence"], 1)
        self.assertIsNotNone(updated["ended_at"])
        self.assertGreaterEqual(updated["duration_ms"], 0)
        self.store.close()
        self.store = Store(self.path, self.limits)
        self.assertEqual(
            self.store.activities("alice", sid)["items"][0]["status"], "completed"
        )
        self.assertEqual(
            len(self.store.activities("alice", sid, first["next_cursor"], 20)["items"]),
            7,
        )
        with self.assertRaisesRegex(Issue, "NOT_FOUND"):
            self.store.activities("bob", sid)
        self.limits["disk_bytes"] = 0
        with self.assertRaisesRegex(Issue, "STORAGE_LIMIT"):
            self.store.activity(
                session, "over-limit", "finding", "completed", "不可静默删除旧记录"
            )
        self.assertEqual(len(self.store.activities("alice", sid)["items"]), 12)

    def test_restart_marks_unconfirmed_activity_without_erasing_prior_completion(self):
        session, _ = self.store.create("alice", self.request, self.context)
        with self.store.db:
            first = self.store.activity(session, "done", "tool", "completed", "已读取")
            self.store.activity(session, "pending", "tool", "running", "正在执行")
        self.store.recover()
        activities = self.store.activities("alice", session["session_id"])["items"]
        self.assertEqual(activities[0]["ended_at"], first["ended_at"])
        self.assertEqual(activities[1]["status"], "interrupted")
        self.assertTrue(activities[1]["details"]["result_unconfirmed"])

    def test_owner_idempotency_and_conflict(self):
        session, replay = self.store.create("alice", self.request, context=self.context)
        self.assertFalse(replay)
        repeated, replay = self.store.create(
            "alice", self.request, context=self.context
        )
        self.assertTrue(replay)
        self.assertEqual(session, repeated)
        with self.assertRaisesRegex(Issue, "REQUEST_CONFLICT"):
            self.store.create(
                "alice",
                Request(request_id="create", text="different"),
                context=self.context,
            )
        with self.assertRaisesRegex(Issue, "NOT_FOUND"):
            self.store.get("bob", session["session_id"])
        self.assertEqual(self.store.list("bob")["items"], [])

    def test_controls_are_revision_bound_and_idempotent(self):
        session, _ = self.store.create("alice", self.request, self.context)
        sid = session["session_id"]
        pause = Control(request_id="pause", expected_context_revision=1)
        state, replay = self.store.control("alice", sid, "pause", pause)
        self.assertFalse(replay)
        self.assertEqual(state["state"], "pausing")
        self.assertTrue(self.store.control("alice", sid, "pause", pause)[1])
        self.assertEqual(len(self.store.activities("alice", sid)["items"]), 1)
        with self.assertRaisesRegex(Issue, "CONTEXT_CONFLICT"):
            self.store.control(
                "alice",
                sid,
                "cancel",
                Control(request_id="stale", expected_context_revision=2),
            )
        with self.assertRaisesRegex(Issue, "NOT_FOUND"):
            self.store.control("bob", sid, "pause", pause)
        self.store.update("alice", sid, state["run_id"], state="paused")
        with self.store.db:
            self.store.finish_controls(self.store.get("alice", sid), "paused")
        self.store.close()
        self.store = Store(self.path, self.limits)
        self.store.recover()
        self.assertEqual(self.store.get("alice", sid)["state"], "paused")
        self.assertEqual(
            self.store.activities("alice", sid)["items"][0]["status"], "completed"
        )
        self.store.enqueue(
            "alice",
            sid,
            Message(request_id="pending", text="尚未应用", expected_context_revision=1),
        )
        state, _ = self.store.control(
            "alice",
            sid,
            "cancel",
            Control(request_id="cancel", expected_context_revision=1),
        )
        self.assertEqual(state["state"], "cancelled")
        self.assertEqual(state["messages"][-1]["application_status"], "cancelled")
        self.assertEqual(state["context_revision"], 1)
        self.assertEqual(self.store.pending_messages(state), [])

    def test_steering_is_durable_ordered_and_applied_once(self):
        import copy

        session, _ = self.store.create("alice", self.request, self.context)
        sid, run = session["session_id"], session["run_id"]
        request = Message(
            request_id="focus", text="关注客户 A", expected_context_revision=1
        )
        accepted, replay, identity = self.store.enqueue("alice", sid, request)
        self.assertFalse(replay)
        self.assertEqual(accepted["context"], self.context)
        self.assertEqual(accepted["run_id"], run)
        self.assertEqual(accepted["messages"][-1]["application_status"], "accepted")
        second = Message(
            request_id="time", text="只核对昨天", expected_context_revision=1
        )
        _, _, later = self.store.enqueue("alice", sid, second)
        context = copy.deepcopy(self.context)
        context["revision"] = 2
        context["focus"]["entities"] = [{"customer": "A"}]
        with self.assertRaisesRegex(Issue, "MESSAGE_ORDER_CONFLICT"):
            self.store.apply_message("alice", sid, run, later, context)
        applied = self.store.apply_message("alice", sid, run, identity, context)
        self.assertEqual(applied["application_status"], "applied")
        self.assertEqual(applied["applied_context_revision"], 2)
        self.assertEqual(
            self.store.apply_message("alice", sid, run, identity, context), applied
        )
        self.assertTrue(self.store.enqueue("alice", sid, request)[1])
        with self.assertRaisesRegex(Issue, "CONTEXT_CONFLICT"):
            self.store.enqueue(
                "alice",
                sid,
                Message(request_id="stale", text="old", expected_context_revision=1),
            )
        with self.assertRaisesRegex(Issue, "REQUEST_CONFLICT"):
            self.store.enqueue(
                "alice", sid, request.model_copy(update={"text": "other"})
            )
        with self.assertRaisesRegex(Issue, "NOT_FOUND"):
            self.store.enqueue("bob", sid, second)
        self.store.close()
        self.store = Store(self.path, self.limits)
        self.store.recover()
        restored = self.store.get("alice", sid)
        self.assertEqual(restored["state"], "interrupted")
        self.assertEqual(self.store.pending_messages(restored)[0]["message_id"], later)
        self.assertEqual(restored["context"], context)
        self.assertEqual(len(restored["messages"]), 3)
        with self.store.db:
            restored["state"] = "running"
            self.store.put(restored)
        context["revision"] = 3
        context["focus"]["time"] = {"label": "昨天"}
        self.store.apply_message("alice", sid, run, later, context)
        self.assertEqual(self.store.pending_messages(self.store.get("alice", sid)), [])
        activities = self.store.activities("alice", sid)["items"]
        self.assertEqual(len(activities), 2)
        self.assertTrue(all(item["status"] == "completed" for item in activities))
        self.assertEqual(
            [item["details"]["applied_context_revision"] for item in activities], [2, 3]
        )
        self.assertEqual(
            self.store.get("alice", sid)["context"]["focus"]["entities"],
            [{"customer": "A"}],
        )

    def test_steering_rejection_and_limits_are_explicit(self):
        session, _ = self.store.create("alice", self.request, self.context)
        sid = session["session_id"]
        request = Message(request_id="focus", text="调整", expected_context_revision=1)
        self.limits["messages"] = 1
        with self.assertRaisesRegex(Issue, "MESSAGE_LIMIT"):
            self.store.enqueue("alice", sid, request)
        self.limits["messages"] = 3
        _, _, identity = self.store.enqueue("alice", sid, request)
        self.store.reject_message(
            "alice", sid, session["run_id"], identity, "HANDOFF_FIELD_CHANGED"
        )
        restored = self.store.get("alice", sid)
        self.assertEqual(restored["messages"][-1]["application_status"], "rejected")
        self.assertEqual(restored["messages"][-1]["error"], "HANDOFF_FIELD_CHANGED")
        self.assertEqual(restored["context_revision"], 1)
        self.assertEqual(
            self.store.activities("alice", sid)["items"][0]["status"], "failed"
        )
        self.assertTrue(self.store.enqueue("alice", sid, request)[1])
        for contract in (Message, Control):
            with self.assertRaises(ValueError):
                contract.model_validate({"request_id": "missing-revision", "text": "q"})

    def test_serial_replay_and_restart(self):
        session, _ = self.store.create("alice", self.request, context=self.context)
        sid, run = session["session_id"], session["run_id"]
        with self.assertRaisesRegex(Issue, "SESSION_BUSY"):
            self.store.start(
                "alice",
                sid,
                Message(
                    request_id="next", text="followup", expected_context_revision=1
                ),
            )
        self.store.close()
        self.store = Store(self.path, self.limits)
        self.store.recover()
        self.assertEqual(self.store.get("alice", sid)["state"], "interrupted")
        with self.assertRaisesRegex(Issue, "EXPLICIT_CONTINUE_REQUIRED"):
            self.store.start(
                "alice",
                sid,
                Message(
                    request_id="next", text="followup", expected_context_revision=1
                ),
            )
        continued, replay = self.store.start(
            "alice",
            sid,
            Message(request_id="resume", text="继续", expected_context_revision=1),
            "continue",
        )
        self.assertFalse(replay)
        self.assertNotEqual(run, continued["run_id"])
        self.assertEqual(
            self.store.start(
                "alice",
                sid,
                Message(request_id="resume", text="继续", expected_context_revision=1),
                "continue",
            )[1],
            True,
        )
        with self.assertRaisesRegex(Issue, "STALE_RUN"):
            self.store.update("alice", sid, run, state="completed")

    def test_retention_cursor_and_capacity(self):
        session, _ = self.store.create("alice", self.request, context=self.context)
        for _ in range(10):
            self.store.update(
                "alice", session["session_id"], session["run_id"], state="running"
            )
        with self.assertRaisesRegex(Issue, "RESYNC_REQUIRED"):
            self.store.events("alice", session["session_id"], 0)
        events = self.store.events("alice", session["session_id"], 3)
        self.assertEqual([e["sequence"] for e in events], list(range(4, 12)))
        self.assertNotIn("token", json.dumps(events))
        self.limits["disk_bytes"] = 1
        with self.assertRaisesRegex(Issue, "STORAGE_LIMIT"):
            self.store.create(
                "bob", Request(request_id="new", text="q"), context=self.context
            )

    def test_unbound_source_projection_preserves_optional_context(self):
        from flowsql_diagnosis_agent.runtime import model_result

        source = {
            "description": {
                "fields": [],
                "semantics": {
                    "context": {"editor_fields": {}},
                    "structure": {},
                    "description": {"state": "missing"},
                },
            }
        }
        projected = model_result("describe_source", source)
        self.assertNotIn(
            "reference_context", projected["description"]["semantics"]["context"]
        )
        self.assertEqual(
            source["description"]["semantics"]["context"], {"editor_fields": {}}
        )

    def test_ingress(self):
        for value in [
            {"request_id": "x", "text": ""},
            {"request_id": "x", "text": "q", "principal": "bob"},
            {"request_id": "x", "text": "q", "context": {"scopes": {"a": {}}}},
            {
                "request_id": "x",
                "text": "q",
                "context": {
                    "scopes": {
                        "a": {
                            "source_ref": {"source_id": "a", "source_revision": "r"},
                            "npm_run_id": "run",
                            "filters": [
                                {
                                    "fid": "f",
                                    "rule": {"type": "expression", "value": "1=1"},
                                }
                            ],
                        }
                    }
                },
            },
        ]:
            with self.assertRaises(ValueError):
                Request(**value)


if __name__ == "__main__":
    unittest.main()
