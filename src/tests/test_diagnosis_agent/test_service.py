"""Real ASGI application and graph, with only the paid model and F1 replaced."""

import json
import os
import tempfile
import time
import unittest
from pathlib import Path
from unittest.mock import patch

import httpx
from fastapi.testclient import TestClient
from flowsql_diagnosis_agent.config import Configuration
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
                    "args": {"question": "请选择调查范围"},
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
        def handle(_request):
            return (
                httpx.Response(200, json={"tools": []})
                if self.authorized
                else httpx.Response(403, json={"error": {"code": "FORBIDDEN"}})
            )

        return Backend(url, token, httpx.MockTransport(handle))

    def wait(self, client, sid):
        for _ in range(200):
            result = client.get("/sessions/" + sid, headers=self.headers).json()
            if result["state"] not in ("queued", "running", "cancelling"):
                return result
            time.sleep(0.01)
        self.fail("run did not finish")

    def test_wait_input_continue_stream_and_isolation(self):
        with TestClient(create_app(self.config, Model(), self.backend)) as client:
            self.assertEqual(client.get("/health").status_code, 200)
            request = {"request_id": "new", "text": "调查DNS"}
            self.assertEqual(client.post("/sessions", json=request).status_code, 401)
            result = client.post("/sessions", json=request, headers=self.headers).json()
            sid = result["session"]["session_id"]
            state = self.wait(client, sid)
            self.assertEqual(state["state"], "waiting_input", state)
            self.assertEqual(state["pending_input"], "请选择调查范围")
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
                json={"request_id": "next", "text": "没有新数据，说明缺口"},
                headers=self.headers,
            )
            self.assertEqual(response.status_code, 200, response.text)
            self.assertEqual(self.wait(client, sid)["state"], "completed")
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

    def test_cancel_and_permission_revalidation(self):
        with TestClient(create_app(self.config, Model("slow"), self.backend)) as client:
            sid = client.post(
                "/sessions",
                json={"request_id": "new", "text": "调查"},
                headers=self.headers,
            ).json()["session"]["session_id"]
            time.sleep(0.05)
            response = client.post("/sessions/" + sid + "/cancel", headers=self.headers)
            self.assertEqual(response.json()["state"], "cancelling")
            self.assertEqual(self.wait(client, sid)["state"], "cancelled")
            self.authorized = False
            client.post(
                "/sessions/" + sid + "/continue",
                json={"request_id": "resume", "text": "继续"},
                headers=self.headers,
            )
            self.assertEqual(self.wait(client, sid)["state"], "authorization_required")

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
