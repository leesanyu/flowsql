"""Strong process kill + same disk + actual HTTP response-loss reconciliation."""

import json
import os
import signal
import socket
import sqlite3
import subprocess
import sys
import threading
import time
import unittest
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

import test_service as service_test
from langchain_core.messages import AIMessageChunk

ROOT = service_test.ROOT


class QueryModel:
    def __init__(self):
        self.calls = 0

    def bind_tools(self, _catalog, **_kwargs):
        return self

    def bind(self, **_kwargs):
        return self

    async def astream(self, _messages):
        self.calls += 1
        if self.calls == 1:
            call = {
                "id": "describe",
                "name": "describe_source",
                "args": {
                    "source_ref": {"source_id": "dns", "source_revision": "current"}
                },
            }
        else:
            call = {
                "id": "query",
                "name": "query",
                "args": {
                    "request_id": "stable-query",
                    "source_ref": {"source_id": "dns", "source_revision": "current"},
                    "workflow": [
                        {
                            "type": "filter",
                            "filters": [
                                {
                                    "fid": "run-field",
                                    "rule": {
                                        "type": "comparison",
                                        "op": "eq",
                                        "value": "run",
                                    },
                                }
                            ],
                        },
                        {
                            "type": "view",
                            "query": [{"op": "raw", "fields": ["id-field"]}],
                        },
                    ],
                },
            }
        yield AIMessageChunk(
            content="",
            tool_calls=[call],
            usage_metadata={
                "input_tokens": 50,
                "output_tokens": 10,
                "total_tokens": 60,
            },
        )


def child():
    import uvicorn
    from flowsql_diagnosis_agent.config import Configuration
    from flowsql_diagnosis_agent.server import create_app
    from test_service import Model

    config = Configuration.load(sys.argv[2])
    uvicorn.run(
        create_app(
            config, QueryModel() if sys.argv[3] == "query" else Model(sys.argv[3])
        ),
        host="127.0.0.1",
        port=config.port,
        access_log=False,
    )


class LifecycleTest(unittest.TestCase):
    setUp = service_test.ServiceTest.setUp
    tearDown = service_test.ServiceTest.tearDown

    def test_http_stream_disconnect_does_not_cancel(self):
        import httpx

        class Handler(BaseHTTPRequestHandler):
            def log_message(self, *_args):
                pass

            def do_GET(self):
                data = b'{"tools":[]}'
                self.send_response(200)
                self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                self.wfile.write(data)

            def do_POST(self):
                body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
                assert body["name"] == "list_access_domains"
                data = b'{"domains":[{"domain_id":"owned"}]}'
                self.send_response(200)
                self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                self.wfile.write(data)

        server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        with socket.socket() as sock:
            sock.bind(("127.0.0.1", 0))
            port = sock.getsockname()[1]
        config = json.loads((self.root / "agent.json").read_text())
        config.update(port=port, upstream_url=f"http://127.0.0.1:{server.server_port}")
        (self.root / "agent.json").write_text(json.dumps(config))
        base = f"http://127.0.0.1:{port}"
        with (self.root / "disconnect.log").open("w") as log:
            process = subprocess.Popen(
                [
                    sys.executable,
                    __file__,
                    "--child",
                    str(self.root / "agent.json"),
                    "slow",
                ],
                stdout=log,
                stderr=log,
                start_new_session=True,
            )
            try:
                deadline = time.monotonic() + 10
                while time.monotonic() < deadline:
                    self.assertIsNone(process.poll())
                    try:
                        if httpx.get(base + "/health", timeout=0.2).status_code == 200:
                            break
                    except httpx.HTTPError:
                        time.sleep(0.03)
                else:
                    evidence = (
                        ROOT / "evidence/diagnosis-investigation/lifecycle-startup"
                    )
                    evidence.mkdir(parents=True, exist_ok=True)
                    (
                        evidence
                        / (
                            os.environ.get("FLOWSQL_TEST_RUN_ID", "local")
                            + "-disconnect.log"
                        )
                    ).write_text((self.root / "disconnect.log").read_text())
                    self.fail(
                        "disconnect fixture not ready within 10 seconds; log captured"
                    )
                response = httpx.post(
                    base + "/sessions",
                    headers=self.headers,
                    json={"request_id": "disconnect", "text": "调查"},
                )
                self.assertEqual(response.status_code, 200, response.text)
                sid = response.json()["session"]["session_id"]
                with httpx.stream(
                    "GET",
                    base + "/sessions/" + sid + "/events",
                    headers={**self.headers, "Accept": "text/event-stream"},
                ) as stream:
                    self.assertEqual(stream.status_code, 200)
                    self.assertTrue(next(stream.iter_lines()).startswith("id:"))
                snapshot = httpx.get(
                    base + "/sessions/" + sid, headers=self.headers
                ).json()
                self.assertEqual(snapshot["state"], "running")
                httpx.post(
                    base + "/sessions/" + sid + "/cancel",
                    json={
                        "request_id": "cancel",
                        "expected_context_revision": snapshot["context_revision"],
                    },
                    headers=self.headers,
                )
                deadline = time.monotonic() + 3
                while time.monotonic() < deadline:
                    snapshot = httpx.get(
                        base + "/sessions/" + sid, headers=self.headers
                    ).json()
                    if snapshot["state"] == "cancelled":
                        break
                    time.sleep(0.02)
                self.assertEqual(snapshot["state"], "cancelled", snapshot)
                self.assertIsNone(snapshot["messages"][-1]["answer"])
            finally:
                if process.poll() is None:
                    os.killpg(process.pid, signal.SIGTERM)
                    process.wait(timeout=8)
                server.shutdown()
                server.server_close()

    def test_process_restart_reconciles_without_resubmit(self):
        import httpx

        writes = []
        blocked = threading.Event()
        released = threading.Event()
        source = {"source_id": "dns", "source_revision": "current"}
        catalog = []
        for name in ("agent-data-access", "diagnosis-artifacts"):
            contract = json.loads(
                (ROOT / "config" / name / "api.schema.json").read_text()
            )
            for tool in contract["tools"]:
                tool["inputSchema"]["definitions"] = {
                    **contract.get("definitions", {}),
                    **tool["inputSchema"].get("definitions", {}),
                }
                catalog.append(tool)

        class Handler(BaseHTTPRequestHandler):
            def log_message(self, *_args):
                pass

            def send(self, value):
                data = json.dumps(value).encode()
                self.send_response(200)
                self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                try:
                    self.wfile.write(data)
                except BrokenPipeError:
                    pass

            def do_GET(self):
                self.send({"tools": catalog})

            def do_POST(self):
                body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
                if body["name"] == "list_access_domains":
                    self.send({"domains": [{"domain_id": "owned"}]})
                elif body["name"] == "describe_source":
                    self.send(
                        {
                            "source_ref": body["arguments"]["source_ref"],
                            "description": {
                                "fields": [
                                    {"name": "__npm_run_id", "field_id": "run-field"},
                                    {"name": "dns_id", "field_id": "id-field"},
                                ]
                            },
                        }
                    )
                elif body["name"] == "query":
                    writes.append(body["arguments"]["request_id"])
                    blocked.set()
                    released.wait(20)
                    self.send(
                        {
                            "status": "completed",
                            "operation_id": "op",
                            "result_ref": "result",
                        }
                    )
                elif body["name"] == "get_operation":
                    assert body["arguments"]["request_id"] == writes[0]
                    self.send(
                        {
                            "status": "completed",
                            "operation_id": "op",
                            "result_ref": "result",
                        }
                    )
                else:
                    self.send({})

        server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        server.daemon_threads = True
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        with socket.socket() as sock:
            sock.bind(("127.0.0.1", 0))
            port = sock.getsockname()[1]
        config = json.loads((self.root / "agent.json").read_text())
        config.update(port=port, upstream_url=f"http://127.0.0.1:{server.server_port}")
        (self.root / "agent.json").write_text(json.dumps(config))
        log = (self.root / "process.log").open("w")
        process = None
        base = f"http://127.0.0.1:{port}"

        def start(mode):
            process = subprocess.Popen(
                [
                    sys.executable,
                    __file__,
                    "--child",
                    str(self.root / "agent.json"),
                    mode,
                ],
                stdout=log,
                stderr=log,
                start_new_session=True,
            )
            deadline = time.monotonic() + 10
            while time.monotonic() < deadline:
                if process.poll() is not None:
                    raise AssertionError((self.root / "process.log").read_text())
                try:
                    if httpx.get(base + "/health", timeout=0.2).status_code == 200:
                        return process
                except httpx.HTTPError:
                    time.sleep(0.03)
            evidence = ROOT / "evidence/diagnosis-investigation/lifecycle-startup"
            evidence.mkdir(parents=True, exist_ok=True)
            (
                evidence
                / (os.environ.get("FLOWSQL_TEST_RUN_ID", "local") + "-" + mode + ".log")
            ).write_text((self.root / "process.log").read_text())
            os.killpg(process.pid, signal.SIGTERM)
            try:
                process.wait(timeout=3)
            except subprocess.TimeoutExpired:
                os.killpg(process.pid, signal.SIGKILL)
                process.wait(timeout=3)
            raise AssertionError("process not ready within 10 seconds; log captured")

        try:
            process = start("query")
            response = httpx.post(
                base + "/sessions",
                headers=self.headers,
                json={
                    "request_id": "create",
                    "text": "DNS",
                    "context": {
                        "handoffs": [
                            {
                                "source_ref": source,
                                "filters": [
                                    {
                                        "fid": "run-field",
                                        "rule": {
                                            "type": "comparison",
                                            "op": "eq",
                                            "value": "run",
                                        },
                                    }
                                ],
                            }
                        ]
                    },
                },
            )
            self.assertEqual(response.status_code, 200, response.text)
            sid = response.json()["session"]["session_id"]
            self.assertTrue(
                blocked.wait(10),
                httpx.get(base + "/sessions/" + sid, headers=self.headers).text,
            )
            os.killpg(process.pid, signal.SIGKILL)
            process.wait(timeout=5)
            db = sqlite3.connect(self.root / "state.sqlite")
            self.assertEqual(
                db.execute(
                    "SELECT state FROM operations WHERE tool='query'"
                ).fetchone()[0],
                "prepared",
            )
            db.close()
            released.set()
            process = start("final")
            recovered = httpx.get(
                base + "/sessions/" + sid, headers=self.headers
            ).json()
            self.assertEqual(recovered["state"], "interrupted")
            self.assertEqual(
                httpx.post(
                    base + "/sessions/" + sid + "/messages",
                    headers=self.headers,
                    json={
                        "request_id": "bad",
                        "text": "next",
                        "expected_context_revision": recovered["context_revision"],
                    },
                ).status_code,
                409,
            )
            httpx.post(
                base + "/sessions/" + sid + "/continue",
                headers=self.headers,
                json={
                    "request_id": "resume",
                    "text": "核对已有查询，说明缺口",
                    "expected_context_revision": recovered["context_revision"],
                },
            )
            for _ in range(200):
                recovered = httpx.get(
                    base + "/sessions/" + sid, headers=self.headers
                ).json()
                if recovered["state"] not in ("queued", "running"):
                    break
                time.sleep(0.02)
            self.assertEqual(recovered["state"], "completed", recovered)
            self.assertEqual(len(writes), 1)
            self.assertIn(
                {"kind": "result_ref", "id": "result"}, recovered["artifacts"]
            )
            events = httpx.get(
                base + "/sessions/" + sid + "/events", headers=self.headers
            ).json()["events"]
            self.assertEqual(len({e["sequence"] for e in events}), len(events))
        finally:
            released.set()
            if process is not None and process.poll() is None:
                process.terminate()
                process.wait(timeout=10)
            log.close()
            server.shutdown()
            server.server_close()
            thread.join()


if __name__ == "__main__":
    if len(sys.argv) > 1 and sys.argv[1] == "--child":
        child()
    else:
        unittest.main()
