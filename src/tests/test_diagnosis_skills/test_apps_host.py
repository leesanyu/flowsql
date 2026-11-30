"""Actual MCPJam Inspector, installed MCP, DNS source and F2 report selection."""

import json
import os
import secrets
import subprocess
import sys
import time
import urllib.request
from pathlib import Path

from host_fixture import ROOT, InvestigationFixture, pipeline, private_json, stop
from test_dns_fixture import compare
from test_environment.models import apps_runtime


def verify_continuation(access, report, selection, context, calls):
    """Independent assertions on actual queries and persisted report/evidence."""
    assert context["selection"] == selection
    assert len(json.dumps(context, ensure_ascii=False).encode()) <= 16384
    source = context["source_context"]
    source_fields = {
        field["name"]: field["field_id"] for field in source["source_fields"]
    }
    saved_fields = {field["name"]: field["field_id"] for field in source["fields"]}
    chosen = dict(zip(selection["fields"], selection["values"], strict=True))
    assert any(
        call["tool"].endswith("get_selection")
        and call["arguments"]["selection_id"] == selection["selection_id"]
        for call in calls
    )
    queries = [call for call in calls if call["tool"].endswith("query")]
    assert queries
    for query in queries:
        assert query["arguments"]["source_ref"] == source["source_ref"]
        filters = [
            item
            for node in query["arguments"]["workflow"]
            if node["type"] == "filter"
            for item in node["filters"]
        ]
        for name in ("entity_instance_id", "__npm_run_id"):
            assert any(
                item["fid"] == source_fields[name]
                and item["rule"]["op"] == "eq"
                and str(item["rule"]["value"]) == chosen[saved_fields[name]]["value"]
                for item in filters
            )
    updated = access.call("get_report", {"report_id": report["report_id"]})
    assert updated["revision"] > report["revision"]
    assert updated["context"] == report["context"]
    assert set(report["evidence_ids"]) < set(updated["evidence_ids"])
    assert all(block in updated["blocks"] for block in report["blocks"])
    for evidence_id in set(updated["evidence_ids"]) - set(report["evidence_ids"]):
        evidence = access.call("get_evidence", {"evidence_id": evidence_id})
        assert evidence["total_rows"] == 1
        fields = {
            field["name"]: index for index, field in enumerate(evidence["fields"])
        }
        for name in ("entity_instance_id", "__npm_run_id"):
            assert (
                evidence["rows"][0][fields[name]]["value"]
                == chosen[saved_fields[name]]["value"]
            )
        assert any(
            block.get("evidence_id") == evidence_id and block["kind"] == "table"
            for block in updated["blocks"]
        )
    assert (
        access.call(
            "get_report", {"report_id": report["report_id"]}, user="bob", status=404
        )["error"]["code"]
        == "NOT_FOUND"
    )
    return updated


def seed_report(fixture):
    basis = fixture.analyze()
    source = next(
        r
        for r in basis["derived_sources"]
        if r["locator"]["table"].endswith("dns_transaction_ipv4_final")
    )
    description = fixture.access.call(
        "describe_source", {"source_ref": source["source_ref"]}
    )
    fields = {f["name"]: f["field_id"] for f in description["description"]["fields"]}
    ids, data = [], []
    for name, shape in (
        (
            "raw",
            {
                "op": "raw",
                "fields": [
                    fields[f]
                    for f in (
                        "entity_instance_id",
                        "__npm_run_id",
                        "dns_id",
                        "outcome",
                        "latency_ns",
                    )
                ],
            },
        ),
        (
            "outcomes",
            {
                "op": "aggregate",
                "groupBy": [fields["outcome"]],
                "measures": [{"field": "*", "agg": "count", "asFieldKey": "n"}],
            },
        ),
    ):
        operation = fixture.access.call(
            "query",
            {
                "request_id": "apps-" + name,
                "source_ref": source["source_ref"],
                "workflow": [
                    {
                        "type": "filter",
                        "filters": [
                            compare(
                                fields,
                                "__npm_run_id",
                                "eq",
                                basis["managed_result"]["run_id"],
                            )
                        ],
                    },
                    pipeline.view(shape),
                ],
            },
        )
        state = fixture.access.wait(operation["operation_id"])
        saved = fixture.access.call(
            "save_evidence",
            {"request_id": "apps-save-" + name, "result_ref": state["result_ref"]},
        )
        ids.append(saved["evidence_id"])
        data.append(fixture.access.call("get_evidence", {"evidence_id": ids[-1]}))
    chart_fields = {f["name"]: f["field_id"] for f in data[1]["fields"]}
    receipt = fixture.access.call(
        "save_report",
        {
            "request_id": "apps-report",
            "expected_revision": 0,
            "report": {
                "title": "DNS 真实观测与选区调查",
                "context": {
                    "revision": "apps-context",
                    "purpose": "DNS 观测",
                    "observation": "historical",
                },
                "evidence_ids": ids,
                "blocks": [
                    {
                        "block_id": "raw",
                        "kind": "table",
                        "evidence_id": ids[0],
                        "mapping": {},
                    },
                    {
                        "block_id": "outcomes",
                        "kind": "bar",
                        "evidence_id": ids[1],
                        "mapping": {
                            "x": chart_fields["outcome"],
                            "y": chart_fields["n"],
                        },
                    },
                ],
                "findings": [
                    {
                        "finding_id": "scope",
                        "observation": "保存的原始事务和观测状态",
                        "evidence_ids": ids,
                        "claims": [],
                        "candidate_causes": ["采集范围可能影响观测"],
                        "counter_evidence": "已有匹配响应",
                        "gaps": "缺少服务端与路径证据",
                        "recommendation": "选择事务核验真实来源",
                    }
                ],
                "author": {"kind": "program"},
            },
        },
    )
    return fixture.access.call(
        "get_report", {"report_id": receipt["report_id"]}
    ), source


def main():
    selected_model, custom_provider = apps_runtime()
    evidence = (
        ROOT
        / "evidence/diagnosis-skills/t3"
        / os.environ.get("FLOWSQL_TEST_RUN_ID", "manual-apps")
    )
    prefix = Path(os.environ["FLOWSQL_TEST_MCPJAM_ROOT"]).resolve()
    launcher = prefix / "node_modules/@mcpjam/inspector/bin/start.js"
    version = json.loads((launcher.parent.parent / "package.json").read_text())[
        "version"
    ]
    assert version == "3.26.0", "actual frozen MCPJam version is required"
    with InvestigationFixture(Path(sys.argv[1]).resolve(), evidence) as fixture:
        report, source = seed_report(fixture)
        port, token = pipeline.port(), secrets.token_urlsafe(32)
        environment = dict(
            fixture.environment,
            NODE_ENV="production",
            ENVIRONMENT="production",
            MCPJAM_SESSION_TOKEN=token,
            MCPJAM_RUNTIME_ROOT=str(fixture.root / "jam-runtime"),
            MCPJAM_LOCAL_BROWSER_ENABLED="false",
            MCPJAM_LOCAL_COMPUTER_ENABLED="false",
            MCPJAM_LOCAL_HARNESS_ENABLED="false",
            MCPJAM_TELEMETRY_DISABLED="1",
            VITE_DISABLE_POSTHOG_LOCAL="true",
        )
        process = None
        with (fixture.root / "jam-private.log").open("w") as log:
            try:
                process = subprocess.Popen(
                    ["node", str(launcher), "--port", str(port), "--no-open"],
                    cwd=fixture.root,
                    env=environment,
                    stdout=log,
                    stderr=log,
                    start_new_session=True,
                )
                opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
                deadline = time.monotonic() + 20
                while time.monotonic() < deadline and process.poll() is None:
                    try:
                        with opener.open(
                            f"http://127.0.0.1:{port}/health", timeout=1
                        ) as response:
                            if response.status == 200:
                                break
                    except OSError:
                        time.sleep(0.1)
                else:
                    raise RuntimeError("actual MCPJam did not become ready")
                private_json(
                    fixture.root / "apps-browser.json",
                    {
                        "url": f"http://127.0.0.1:{port}/#token=" + token,
                        "mcp_url": fixture.mcp_url,
                        "mcp_token": fixture.mcp_tokens["alice"],
                        "report_id": report["report_id"],
                        "report": report,
                        "source": source,
                        "evidence": str(evidence),
                        "prefix": str(prefix),
                        "model": selected_model,
                        "custom_provider": custom_provider,
                    },
                )
                subprocess.run(
                    [
                        "node",
                        str(Path(__file__).with_name("apps_browser.mjs")),
                        str(fixture.root / "apps-browser.json"),
                    ],
                    cwd=fixture.root,
                    env=environment,
                    check=True,
                    timeout=300,
                )
                result = json.loads((evidence / "apps.json").read_text())
                selection = fixture.access.call(
                    "get_selection", {"selection_id": result["selection_id"]}
                )
                assert selection["report_id"] == report["report_id"]
                assert selection["report_revision"] == report["revision"]
                assert selection["context_revision"] == report["context"]["revision"]
                assert selection["rows"] == [0]
                context = json.loads(
                    result["context_messages"][-1]["params"]["content"][0]["text"]
                )
                updated = verify_continuation(
                    fixture.access, report, selection, context, result["calls"]
                )
                (evidence / "updated-report.json").write_text(
                    json.dumps(updated, ensure_ascii=False, indent=2)
                )
                assert (
                    fixture.access.call(
                        "get_selection",
                        {"selection_id": selection["selection_id"]},
                        user="bob",
                        status=404,
                    )["error"]["code"]
                    == "NOT_FOUND"
                )
                (evidence / "report.json").write_text(
                    json.dumps(report, ensure_ascii=False, indent=2)
                )
                print(
                    "Actual MCPJam resource, authenticated tools, saved selection and host continuation passed"
                )
            finally:
                stop(process)


if __name__ == "__main__":
    main()
