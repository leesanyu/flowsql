"""Real optional plugin, installed MCP and browser share ownership and permissions."""

import asyncio
import base64
import hashlib
import importlib.util
import json
import os
import secrets
import signal
import socket
import sqlite3
import subprocess
import sys
import tempfile
import time
from contextlib import AsyncExitStack
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
SUBJECTS = ("alice", "bob", "reader", "writer", "source_only")
WRITES = {"save_evidence", "save_report", "save_selection", "save_task_report"}


def free_port():
    with socket.socket() as reservation:
        reservation.bind(("127.0.0.1", 0))
        return reservation.getsockname()[1]


def stop(process):
    if process is not None and process.poll() is None:
        process.terminate()
        try:
            process.wait(timeout=8)
        except subprocess.TimeoutExpired:
            os.killpg(process.pid, signal.SIGKILL)
            process.wait(timeout=3)


async def run(output, node):
    import httpx
    from mcp.client.streamable_http import streamable_http_client

    from mcp import ClientSession

    fixture = Path(tempfile.mkdtemp(prefix="flowsql-artifact-access-"))
    evidence = (
        ROOT
        / "evidence/diagnosis-artifacts/t4/access"
        / os.environ.get("FLOWSQL_TEST_RUN_ID", secrets.token_hex(6))
    )
    evidence.mkdir(parents=True, exist_ok=True)
    flow_url = f"http://127.0.0.1:{free_port()}"
    mcp_url = f"http://127.0.0.1:{free_port()}/mcp"
    tokens = {name: secrets.token_urlsafe(32) for name in SUBJECTS}
    mcp_tokens = {name: secrets.token_urlsafe(32) for name in SUBJECTS}
    environment = dict(os.environ, LD_LIBRARY_PATH=str(output))
    environment.pop("PYTHONPATH", None)
    for name in SUBJECTS:
        environment[f"ACCESS_FLOW_{name.upper()}"] = tokens[name]
        environment[f"ACCESS_MCP_{name.upper()}"] = mcp_tokens[name]
    source = fixture / "source.db"
    with sqlite3.connect(source) as db:
        db.executescript(
            "CREATE TABLE observations(label TEXT,record INTEGER,value REAL);"
            "INSERT INTO observations VALUES('实际观测',9007199254740993,12.5),('空值',NULL,NULL);"
        )
    grant = {
        "locator": {
            "kind": "database_table",
            "type": "sqlite",
            "name": "fixture",
            "schema": "main",
            "table": "observations",
        },
        "operations": ["query"],
    }
    (fixture / "policy.json").write_text(
        json.dumps(
            {
                "subjects": [
                    {
                        "principal": name,
                        "token_env": f"ACCESS_FLOW_{name.upper()}",
                        "sources": [] if name == "bob" else [grant],
                    }
                    for name in SUBJECTS
                ]
            }
        )
    )
    contract = json.loads(
        (ROOT / "config/diagnosis-artifacts/api.schema.json").read_text()
    )
    names = {tool["name"] for tool in contract["tools"]}
    assert len(names) == 13 and WRITES < names
    artifact_config = {
        "state_path": str(fixture / "artifacts.db"),
        "contract_file": str(ROOT / "config/diagnosis-artifacts/api.schema.json"),
    }
    base_plugins = [{"name": str(output / "libflowsql_data_access.so")}]
    source_plugins = [
        {
            "name": str(output / "libflowsql_config_channel.so"),
            "option": f"db_path={fixture}/config.db",
        },
        {
            "name": str(output / "libflowsql_database.so"),
            "option": f"type=sqlite;name=fixture;path={source}",
        },
    ]
    artifact_plugin = {
        "name": str(output / "libflowsql_diagnosis_artifacts.so"),
        "option": f"config_file={fixture}/artifacts.json",
    }
    service = {
        "host": "127.0.0.1",
        "port": int(flow_url.rsplit(":", 1)[1]),
        "policy_file": str(fixture / "policy.json"),
        "state_path": str(fixture / "access.db"),
        "contract_file": str(ROOT / "config/agent-data-access/api.schema.json"),
        "browser_origins": [flow_url],
    }
    (fixture / "mcp.json").write_text(
        json.dumps(
            {
                "host": "127.0.0.1",
                "port": int(mcp_url.split(":")[-1].split("/")[0]),
                "public_url": mcp_url,
                "upstream_url": flow_url,
                "bindings": [
                    {
                        "principal": name,
                        "token_env": f"ACCESS_MCP_{name.upper()}",
                        "upstream_token_env": f"ACCESS_FLOW_{name.upper()}",
                    }
                    for name in SUBJECTS
                ],
            }
        )
    )
    flow, adapter = None, None
    log = (fixture / "processes.log").open("w")
    checks = []

    async with httpx.AsyncClient(
        base_url=flow_url, trust_env=False, timeout=15
    ) as direct:

        async def start_flow(enabled, restricted=False, with_source=True):
            nonlocal flow
            await asyncio.to_thread(stop, flow)
            permissions = {
                name: ["read", "write"] for name in SUBJECTS if name != "source_only"
            }
            if restricted:
                permissions.update(reader=["read"], writer=["write"])
            artifact_config["subjects"] = [
                {"principal": name, "permissions": value}
                for name, value in permissions.items()
            ]
            (fixture / "artifacts.json").write_text(json.dumps(artifact_config))
            # F2 is deliberately before F1: interfaces must all be loaded before Start.
            plugins = (
                ([artifact_plugin] if enabled else [])
                + base_plugins
                + (source_plugins if with_source else [])
            )
            (fixture / "deploy.json").write_text(
                json.dumps(
                    {
                        "services": [
                            {
                                "name": "controlled",
                                "option": json.dumps(service),
                                "plugins": plugins,
                            }
                        ]
                    }
                )
            )
            flow = await asyncio.to_thread(
                subprocess.Popen,
                [str(output / "flowsql"), "--config", str(fixture / "deploy.json")],
                cwd=fixture,
                env=environment,
                stdout=log,
                stderr=log,
                start_new_session=True,
            )
            deadline = time.monotonic() + 12
            while time.monotonic() < deadline and flow.poll() is None:
                try:
                    if (await direct.get("/health", timeout=1)).status_code == 200:
                        return
                except httpx.TransportError:
                    pass
                await asyncio.sleep(0.05)
            raise AssertionError(
                "isolated framework did not become ready; private processes.log"
            )

        async def http_call(
            principal, name, arguments, status=200, code=None, origin=None
        ):
            headers = {"Authorization": "Bearer " + tokens[principal]}
            if origin:
                headers["Origin"] = origin
            response = await direct.post(
                "/data-access/call",
                headers=headers,
                json={"name": name, "arguments": arguments},
            )
            assert response.status_code == status, (
                name,
                response.status_code,
                response.text,
            )
            payload = response.json()
            if code:
                assert payload["error"]["code"] == code, payload
                assert set(payload) == {"error"}
            else:
                assert response.headers["cache-control"] == "no-store"
            return payload

        async def mcp_call(session, name, arguments, code=None):
            result = await session.call_tool(name, arguments)
            assert result.isError == bool(code), (name, result)
            payload = result.structuredContent
            if code:
                assert payload["error"]["code"] == code, payload
                assert set(payload) == {"error"}
            return payload

        async def discovery(session, principal, enabled, allowed):
            response = await direct.get(
                "/data-access/tools",
                headers={"Authorization": "Bearer " + tokens[principal]},
            )
            assert response.status_code == 200
            http_tools = {tool["name"]: tool for tool in response.json()["tools"]}
            mcp_tools = {tool.name: tool for tool in (await session.list_tools()).tools}
            assert http_tools.keys() == mcp_tools.keys()
            assert (http_tools.keys() & names) == (allowed if enabled else set())
            for name, tool in http_tools.items():
                published = mcp_tools[name]
                assert published.inputSchema == tool["inputSchema"]
                assert published.outputSchema == tool["outputSchema"]
                assert published.description == tool["description"]

        async def export(session, report, request):
            args = {
                "request_id": request,
                "report_id": report["report_id"],
                "revision": 1,
                "format": "markdown",
            }
            state = await mcp_call(session, "export_report", args)
            deadline = time.monotonic() + 15
            while (
                state["status"] in ("queued", "running") and time.monotonic() < deadline
            ):
                await asyncio.sleep(0.02)
                state = await mcp_call(
                    session, "get_artifact_operation", {"request_id": request}
                )
            assert state["status"] == "completed", state
            assert (
                await http_call(
                    "alice" if request == "alice-export" else "reader",
                    "export_report",
                    args,
                )
            ) == state
            return state

        try:
            await start_flow(False)
            adapter = await asyncio.to_thread(
                subprocess.Popen,
                [
                    sys.executable,
                    "-m",
                    "flowsql_mcp",
                    "--config",
                    str(fixture / "mcp.json"),
                ],
                cwd=fixture,
                env=environment,
                stdout=log,
                stderr=log,
                start_new_session=True,
            )
            deadline = time.monotonic() + 12
            while time.monotonic() < deadline and adapter.poll() is None:
                try:
                    if (
                        await direct.get(mcp_url.replace("/mcp", "/ready"), timeout=1)
                    ).status_code == 200:
                        break
                except httpx.TransportError:
                    pass
                await asyncio.sleep(0.05)
            else:
                raise AssertionError("installed independent MCP did not become ready")
            adapter_pid = adapter.pid
            async with AsyncExitStack() as stack:
                sessions = {}
                for name in SUBJECTS:
                    client = await stack.enter_async_context(
                        httpx.AsyncClient(
                            headers={"Authorization": "Bearer " + mcp_tokens[name]},
                            trust_env=False,
                        )
                    )
                    read, write, _ = await stack.enter_async_context(
                        streamable_http_client(mcp_url, http_client=client)
                    )
                    sessions[name] = await stack.enter_async_context(
                        ClientSession(read, write)
                    )
                    await sessions[name].initialize()
                alice = sessions["alice"]
                await discovery(alice, "alice", False, names)
                for name in names:
                    await http_call("alice", name, {}, 422, "UNSUPPORTED_OPERATION")
                    await mcp_call(alice, name, {}, "UNSUPPORTED_OPERATION")
                assert (await direct.get("/artifacts/")).status_code == 404
                checks.append(
                    "absent module publishes/calls no artifact tools or reader"
                )

                await start_flow(True)
                await discovery(alice, "alice", True, names)
                await discovery(sessions["source_only"], "source_only", True, set())
                assert (
                    len((await http_call("source_only", "list_sources", {}))["sources"])
                    == 1
                )
                report_args, reports, saved = {}, {}, {}
                for principal in ("alice", "reader", "writer"):
                    listing = await http_call(principal, "list_sources", {})
                    source_ref = listing["sources"][0]["source_ref"]
                    submitted = await http_call(
                        principal,
                        "query",
                        {
                            "request_id": "query",
                            "source_ref": source_ref,
                            "workflow": [
                                {
                                    "type": "view",
                                    "query": [{"op": "raw", "fields": ["f0", "f1", "f2"]}],
                                }
                            ],
                        },
                    )
                    deadline = time.monotonic() + 8
                    while (
                        submitted["status"] in ("queued", "running")
                        and time.monotonic() < deadline
                    ):
                        await asyncio.sleep(0.02)
                        submitted = await http_call(
                            principal,
                            "get_operation",
                            {"operation_id": submitted["operation_id"]},
                        )
                    assert submitted["status"] == "completed", submitted
                    saved[principal] = await mcp_call(
                        sessions[principal],
                        "save_evidence",
                        {"request_id": "save", "result_ref": submitted["result_ref"]},
                    )
                    evidence_id = saved[principal]["evidence_id"]
                    report_args[principal] = {
                        "request_id": "report",
                        "expected_revision": 0,
                        "report": {
                            "title": principal + " 私有观测报告",
                            "context": {
                                "revision": "context",
                                "purpose": "ordinary access",
                                "observation": "historical",
                            },
                            "evidence_ids": [evidence_id],
                            "blocks": [
                                {
                                    "block_id": "bar",
                                    "kind": "bar",
                                    "evidence_id": evidence_id,
                                    "mapping": {"x": "f0", "y": "f2"},
                                }
                            ],
                            "findings": [],
                            "author": {"kind": "program"},
                        },
                    }
                    reports[principal] = await mcp_call(
                        sessions[principal], "save_report", report_args[principal]
                    )
                raw = await mcp_call(
                    alice,
                    "get_evidence",
                    {"evidence_id": saved["alice"]["evidence_id"]},
                )
                assert raw["rows"][0][1] == {
                    "type": "int64",
                    "value": "9007199254740993",
                }
                selected_args = {
                    "request_id": "selection",
                    "report_id": reports["alice"]["report_id"],
                    "report_revision": 1,
                    "block_id": "bar",
                    "rows": [0],
                }
                selected = await mcp_call(alice, "save_selection", selected_args)
                selection = await mcp_call(
                    alice, "get_selection", {"selection_id": selected["selection_id"]}
                )
                assert selection["fields"] == ["f0", "f2"]
                assert selection["values"] == [raw["rows"][0][0], raw["rows"][0][2]]
                exported = await export(alice, reports["alice"], "alice-export")
                checks.append(
                    "MCP saves real exact evidence/report/selection and exports without Agent"
                )

                with sqlite3.connect(source) as db:
                    db.execute("DROP TABLE observations")
                await start_flow(True, restricted=True, with_source=False)
                allowed = {
                    "reader": names - WRITES,
                    "writer": WRITES,
                    "source_only": set(),
                }
                for principal in SUBJECTS:
                    await discovery(
                        sessions[principal],
                        principal,
                        True,
                        allowed.get(principal, names),
                    )
                    browser_tools = await direct.get(
                        "/data-access/tools",
                        headers={
                            "Authorization": "Bearer " + tokens[principal],
                            "Origin": flow_url,
                        },
                    )
                    assert {
                        t["name"] for t in browser_tools.json()["tools"]
                    } == allowed.get(principal, names)
                    for name in names - allowed.get(principal, names):
                        await http_call(
                            principal, name, {}, 422, "UNSUPPORTED_OPERATION"
                        )
                        await mcp_call(
                            sessions[principal], name, {}, "UNSUPPORTED_OPERATION"
                        )
                for principal in ("alice", "reader"):
                    item = await mcp_call(
                        sessions[principal],
                        "get_report",
                        {"report_id": reports[principal]["report_id"]},
                    )
                    assert item == await http_call(
                        principal, "get_report", {"report_id": item["report_id"]}
                    )
                    assert item["owner"] == principal
                await http_call("writer", "save_report", report_args["writer"])
                await mcp_call(sessions["writer"], "save_report", report_args["writer"])
                reader_export = await export(
                    sessions["reader"], reports["reader"], "reader-export"
                )
                checks.append(
                    "read/write/source-only permissions remain independent after restart without source plugins"
                )

                evidence_id, report_id = (
                    saved["alice"]["evidence_id"],
                    reports["alice"]["report_id"],
                )
                owned = {
                    "get_evidence": {"evidence_id": evidence_id},
                    "get_report": {"report_id": report_id},
                    "get_selection": {"selection_id": selection["selection_id"]},
                    "get_artifact_operation": {"request_id": "alice-export"},
                    "get_artifact_image": {
                        "report_id": report_id,
                        "revision": 1,
                        "block_id": "bar",
                    },
                    "read_artifact_export": {
                        "operation_id": exported["operation_id"],
                        "limit": 65536,
                    },
                    "cancel_artifact_export": {
                        "operation_id": exported["operation_id"]
                    },
                    "export_report": {
                        "request_id": "foreign-export",
                        "report_id": report_id,
                        "revision": 1,
                        "format": "markdown",
                    },
                }
                for name, args in owned.items():
                    for principal in ("bob", "reader"):
                        await http_call(principal, name, args, 404, "NOT_FOUND")
                        await mcp_call(sessions[principal], name, args, "NOT_FOUND")
                    if name != "export_report":
                        assert await mcp_call(alice, name, args) == await http_call(
                            "alice", name, args
                        )
                for name, args in {
                    "save_selection": selected_args,
                    "save_report": report_args["alice"],
                }.items():
                    await http_call("bob", name, args, 404, "NOT_FOUND")
                    await mcp_call(sessions["bob"], name, args, "NOT_FOUND")
                for kind in ("evidence", "report", "selection"):
                    listing = await mcp_call(
                        sessions["bob"], "list_artifacts", {"kind": kind}
                    )
                    assert listing == await http_call(
                        "bob", "list_artifacts", {"kind": kind}
                    )
                    assert not listing["items"]
                checks.append(
                    "foreign evidence/report/selection/image/operation/export and references denied across HTTP/MCP"
                )

                for token in (None, tokens["alice"] + "-invalid", mcp_tokens["alice"]):
                    headers = (
                        {} if token is None else {"Authorization": "Bearer " + token}
                    )
                    denied = await direct.post(
                        "/data-access/call",
                        headers=headers,
                        json={
                            "name": "get_report",
                            "arguments": {"report_id": report_id},
                        },
                    )
                    assert denied.status_code == 401
                assert (
                    await direct.get("/data-access/tools?token=" + tokens["alice"])
                ).status_code == 401
                for token in (None, tokens["alice"], mcp_tokens["alice"] + "-invalid"):
                    headers = {"Accept": "application/json, text/event-stream"}
                    if token:
                        headers["Authorization"] = "Bearer " + token
                    assert (
                        await direct.post(mcp_url, headers=headers, json={})
                    ).status_code == 401
                for name, args in owned.items():
                    await http_call(
                        "alice",
                        name,
                        args,
                        403,
                        "FORBIDDEN",
                        "https://unapproved.invalid",
                    )
                await http_call(
                    "alice", "list_sources", {}, 422, "UNSUPPORTED_OPERATION", flow_url
                )
                preflight = await direct.options(
                    "/data-access/call",
                    headers={
                        "Origin": flow_url,
                        "Access-Control-Request-Method": "POST",
                        "Access-Control-Request-Headers": "authorization,content-type",
                    },
                )
                assert (
                    preflight.status_code == 204
                    and preflight.headers["access-control-allow-origin"] == flow_url
                )
                assert "access-control-allow-credentials" not in preflight.headers
                for path in (
                    "/artifacts/export.mjs",
                    "/artifacts/render.mjs",
                    "/artifacts/artifacts.db",
                    "/scheduler/batch/submit",
                ):
                    assert (await direct.get(path)).status_code == 404
                public = await direct.get("/artifacts/")
                assert public.status_code == 200 and report_id not in public.text
                assert (
                    "frame-ancestors 'self'"
                    in public.headers["content-security-policy"]
                )
                checks.append(
                    "Bearer/Origin/credentials and public resource allowlist enforce ingress boundary"
                )

                chunk = await mcp_call(
                    alice, "read_artifact_export", owned["read_artifact_export"]
                )
                data = base64.b64decode(chunk["data_base64"], validate=True)
                assert (
                    not chunk["has_more"]
                    and hashlib.sha256(data).hexdigest() == exported["content_sha256"]
                )
                private = fixture / "browser-private.json"
                private.write_text(
                    json.dumps(
                        {
                            "base": flow_url,
                            "tokens": tokens,
                            "report": await http_call(
                                "alice", "get_report", {"report_id": report_id}
                            ),
                            "evidence": raw,
                            "selection": selection,
                            "exported": exported,
                            "reader_export": reader_export,
                            "reports": reports,
                            "owned": owned,
                        }
                    )
                )
                private.chmod(0o600)
                await asyncio.to_thread(
                    subprocess.run,
                    [
                        node,
                        str(Path(__file__).with_name("access_browser.mjs")),
                        str(private),
                        str(evidence),
                    ],
                    check=True,
                    timeout=90,
                    env=environment,
                )
                assert adapter.pid == adapter_pid and adapter.poll() is None
                assert (
                    await http_call(
                        "alice", "get_evidence", {"evidence_id": evidence_id}
                    )
                    == raw
                )
                checks.append(
                    "real browser shares immutable objects and authenticated chunks; no credential persistence"
                )
                await start_flow(False, with_source=False)
                await discovery(alice, "alice", False, names)
                await mcp_call(
                    alice,
                    "get_report",
                    {"report_id": report_id},
                    "UNSUPPORTED_OPERATION",
                )
                assert (await direct.get("/artifacts/")).status_code == 404
                checks.append(
                    "same MCP process discovers plugin installation/removal without stale tools"
                )
            result = {
                "status": "passed",
                "checks": checks,
                "subjects": len(SUBJECTS),
                "artifact_tools": len(names),
                "agent_started": False,
                "source_removed": True,
                "mcp_restarted": False,
            }
            (evidence / "result.json").write_text(
                json.dumps(result, ensure_ascii=False, indent=2) + "\n"
            )
            print(
                "PASS optional plugin, 5 permission profiles, HTTP/MCP/browser isolation and independent historical reads"
            )
        finally:
            await asyncio.to_thread(stop, adapter)
            await asyncio.to_thread(stop, flow)
            log.close()


if __name__ == "__main__":
    python = os.environ.get("FLOWSQL_TEST_MCP_PYTHON", sys.executable)
    if Path(python).absolute() != Path(sys.executable).absolute():
        os.execv(python, [python, str(Path(__file__).resolve()), *sys.argv[1:]])
    package = importlib.util.find_spec("flowsql_mcp")
    assert (
        package and package.origin and not Path(package.origin).is_relative_to(ROOT)
    ), "requires installed MCP package; set FLOWSQL_TEST_MCP_PYTHON"
    asyncio.run(run(Path(sys.argv[1]).resolve(), sys.argv[2]))
