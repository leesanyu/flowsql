"""Actual Codex + installed MCP + NPM/F2. Missing provider is a failure."""

import hashlib
import json
import os
import shutil
import signal
import subprocess
import sys
import time
import zipfile
from pathlib import Path

from host_fixture import ROOT, InvestigationFixture, private_json
from test_environment.models import codex_runtime, estimated_cost


def invoke(
    fixture,
    prompt,
    name,
    *,
    max_calls=80,
    response_schema=None,
    input_context=None,
    runtime=None,
):
    selected, model_arguments, model_environment = runtime or codex_runtime()
    host_version = subprocess.check_output(["codex", "--version"], text=True).strip()
    workspace = fixture.root / name
    workspace.mkdir()
    target = workspace / ".agents/skills/flowsql-dns-diagnosis"
    target.parent.mkdir(parents=True)
    shutil.copytree(ROOT / "skills/flowsql-dns-diagnosis", target)
    if input_context is not None:
        private_json(workspace / "investigation.json", input_context)
        (fixture.evidence / (name + "-input.json")).write_text(
            json.dumps(input_context, ensure_ascii=False, indent=2)
        )
    (fixture.evidence / (name + "-prompt.txt")).write_text(prompt)
    schema = workspace / "response.schema.json"
    private_json(
        schema,
        response_schema
        or {
            "type": "object",
            "properties": {"report_id": {"type": "string", "minLength": 1}},
            "required": ["report_id"],
            "additionalProperties": False,
        },
    )
    output = workspace / "response.json"
    contracts = json.loads(
        (ROOT / "config/diagnosis-skills/evaluation.json").read_text()
    )["tool_contracts"]
    approved = [tool for contract in contracts for tool in contract["tools"]]
    if max_calls == 0:
        approved = []
    # This owned fixture is explicitly authorized for the frozen F1/F2 tools.
    # Keep the host filesystem read-only and grant no server-wide default.
    tool_policy = ",".join(
        tool + '={approval_mode="approve",output_token_limit=160000}'
        for tool in approved
    )
    started = time.monotonic()
    process = subprocess.Popen(
        [
            "codex",
            "exec",
            "--ephemeral",
            "--skip-git-repo-check",
            "--sandbox",
            "read-only",
            *model_arguments,
            "-c",
            'approval_policy="never"',
            "-c",
            "mcp_servers.flowsql.url=" + json.dumps(fixture.mcp_url),
            "-c",
            'mcp_servers.flowsql.bearer_token_env_var="MCP_ALICE_TOKEN"',
            "-c",
            "mcp_servers.flowsql.enabled_tools=" + json.dumps(approved),
            "-c",
            "mcp_servers.flowsql.enabled=" + ("false" if max_calls == 0 else "true"),
            "-c",
            "mcp_servers.flowsql.tools={" + tool_policy + "}",
            "-c",
            "mcp_servers.flowsql.tool_input_schema_max_bytes=131072",
            "--json",
            "--output-schema",
            str(schema),
            "--output-last-message",
            str(output),
            prompt,
        ],
        cwd=workspace,
        env=dict(fixture.environment, **model_environment),
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        start_new_session=True,
    )
    timed_out = False
    try:
        stdout, stderr = process.communicate(timeout=180)
    except subprocess.TimeoutExpired:
        timed_out = True
        os.killpg(process.pid, signal.SIGKILL)
        stdout, stderr = process.communicate()
    events = []
    for line in stdout.splitlines():
        events.append(json.loads(line))
    encoded = json.dumps(events, ensure_ascii=False, indent=2)
    for secret in [
        *fixture.tokens.values(),
        *fixture.mcp_tokens.values(),
        *model_environment.values(),
    ]:
        encoded = encoded.replace(secret, "[REDACTED]")
        stderr = stderr.replace(secret, "[REDACTED]")
    trace = fixture.evidence / (name + "-events.json")
    trace.write_text(encoded)
    (fixture.evidence / (name + "-stderr.log")).write_text(stderr)
    calls = [
        event["item"]
        for event in events
        if event.get("type") == "item.completed"
        and event.get("item", {}).get("type") == "mcp_tool_call"
    ]
    telemetry = {
        "host": host_version,
        "model_alias": selected["model"],
        "reasoning_effort": selected["reasoning_effort"],
        "model_configuration": selected,
        "elapsed_ms": round((time.monotonic() - started) * 1000),
        "tool_calls": len(calls),
        "usage": [e.get("usage") for e in events if e.get("type") == "turn.completed"],
        "cost": {"usd": None, "kind": "unknown"},
        "timeout": timed_out,
        "exit_code": process.returncode,
        "stderr_bytes": len(stderr),
        "trace_sha256": hashlib.sha256(encoded.encode()).hexdigest(),
    }
    usage = telemetry["usage"]
    telemetry["estimated_cost_usd"] = estimated_cost(usage, selected["pricing"])
    telemetry["estimate_basis"] = selected["pricing"]["basis"]
    (fixture.evidence / (name + "-telemetry.json")).write_text(
        json.dumps(telemetry, indent=2)
    )
    assert not timed_out, "actual host exceeded 180 seconds; partial trace retained"
    assert process.returncode == 0, "actual host failed; inspect structured trace"
    assert len(calls) <= max_calls, "actual host exceeded its tool-call budget"
    assert usage, (
        "completed host must report token usage; unknown usage cannot pass budget"
    )
    assert telemetry["estimated_cost_usd"] <= 1.5, (
        "actual host exceeded per-run estimated budget"
    )
    return json.loads(output.read_text()), calls


def main():
    evidence = (
        ROOT
        / "evidence/diagnosis-skills/t2"
        / os.environ.get("FLOWSQL_TEST_RUN_ID", "manual")
    )
    with InvestigationFixture(Path(sys.argv[1]).resolve(), evidence) as fixture:
        basis = fixture.analyze()
        relation = next(
            r
            for r in basis["derived_sources"]
            if r["locator"]["table"].endswith("dns_transaction_ipv6_final")
        )
        context = {
            "revision": "dns-debug-context",
            "purpose": "IPv6 DNS 观测调查",
            "observation": "historical",
        }
        prompt = (
            "使用 $flowsql-dns-diagnosis 完成真实调查。你已获准通过 flowsql MCP 读取下列来源并保存证据/报告；"
            "不需要再次请求确认，不使用 Shell 直连数据库，不读取其他本地文件（除技能与引用）。"
            "问题：这些 IPv6 DNS 事务的响应、时延与观测缺口如何？能否确定服务端故障？"
            "用工具读取当前字段说明，查询完整范围和有效时延，保存实际表格和至少一张适当图形，"
            "保存有数值引用的报告，分别写事实、候选解释、反证、缺口与下一步。"
            "先完成最小报告：合并必要聚合，保留一张实际表和一张分组条形图；"
            "主表为实际原始事务，只保留实体身份、运行身份、观测状态、响应结果、时延及有效性所需列；"
            "只为文字结论的数值添加 row/field_id/value claims，不逐格重复引用。"
            "报告 context 使用下面的 AnalysisContext；不自行生成统计数值。最终只返回 report_id。"
            "本次限制：180秒、最多80工具调用，错误保留证据与缺口，不编造结果。\n"
            + json.dumps(
                {
                    "analysis_context": context,
                    "source": relation,
                    "npm_run_id": basis["managed_result"]["run_id"],
                },
                ensure_ascii=False,
            )
        )
        result, calls = invoke(fixture, prompt, "initial")
        report = fixture.access.call("get_report", {"report_id": result["report_id"]})
        (evidence / "report.json").write_text(
            json.dumps(report, ensure_ascii=False, indent=2)
        )
        kinds = {block["kind"] for block in report["blocks"]}
        assert "table" in kinds and len(kinds - {"table", "text"}) >= 1
        assert report["evidence_ids"]
        assert any(finding.get("claims") for finding in report["findings"])
        names = {item["tool"] for item in calls}
        assert {
            "describe_source",
            "query",
            "save_evidence",
            "save_report",
            "get_report",
        } <= names
        for block in report["blocks"]:
            if block["kind"] != "table":
                continue
            data = fixture.access.call(
                "get_evidence", {"evidence_id": block["evidence_id"], "limit": 3}
            )
            columns = {
                field["name"]: index for index, field in enumerate(data["fields"])
            }
            if "entity_instance_id" in columns:
                entity = data["rows"][0][columns["entity_instance_id"]]
                primary = block
                break
        else:
            raise AssertionError(
                "actual raw transaction table with entity identity required"
            )
        private_json(
            fixture.root / "browser.json",
            {
                "base": fixture.base,
                "token": fixture.tokens["alice"],
                "report": report,
                "block_id": primary["block_id"],
                "downloads": str(fixture.root / "downloads"),
            },
        )
        subprocess.run(
            [
                "node",
                str(Path(__file__).with_name("standard_browser.mjs")),
                str(fixture.root / "browser.json"),
                str(evidence),
            ],
            env=fixture.environment,
            timeout=80,
            check=True,
        )
        browser = json.loads((evidence / "browser.json").read_text())
        for exported in browser["exports"]:
            operation = fixture.access.call(
                "get_artifact_operation", {"request_id": exported["request_id"]}
            )
            assert operation["status"] == "completed"
            download = fixture.root / "downloads" / operation["file_name"]
            content = download.read_bytes()
            assert len(content) == operation["byte_size"]
            assert hashlib.sha256(content).hexdigest() == operation["content_sha256"]
            if exported["format"] == "pdf":
                assert content.startswith(b"%PDF-")
            else:
                with zipfile.ZipFile(download) as archive:
                    assert any(name.endswith(".md") for name in archive.namelist())
        selection_id = browser["selection"]["selection_id"]
        denied = fixture.access.call(
            "get_selection", {"selection_id": selection_id}, user="bob", status=404
        )
        assert denied["error"]["code"] == "NOT_FOUND"
        continued, follow_calls = invoke(
            fixture,
            "使用 $flowsql-dns-diagnosis。"
            + browser["prompt"]
            + "本次只调查所选原始事务，必须重新 describe_source 并通过 query 用实体身份和运行身份筛选。"
            "请勿重新调查全表。复用原报告的证据/表图，保存一个简短更新报告或新修订，文字数值引用真实证据。"
            "已授权相同来源与产物保存，不需确认。最终只返回 report_id。单次180秒、80调用。",
            "continuation",
        )
        assert any(
            call["tool"] == "get_selection"
            and call["arguments"]["selection_id"] == selection_id
            for call in follow_calls
        )
        queries = [call for call in follow_calls if call["tool"] == "query"]
        assert queries, "continuation must execute a new controlled query"
        assert all(
            call["arguments"]["source_ref"] == relation["source_ref"]
            for call in queries
        )
        assert any(
            str(entity["value"]) in json.dumps(call["arguments"]["workflow"])
            for call in queries
        ), "continuation must retain exact selected entity"
        follow_report = fixture.access.call(
            "get_report", {"report_id": continued["report_id"]}
        )
        assert (
            follow_report["report_id"] != report["report_id"]
            or follow_report["revision"] > report["revision"]
        )
        (evidence / "continued-report.json").write_text(
            json.dumps(follow_report, ensure_ascii=False, indent=2)
        )
        print(
            "Actual host: DNS table/chart/report, page selection and clipboard, tool continuation, MD/PDF and ownership passed"
        )


if __name__ == "__main__":
    main()
