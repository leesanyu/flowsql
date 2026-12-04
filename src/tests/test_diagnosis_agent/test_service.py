"""Real ASGI application and graph, with only the paid model and F1 replaced."""

import json
import os
import tempfile
import threading
import time
import unittest
from pathlib import Path
from unittest.mock import AsyncMock, patch

import httpx
from fastapi.testclient import TestClient
from flowsql_diagnosis_agent.config import Configuration, Issue
from flowsql_diagnosis_agent.server import create_app
from flowsql_diagnosis_agent.tools import Backend
from langchain_core.messages import AIMessageChunk

ROOT = Path(__file__).resolve().parents[3]


class Model:
    def __init__(self, mode="ask"):
        self.mode = mode
        self.calls = 0

    def bind_tools(self, _tools, **_kwargs):
        return self

    def bind(self, **_kwargs):
        return self

    async def astream(self, _messages):
        import asyncio

        self.calls += 1
        self.instructions = _messages[0].content
        if self.mode == "conflict":
            yield AIMessageChunk(
                content="",
                tool_calls=[{"name": "save_report", "args": {}, "id": "save"}],
                usage_metadata={
                    "input_tokens": 50,
                    "output_tokens": 10,
                    "total_tokens": 60,
                },
            )
            return
        if self.mode == "plan" and self.calls == 1:
            yield AIMessageChunk(
                content="",
                tool_calls=[
                    {
                        "name": "publish_activity",
                        "args": {
                            "kind": "plan",
                            "title": "核对订单来源",
                            "purpose": "定位当前问题所需的事实",
                            "text": "先描述授权来源，再核对实体与统计口径。",
                            "references": [],
                        },
                        "id": "plan",
                    }
                ],
                usage_metadata={
                    "input_tokens": 50,
                    "output_tokens": 10,
                    "total_tokens": 60,
                },
            )
            return
        if self.mode == "error":
            raise ValueError("sentinel-model-secret")
        if self.mode == "slow":
            await asyncio.sleep(5)
        if self.mode == "buffered":
            self.emitted = 0
            self.control_observed_at = None
            asyncio.get_running_loop().call_soon(
                lambda: setattr(self, "control_observed_at", self.emitted)
            )
            for index in range(32):
                self.emitted += 1
                yield AIMessageChunk(
                    content="片",
                    usage_metadata={
                        "input_tokens": 50,
                        "output_tokens": 32,
                        "total_tokens": 82,
                    }
                    if index == 31
                    else None,
                )
            return
        call = self.mode == "ask" and self.calls == 1
        yield AIMessageChunk(
            content="" if call else "公开事实与缺口",
            tool_calls=[
                {
                    "name": "ask_user",
                    "args": {
                        "question": "请选择调查范围",
                        "reason": "缺少观察时间",
                        "options": ["今天", "昨天"],
                        "kind": "clarification",
                    },
                    "id": "ask",
                }
            ]
            if call
            else [],
            usage_metadata={
                "input_tokens": 50,
                "output_tokens": 10,
                "total_tokens": 60,
            },
        )


class BoundaryModel(Model):
    def __init__(self, tools=True):
        super().__init__("final")
        self.entered, self.release = threading.Event(), threading.Event()
        self.histories = []
        self.tools = tools

    async def astream(self, messages):
        import asyncio

        self.calls += 1
        self.histories.append(messages)
        if self.calls == 1:
            self.entered.set()
            while not self.release.is_set():
                await asyncio.sleep(0.01)
        yield AIMessageChunk(
            content="" if self.calls == 1 and self.tools else "按已确认的关注范围回答",
            tool_calls=[
                {
                    "id": "old-" + str(index),
                    "name": "publish_activity",
                    "args": {
                        "kind": "plan",
                        "title": "旧计划 " + str(index),
                        "purpose": "原范围核对",
                        "text": "原范围步骤",
                        "references": [],
                    },
                }
                for index in (1, 2)
            ]
            if self.calls == 1 and self.tools
            else [],
            usage_metadata={
                "input_tokens": 50,
                "output_tokens": 10,
                "total_tokens": 60,
            },
        )


class ServiceTest(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.root = Path(self.directory.name)
        self.env = patch.dict(
            os.environ,
            AGENT_ALICE="a" * 32,
            ACCESS_ALICE="b" * 32,
            AGENT_BOB="c" * 32,
            ACCESS_BOB="d" * 32,
            FLOWSQL_MODEL_API_KEY="sentinel-model-secret",
        )
        self.env.start()
        model = json.loads((ROOT / "config/diagnosis-skills/models.json").read_text())
        (self.root / "models.json").write_text(json.dumps(model))
        config = json.loads(
            (ROOT / "config/diagnosis-agent/service.example.json").read_text()
        )
        config.update(
            models="models.json",
            state_path="state.sqlite",
            bindings=[
                {
                    "principal": name,
                    "token_env": "AGENT_" + name.upper(),
                    "upstream_token_env": "ACCESS_" + name.upper(),
                }
                for name in ("alice", "bob")
            ],
        )
        (self.root / "agent.json").write_text(json.dumps(config))
        self.config = Configuration.load(self.root / "agent.json")
        self.headers = {"Authorization": "Bearer " + "a" * 32}
        self.authorized = True

    def tearDown(self):
        self.env.stop()
        self.directory.cleanup()

    def backend(self, url, token):
        def handle(request):
            if not self.authorized:
                return httpx.Response(403, json={"error": {"code": "FORBIDDEN"}})
            if request.method == "POST":
                self.assertEqual(
                    json.loads(request.content)["name"], "list_access_domains"
                )
                return httpx.Response(
                    200,
                    json={
                        "domains": [
                            {
                                "domain_id": "owned",
                                "label": "业务数据",
                                "catalog_revision": "catalog",
                            }
                        ]
                    },
                )
            return httpx.Response(200, json={"tools": []})

        return Backend(url, token, httpx.MockTransport(handle))

    def wait(self, client, sid):
        for _ in range(200):
            result = client.get("/sessions/" + sid, headers=self.headers).json()
            if result["state"] not in ("queued", "running", "pausing", "cancelling"):
                return result
            time.sleep(0.01)
        self.fail("run did not finish")

    def test_cancel_during_model_initialization_keeps_control_responsive(self):
        from flowsql_diagnosis_agent.runtime import Investigation

        entered, release = threading.Event(), threading.Event()
        model = Model("answer")

        def initialize(_investigation):
            entered.set()
            if not release.wait(5):
                raise TimeoutError("test did not release initialization")
            return model

        with (
            patch.object(Investigation, "build_model", initialize),
            TestClient(create_app(self.config, None, self.backend)) as client,
        ):
            try:
                response = client.post(
                    "/sessions",
                    json={"request_id": "initializing", "text": "检查当前来源"},
                    headers=self.headers,
                )
                sid = response.json()["session"]["session_id"]
                self.assertTrue(entered.wait(2))
                started = time.monotonic()
                self.assertEqual(client.get("/health").status_code, 200)
                response = client.post(
                    "/sessions/" + sid + "/cancel",
                    json={"request_id": "cancel", "expected_context_revision": 1},
                    headers=self.headers,
                )
                self.assertEqual(response.status_code, 200)
                state = self.wait(client, sid)
                self.assertEqual(state["state"], "cancelled", state)
                self.assertLess(time.monotonic() - started, 1)
                self.assertEqual(state["usage"]["model_calls"], 0)
                self.assertFalse(state["usage"].get("model_request_pending"))
            finally:
                release.set()
            self.assertEqual(model.calls, 0)

    def test_running_messages_wait_for_boundary_and_replay_exactly_once(self):
        from langchain_core.messages import HumanMessage

        for tool_plan in (True, False):
            with self.subTest(tool_plan=tool_plan):
                model = BoundaryModel(tool_plan)
                with TestClient(create_app(self.config, model, self.backend)) as client:
                    try:
                        initial = client.post(
                            "/sessions",
                            json={
                                "request_id": "steer-" + str(tool_plan),
                                "text": "调查订单",
                            },
                            headers=self.headers,
                        ).json()["session"]
                        sid = initial["session_id"]
                        self.assertTrue(model.entered.wait(2))
                        first = {
                            "request_id": "customer",
                            "text": "关注客户 A",
                            "expected_context_revision": 1,
                            "context": {"focus": {"entities": [{"customer": "A"}]}},
                            "requested_skill_ids": ["flowsql-source-correlation"],
                        }
                        response = client.post(
                            "/sessions/" + sid + "/messages",
                            json=first,
                            headers=self.headers,
                        )
                        self.assertEqual(response.status_code, 202, response.text)
                        accepted = response.json()
                        self.assertEqual(accepted["status"], "accepted")
                        self.assertEqual(accepted["session"]["context_revision"], 1)
                        replay = client.post(
                            "/sessions/" + sid + "/messages",
                            json=first,
                            headers=self.headers,
                        ).json()
                        self.assertTrue(replay["replayed"])
                        self.assertEqual(replay["message_id"], accepted["message_id"])
                        second = {
                            "request_id": "time",
                            "text": "只核对昨天",
                            "expected_context_revision": 1,
                            "context": {"focus": {"time": {"label": "昨天"}}},
                        }
                        self.assertEqual(
                            client.post(
                                "/sessions/" + sid + "/messages",
                                json=second,
                                headers=self.headers,
                            ).status_code,
                            202,
                        )
                    finally:
                        model.release.set()
                    state = self.wait(client, sid)
                    self.assertEqual(state["state"], "completed", state)
                    self.assertEqual(state["context_revision"], 3)
                    self.assertEqual(
                        state["context"]["focus"]["entities"], [{"customer": "A"}]
                    )
                    self.assertEqual(
                        state["context"]["focus"]["time"], {"label": "昨天"}
                    )
                    self.assertEqual(
                        [m["application_status"] for m in state["messages"]],
                        ["applied"] * 3,
                    )
                    self.assertEqual(model.calls, 2)
                    self.assertEqual(
                        [
                            m.content
                            for m in model.histories[-1]
                            if isinstance(m, HumanMessage)
                        ],
                        ["调查订单", "关注客户 A", "只核对昨天"],
                    )
                    self.assertIn(
                        '用户指定方法=["flowsql-source-correlation"]',
                        model.histories[-1][0].content,
                    )
                    activities = client.get(
                        "/sessions/" + sid + "/activities", headers=self.headers
                    ).json()["items"]
                    self.assertFalse(
                        any(a["title"].startswith("旧计划") for a in activities)
                    )
                    replay = client.post(
                        "/sessions/" + sid + "/messages",
                        json=first,
                        headers=self.headers,
                    ).json()
                    self.assertTrue(replay["replayed"])
                    self.assertEqual(replay["status"], "applied")
                    first["request_id"] = "stale"
                    rejected = client.post(
                        "/sessions/" + sid + "/messages",
                        json=first,
                        headers=self.headers,
                    )
                    self.assertEqual(rejected.status_code, 409)
                    self.assertEqual(
                        rejected.json()["error"]["code"], "CONTEXT_CONFLICT"
                    )

    def test_inflight_tool_keeps_original_revision_and_remaining_plan_is_replaced(self):
        import asyncio

        from flowsql_diagnosis_agent.runtime import Investigation

        model = BoundaryModel()
        model.release.set()
        entered, release = threading.Event(), threading.Event()
        original = Investigation.dispatch

        async def delayed(investigation, call_id, name, arguments):
            if call_id == "old-1":
                entered.set()
                while not release.is_set():
                    await asyncio.sleep(0.01)
            return await original(investigation, call_id, name, arguments)

        with (
            patch.object(Investigation, "dispatch", delayed),
            TestClient(create_app(self.config, model, self.backend)) as client,
        ):
            try:
                sid = client.post(
                    "/sessions",
                    json={"request_id": "inflight", "text": "核对订单"},
                    headers=self.headers,
                ).json()["session"]["session_id"]
                self.assertTrue(entered.wait(2))
                accepted = client.post(
                    "/sessions/" + sid + "/messages",
                    json={
                        "request_id": "change",
                        "text": "关注客户 A",
                        "expected_context_revision": 1,
                    },
                    headers=self.headers,
                )
                self.assertEqual(accepted.status_code, 202, accepted.text)
            finally:
                release.set()
            state = self.wait(client, sid)
            self.assertEqual(state["state"], "completed", state)
            self.assertEqual(state["context_revision"], 2)
            activities = client.get(
                "/sessions/" + sid + "/activities", headers=self.headers
            ).json()["items"]
            old = [a for a in activities if a["title"].startswith("旧计划")]
            self.assertEqual(len(old), 1)
            self.assertEqual(old[0]["title"], "旧计划 1")
            self.assertEqual(old[0]["context_revision"], 1)

    def test_continue_applies_persisted_messages_before_new_resume_focus(self):
        from flowsql_diagnosis_agent.config import Message, Request

        with TestClient(
            create_app(self.config, Model("final"), self.backend)
        ) as client:
            service = client.app.state.service

            async def seed():
                request = Request(request_id="seed", text="调查订单")
                context = await service.prepare("alice", request)
                session, _ = service.store.create("alice", request, context)
                request = Message(
                    request_id="same-id",
                    text="客户 A",
                    expected_context_revision=1,
                    context={"focus": {"entities": [{"customer": "A"}]}},
                )
                service.store.enqueue("alice", session["session_id"], request)
                service.store.update(
                    "alice",
                    session["session_id"],
                    session["run_id"],
                    state="interrupted",
                )
                return session["session_id"], request.model_dump()

            sid, queued = client.portal.call(seed)
            response = client.post(
                "/sessions/" + sid + "/continue",
                json={
                    "request_id": "same-id",
                    "text": "继续核对昨天",
                    "expected_context_revision": 1,
                    "context": {"focus": {"time": {"label": "昨天"}}},
                },
                headers=self.headers,
            )
            self.assertEqual(response.status_code, 200, response.text)
            state = self.wait(client, sid)
            self.assertEqual(state["state"], "completed", state)
            self.assertEqual(state["context_revision"], 3)
            self.assertEqual(state["context"]["focus"]["entities"], [{"customer": "A"}])
            self.assertEqual(state["context"]["focus"]["time"], {"label": "昨天"})
            self.assertEqual(
                [m["applied_context_revision"] for m in state["messages"]], [1, 2, 3]
            )
            self.assertNotEqual(
                state["messages"][1]["message_id"], state["messages"][2]["message_id"]
            )
            replay = client.post(
                "/sessions/" + sid + "/messages", json=queued, headers=self.headers
            ).json()
            self.assertTrue(replay["replayed"])
            self.assertEqual(replay["message_id"], state["messages"][1]["message_id"])

    def test_authorization_change_rejects_queued_focus_without_running_old_plan(self):
        model = BoundaryModel()
        with TestClient(create_app(self.config, model, self.backend)) as client:
            try:
                sid = client.post(
                    "/sessions",
                    json={"request_id": "revoked", "text": "核对订单"},
                    headers=self.headers,
                ).json()["session"]["session_id"]
                self.assertTrue(model.entered.wait(2))
                response = client.post(
                    "/sessions/" + sid + "/messages",
                    json={
                        "request_id": "focus",
                        "text": "客户 A",
                        "expected_context_revision": 1,
                    },
                    headers=self.headers,
                )
                self.assertEqual(response.status_code, 202, response.text)
                self.authorized = False
            finally:
                model.release.set()
            state = self.wait(client, sid)
            self.assertEqual(state["state"], "authorization_required", state)
            self.assertEqual(state["context_revision"], 1)
            self.assertEqual(state["messages"][-1]["application_status"], "rejected")
            self.assertEqual(state["messages"][-1]["error"], "AUTHORIZATION_REQUIRED")
            self.assertEqual(model.calls, 1)

    def test_pause_model_and_tool_boundaries_then_explicit_continue(self):
        import asyncio

        from flowsql_diagnosis_agent.runtime import Investigation

        for tool_phase in (False, True):
            with self.subTest(tool_phase=tool_phase):
                model = BoundaryModel()
                entered, release = threading.Event(), threading.Event()
                original = Investigation.dispatch

                async def delayed(
                    investigation,
                    call_id,
                    name,
                    arguments,
                    entered=entered,
                    release=release,
                    original=original,
                ):
                    if call_id == "old-1":
                        entered.set()
                        while not release.is_set():
                            await asyncio.sleep(0.01)
                    return await original(investigation, call_id, name, arguments)

                if tool_phase:
                    model.release.set()
                with (
                    patch.object(Investigation, "dispatch", delayed),
                    TestClient(create_app(self.config, model, self.backend)) as client,
                ):
                    try:
                        sid = client.post(
                            "/sessions",
                            json={
                                "request_id": "pause-" + str(tool_phase),
                                "text": "核对订单",
                            },
                            headers=self.headers,
                        ).json()["session"]["session_id"]
                        self.assertTrue(
                            (entered if tool_phase else model.entered).wait(2)
                        )
                        pause = {"request_id": "pause", "expected_context_revision": 1}
                        response = client.post(
                            "/sessions/" + sid + "/pause",
                            json=pause,
                            headers=self.headers,
                        )
                        self.assertEqual(response.status_code, 200, response.text)
                        self.assertEqual(response.json()["state"], "pausing")
                        self.assertEqual(
                            client.post(
                                "/sessions/" + sid + "/pause",
                                json=pause,
                                headers=self.headers,
                            ).json()["state"],
                            "pausing",
                        )
                        response = client.post(
                            "/sessions/" + sid + "/messages",
                            json={
                                "request_id": "later",
                                "text": "关注客户 A",
                                "expected_context_revision": 1,
                            },
                            headers=self.headers,
                        )
                        self.assertEqual(response.status_code, 202, response.text)
                        self.assertEqual(
                            response.json()["session"]["context_revision"], 1
                        )
                    finally:
                        release.set()
                        model.release.set()
                    state = self.wait(client, sid)
                    self.assertEqual(state["state"], "paused", state)
                    self.assertEqual(
                        state["messages"][-1]["application_status"], "accepted"
                    )
                    self.assertEqual(state["context_revision"], 1)
                    time.sleep(0.05)
                    self.assertEqual(model.calls, 1)
                    activities = client.get(
                        "/sessions/" + sid + "/activities", headers=self.headers
                    ).json()["items"]
                    old = [a for a in activities if a["title"].startswith("旧计划")]
                    self.assertEqual(len(old), int(tool_phase))
                    controls = [
                        a
                        for a in activities
                        if a["details"].get("control_action") == "pause"
                    ]
                    self.assertEqual(len(controls), 1)
                    self.assertEqual(controls[0]["status"], "completed")
                    response = client.post(
                        "/sessions/" + sid + "/continue",
                        json={
                            "request_id": "resume",
                            "expected_context_revision": 1,
                            "text": "继续调查",
                        },
                        headers=self.headers,
                    )
                    self.assertEqual(response.status_code, 200, response.text)
                    state = self.wait(client, sid)
                    self.assertEqual(state["state"], "completed", state)
                    self.assertEqual(state["context_revision"], 3)
                    self.assertEqual(model.calls, 2)
                    self.assertTrue(
                        all(
                            m["application_status"] == "applied"
                            for m in state["messages"]
                        )
                    )
                    # Retrying the original pause receipt cannot pause the new run.
                    self.assertEqual(
                        client.post(
                            "/sessions/" + sid + "/pause",
                            json=pause,
                            headers=self.headers,
                        ).json()["state"],
                        "completed",
                    )
                    rejected = client.post(
                        "/sessions/" + sid + "/cancel",
                        json={"request_id": "old", "expected_context_revision": 1},
                        headers=self.headers,
                    )
                    self.assertEqual(rejected.status_code, 409)

    def test_queued_controls_finish_without_starting_model(self):
        import asyncio

        for action, terminal in (("pause", "paused"), ("cancel", "cancelled")):
            with self.subTest(action=action):
                model = Model("final")
                with TestClient(create_app(self.config, model, self.backend)) as client:
                    client.app.state.service.semaphore = asyncio.Semaphore(0)
                    sid = client.post(
                        "/sessions",
                        json={"request_id": "queued-" + action, "text": "核对订单"},
                        headers=self.headers,
                    ).json()["session"]["session_id"]
                    response = client.post(
                        "/sessions/" + sid + "/" + action,
                        json={"request_id": action, "expected_context_revision": 1},
                        headers=self.headers,
                    )
                    self.assertEqual(response.status_code, 200, response.text)
                    self.assertEqual(self.wait(client, sid)["state"], terminal)
                    self.assertEqual(model.calls, 0)
                    client.portal.call(asyncio.sleep, 0.05)
                    self.assertNotIn(sid, client.app.state.service.started)

    def test_pause_waits_for_final_operation_and_can_be_changed_to_cancel(self):
        import asyncio

        from flowsql_diagnosis_agent.tools import Tools

        for cancel in (False, True):
            with self.subTest(cancel=cancel):
                model = BoundaryModel(tools=False)
                entered, release = threading.Event(), threading.Event()
                cancel_entered, cancel_release = threading.Event(), threading.Event()
                calls = []

                async def reconcile(
                    tools,
                    cancelling=False,
                    entered=entered,
                    release=release,
                    cancel_entered=cancel_entered,
                    cancel_release=cancel_release,
                    calls=calls,
                ):
                    if tools.session()["state"] not in {"pausing", "cancelling"}:
                        return
                    calls.append(cancelling)
                    if cancelling:
                        cancel_entered.set()
                        while not cancel_release.is_set():
                            await asyncio.sleep(0.01)
                    elif not release.is_set():
                        entered.set()
                        raise Issue("OPERATION_STILL_RUNNING")

                with (
                    patch.object(Tools, "reconcile_all", reconcile),
                    TestClient(create_app(self.config, model, self.backend)) as client,
                ):
                    try:
                        sid = client.post(
                            "/sessions",
                            json={
                                "request_id": "settle-" + str(cancel),
                                "text": "核对订单",
                            },
                            headers=self.headers,
                        ).json()["session"]["session_id"]
                        self.assertTrue(model.entered.wait(2))
                        client.post(
                            "/sessions/" + sid + "/pause",
                            json={
                                "request_id": "pause",
                                "expected_context_revision": 1,
                            },
                            headers=self.headers,
                        )
                        model.release.set()
                        self.assertTrue(entered.wait(2))
                        state = client.get(
                            "/sessions/" + sid, headers=self.headers
                        ).json()
                        self.assertEqual(state["state"], "pausing", state)
                        if cancel:
                            for identity in ("cancel", "cancel-again"):
                                response = client.post(
                                    "/sessions/" + sid + "/cancel",
                                    json={
                                        "request_id": identity,
                                        "expected_context_revision": 1,
                                    },
                                    headers=self.headers,
                                )
                                self.assertEqual(
                                    response.status_code, 200, response.text
                                )
                                self.assertTrue(cancel_entered.wait(2))
                            cancel_release.set()
                        else:
                            release.set()
                        state = self.wait(client, sid)
                        self.assertEqual(
                            state["state"], "cancelled" if cancel else "paused", state
                        )
                        self.assertEqual(sum(calls), int(cancel))
                        self.assertEqual(model.calls, 1)
                    finally:
                        release.set()
                        cancel_release.set()
                        model.release.set()

    def test_cancel_marks_unapplied_messages_cancelled(self):
        model = BoundaryModel()
        with TestClient(create_app(self.config, model, self.backend)) as client:
            try:
                sid = client.post(
                    "/sessions",
                    json={"request_id": "cancel-queued-focus", "text": "核对订单"},
                    headers=self.headers,
                ).json()["session"]["session_id"]
                self.assertTrue(model.entered.wait(2))
                response = client.post(
                    "/sessions/" + sid + "/messages",
                    json={
                        "request_id": "later",
                        "text": "关注客户 A",
                        "expected_context_revision": 1,
                    },
                    headers=self.headers,
                )
                self.assertEqual(response.status_code, 202)
                response = client.post(
                    "/sessions/" + sid + "/cancel",
                    json={"request_id": "cancel", "expected_context_revision": 1},
                    headers=self.headers,
                )
                self.assertEqual(response.status_code, 200, response.text)
                state = self.wait(client, sid)
                self.assertEqual(state["state"], "cancelled", state)
                self.assertEqual(
                    state["messages"][-1]["application_status"], "cancelled"
                )
                self.assertEqual(state["context_revision"], 1)
            finally:
                model.release.set()

    def test_report_conflict_requires_structured_decision(self):
        from flowsql_diagnosis_agent.runtime import Investigation

        with (
            patch.object(
                Investigation,
                "dispatch",
                AsyncMock(side_effect=Issue("REPORT_CONFLICT")),
            ),
            TestClient(
                create_app(self.config, Model("conflict"), self.backend)
            ) as client,
        ):
            response = client.post(
                "/sessions",
                json={"request_id": "conflict", "text": "更新报告"},
                headers=self.headers,
            )
            state = self.wait(client, response.json()["session"]["session_id"])
            self.assertEqual(state["state"], "waiting_input", state)
            question = state["pending_input"]
            self.assertEqual(question["kind"], "clarification")
            self.assertIn("修订", question["reason"])
            self.assertEqual(
                question["options"], ["读取最新报告后继续", "停止修改报告"]
            )
            self.assertEqual(len(question["question_id"]), 64)

    def test_wait_input_continue_stream_and_isolation(self):
        with TestClient(create_app(self.config, Model(), self.backend)) as client:
            self.assertEqual(client.get("/health").status_code, 200)
            request = {"request_id": "new", "text": "调查DNS"}
            self.assertEqual(client.post("/sessions", json=request).status_code, 401)
            result = client.post("/sessions", json=request, headers=self.headers).json()
            sid = result["session"]["session_id"]
            state = self.wait(client, sid)
            self.assertEqual(state["state"], "waiting_input", state)
            question = state["pending_input"]
            self.assertEqual(question["text"], "请选择调查范围")
            self.assertEqual(question["reason"], "缺少观察时间")
            self.assertEqual(question["options"], ["今天", "昨天"])
            for reply in (None, "a" * 64):
                body = {
                    "request_id": "bad-" + str(reply),
                    "text": "今天",
                    "expected_context_revision": state["context_revision"],
                }
                if reply is not None:
                    body["reply_to_question_id"] = reply
                rejected = client.post(
                    "/sessions/" + sid + "/messages", json=body, headers=self.headers
                )
                self.assertEqual(rejected.status_code, 409, rejected.text)
                self.assertEqual(
                    rejected.json()["error"]["code"], "QUESTION_REPLY_REQUIRED"
                )
            self.assertEqual(
                client.post("/sessions", json=request, headers=self.headers).json()[
                    "replayed"
                ],
                True,
            )
            bob = {"Authorization": "Bearer " + "c" * 32}
            self.assertEqual(
                client.get("/sessions/" + sid, headers=bob).status_code, 404
            )
            self.assertEqual(client.get("/sessions", headers=bob).json()["items"], [])
            response = client.post(
                "/sessions/" + sid + "/messages",
                json={
                    "request_id": "next",
                    "expected_context_revision": state["context_revision"],
                    "text": "没有新数据，说明缺口",
                    "reply_to_question_id": question["question_id"],
                },
                headers=self.headers,
            )
            self.assertEqual(response.status_code, 200, response.text)
            self.assertEqual(self.wait(client, sid)["state"], "completed")
            activities = client.get(
                "/sessions/" + sid + "/activities", headers=self.headers
            ).json()["items"]
            answered = next(item for item in activities if item["kind"] == "question")
            self.assertEqual(answered["details"]["answer_request_id"], "next")
            self.assertEqual(answered["details"]["answer"], "没有新数据，说明缺口")
            replay = client.post(
                "/sessions/" + sid + "/messages",
                json={
                    "request_id": "next",
                    "expected_context_revision": state["context_revision"],
                    "text": "没有新数据，说明缺口",
                    "reply_to_question_id": question["question_id"],
                },
                headers=self.headers,
            )
            self.assertTrue(replay.json()["replayed"])
            self.assertEqual(len(replay.json()["session"]["messages"]), 2)
            events = client.get(
                "/sessions/" + sid + "/events", headers=self.headers
            ).json()["events"]
            self.assertTrue(any(e["type"] == "TEXT_MESSAGE_CONTENT" for e in events))
            with client.stream(
                "GET",
                "/sessions/" + sid + "/events",
                headers={**self.headers, "Accept": "text/event-stream"},
            ) as response:
                text = "".join(response.iter_text())
            self.assertIn("RUN_FINISHED", text)
            self.assertNotIn("sentinel-model-secret", text)

    def test_activity_api_is_paginated_durable_and_owned(self):
        with TestClient(
            create_app(self.config, Model("final"), self.backend)
        ) as client:
            result = client.post(
                "/sessions",
                json={"request_id": "activities", "text": "核对销售"},
                headers=self.headers,
            ).json()
            sid = result["session"]["session_id"]
            self.wait(client, sid)

            def seed():
                store = client.app.state.service.store
                session = store.get("alice", sid)
                with store.db:
                    for index in range(3):
                        store.activity(
                            session,
                            "plan-" + str(index),
                            "plan",
                            "completed",
                            "核对来源",
                            details={"index": index},
                        )

            client.portal.call(seed)
            url = "/sessions/" + sid + "/activities"
            first = client.get(url + "?limit=2", headers=self.headers)
            self.assertEqual(first.status_code, 200)
            self.assertEqual(len(first.json()["items"]), 2)
            cursor = first.json()["next_cursor"]
            rest = client.get(
                url + "?after=" + str(cursor), headers=self.headers
            ).json()["items"]
            self.assertEqual(len(rest), 2)
            self.assertEqual(
                [item["kind"] for item in first.json()["items"] + rest],
                ["finding", "plan", "plan", "plan"],
            )
            self.assertEqual(
                client.get(
                    url, headers={"Authorization": "Bearer " + "c" * 32}
                ).status_code,
                404,
            )
            self.assertEqual(client.get(url).status_code, 401)
            self.assertEqual(
                client.get(url + "?limit=101", headers=self.headers).status_code, 422
            )
            import jsonschema

            schema = json.loads(
                (ROOT / "config/diagnosis-agent/api.schema.json").read_text()
            )
            jsonschema.Draft202012Validator(
                {"$ref": "#/$defs/activity_page", "$defs": schema["$defs"]}
            ).validate(first.json())

    def test_skill_directory_and_public_plan_use_real_graph_without_forced_report(self):
        model = Model("plan")
        with TestClient(create_app(self.config, model, self.backend)) as client:
            self.assertEqual(client.get("/skills").status_code, 401)
            items = client.get("/skills", headers=self.headers).json()["items"]
            self.assertEqual(len(items), 3)
            self.assertTrue(all(not item["available"] for item in items))
            method = client.get(
                "/skills/flowsql-source-correlation", headers=self.headers
            ).json()
            self.assertIn("未匹配", method["content"])
            self.assertEqual(
                client.get("/skills/not-installed", headers=self.headers).status_code,
                404,
            )
            result = client.post(
                "/sessions",
                json={"request_id": "plan", "text": "核对订单与地区关系"},
                headers=self.headers,
            ).json()
            sid = result["session"]["session_id"]
            state = self.wait(client, sid)
            self.assertEqual(state["state"], "completed", state)
            self.assertEqual(state["artifacts"], [])
            self.assertNotIn("response_rcode", model.instructions)
            self.assertNotIn("latency_ns", model.instructions)
            page = client.get(
                "/sessions/" + sid + "/activities", headers=self.headers
            ).json()
            self.assertEqual(page["items"][0]["kind"], "plan")
            self.assertEqual(page["items"][0]["title"], "核对订单来源")
            self.assertTrue(any(item["kind"] == "finding" for item in page["items"]))
            self.assertEqual(
                client.get(
                    "/skills?session_id=" + sid,
                    headers={"Authorization": "Bearer " + "c" * 32},
                ).status_code,
                404,
            )

    def test_budget_question_is_explicit_and_persisted(self):
        from dataclasses import replace

        config = replace(self.config, budget={**self.config.budget, "model_calls": 1})
        model = Model("plan")
        with TestClient(create_app(config, model, self.backend)) as client:
            result = client.post(
                "/sessions",
                json={"request_id": "budget", "text": "检查订单"},
                headers=self.headers,
            ).json()
            sid = result["session"]["session_id"]
            state = self.wait(client, sid)
            self.assertEqual(state["state"], "waiting_input", state)
            self.assertEqual(state["pending_input"]["kind"], "budget")
            self.assertEqual(model.calls, 1)
            page = client.get(
                "/sessions/" + sid + "/activities", headers=self.headers
            ).json()
            question = next(
                item for item in page["items"] if item["kind"] == "question"
            )
            self.assertEqual(question["details"]["question"], state["pending_input"])
            self.assertFalse(question["details"]["answered"])
            import jsonschema

            jsonschema.Draft202012Validator(
                json.loads(
                    (ROOT / "config/diagnosis-agent/api.schema.json").read_text()
                )
            ).validate(state)

    def test_question_only_context_and_forged_domain_are_checked_before_model(self):
        model = Model("final")
        with TestClient(create_app(self.config, model, self.backend)) as client:
            request = {"request_id": "question", "text": "为什么销售下降？"}
            created = client.post("/sessions", json=request, headers=self.headers)
            self.assertEqual(created.status_code, 200, created.text)
            session = created.json()["session"]
            import jsonschema

            jsonschema.Draft202012Validator(
                json.loads(
                    (ROOT / "config/diagnosis-agent/api.schema.json").read_text()
                )
            ).validate(session)
            self.assertEqual(session["context"]["domain_id"], "owned")
            self.assertEqual(session["context"]["focus"]["question"], request["text"])
            self.assertEqual(session["context"]["source_bindings"], [])
            self.assertEqual(
                self.wait(client, session["session_id"])["state"], "completed"
            )
            calls = model.calls
            self.authorized = False
            repeated = client.post("/sessions", json=request, headers=self.headers)
            self.assertEqual(repeated.status_code, 200, repeated.text)
            self.assertTrue(repeated.json()["replayed"])
            self.assertEqual(model.calls, calls)
            self.authorized = True
            forged = client.post(
                "/sessions",
                json={
                    "request_id": "foreign",
                    "text": "q",
                    "context": {"domain_id": "foreign"},
                },
                headers=self.headers,
            )
            self.assertEqual(forged.status_code, 403, forged.text)
            self.assertEqual(model.calls, calls)
            injected = client.post(
                "/sessions",
                json={
                    "request_id": "injected",
                    "text": "q",
                    "context": {"source_bindings": []},
                },
                headers=self.headers,
            )
            self.assertEqual(injected.status_code, 422, injected.text)

    def test_cancel_and_permission_revalidation(self):
        with TestClient(create_app(self.config, Model("slow"), self.backend)) as client:
            sid = client.post(
                "/sessions",
                json={"request_id": "new", "text": "调查"},
                headers=self.headers,
            ).json()["session"]["session_id"]
            time.sleep(0.05)
            response = client.post(
                "/sessions/" + sid + "/cancel",
                json={"request_id": "cancel", "expected_context_revision": 1},
                headers=self.headers,
            )
            self.assertEqual(response.json()["state"], "cancelling")
            self.assertEqual(self.wait(client, sid)["state"], "cancelled")
            self.authorized = False
            denied = client.post(
                "/sessions/" + sid + "/continue",
                json={
                    "request_id": "resume",
                    "text": "继续",
                    "expected_context_revision": 1,
                },
                headers=self.headers,
            )
            self.assertEqual(denied.status_code, 403)
            self.assertEqual(denied.json()["error"]["code"], "AUTHORIZATION_REQUIRED")
            self.assertEqual(self.wait(client, sid)["state"], "cancelled")

    def test_buffered_stream_yields_to_ready_control_work(self):
        model = Model("buffered")
        with TestClient(create_app(self.config, model, self.backend)) as client:
            sid = client.post(
                "/sessions",
                json={"request_id": "buffered", "text": "调查"},
                headers=self.headers,
            ).json()["session"]["session_id"]
            session = self.wait(client, sid)
            self.assertEqual(session["state"], "completed", session)
            self.assertEqual(session["messages"][-1]["answer"], "片" * 32)
            self.assertGreaterEqual(model.control_observed_at, 1)
            self.assertLess(model.control_observed_at, model.emitted)

    def test_cost_budget_blocks_before_model_request(self):
        self.config.budget["estimated_usd"] = 0.001
        model = Model("final")
        with TestClient(create_app(self.config, model, self.backend)) as client:
            sid = client.post(
                "/sessions",
                json={"request_id": "budget", "text": "调查"},
                headers=self.headers,
            ).json()["session"]["session_id"]
            session = self.wait(client, sid)
            self.assertEqual(session["state"], "waiting_input")
            self.assertEqual(session["error"], "BUDGET_EXHAUSTED")
            self.assertEqual(model.calls, 0)

    def test_model_failure_logs_frames_without_provider_content(self):
        with (
            self.assertLogs("flowsql_diagnosis_agent.server", level="ERROR") as logs,
            TestClient(create_app(self.config, Model("error"), self.backend)) as client,
        ):
            sid = client.post(
                "/sessions",
                json={"request_id": "error", "text": "调查"},
                headers=self.headers,
            ).json()["session"]["session_id"]
            session = self.wait(client, sid)
            self.assertEqual(session["state"], "failed")
            self.assertEqual(session["error"], "MODEL_OR_RUNTIME_ERROR_ValueError")
            self.assertTrue(session["usage"]["model_request_pending"])
            self.assertIsNone(session["usage"]["estimated_usd"])
            self.assertNotIn("sentinel-model-secret", json.dumps(session))
        diagnostic = "\n".join(logs.output)
        self.assertIn("ValueError", diagnostic)
        self.assertIn("test_service.py", diagnostic)
        self.assertIn("astream", diagnostic)
        self.assertNotIn("sentinel-model-secret", diagnostic)

    def test_single_instance_and_retention_snapshot(self):
        self.config.limits["events"] = 8
        with TestClient(
            create_app(self.config, Model("final"), self.backend)
        ) as client:
            with (
                self.assertRaisesRegex(RuntimeError, "already owned"),
                TestClient(create_app(self.config, Model(), self.backend)),
            ):
                pass
            sid = client.post(
                "/sessions",
                json={"request_id": "new", "text": "调查"},
                headers=self.headers,
            ).json()["session"]["session_id"]
            self.wait(client, sid)

            async def add_events():
                service = client.app.state.service
                session = service.store.get("alice", sid)
                for _ in range(12):
                    with service.store.db:
                        service.store.event(session, "CUSTOM", {"state": "completed"})

            client.portal.call(add_events)
            response = client.get("/sessions/" + sid + "/events", headers=self.headers)
            self.assertEqual(response.status_code, 409)
            self.assertEqual(response.json()["snapshot"]["state"], "completed")


if __name__ == "__main__":
    unittest.main()
