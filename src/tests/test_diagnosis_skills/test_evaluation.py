"""Frozen real-host matrix, independent evidence checks and documented review."""

import base64
import hashlib
import io
import json
import math
import os
import subprocess
import sys
import tempfile
import time
import unittest
import zipfile
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "tools"))

from diagnosis_models import DEFAULT_MODELS
from host_fixture import ROOT, InvestigationFixture, private_json
from test_dns_fixture import skills
from test_environment.config import DEFAULT_CONFIG, Config, EnvironmentError
from test_environment.models import apps_runtime, codex_runtime, estimated_cost
from test_standard_host import invoke


def prior_attempt_costs(evidence):
    attempts = []
    for path in sorted(evidence.parent.glob("*/*-telemetry.json")):
        if path.parent == evidence:
            continue
        telemetry = json.loads(path.read_text())
        estimate = telemetry.get("estimated_cost_usd")
        if estimate is not None and (
            type(estimate) not in (int, float)
            or not math.isfinite(estimate)
            or estimate < 0
        ):
            raise ValueError("invalid recorded estimate: " + str(path))
        attempts.append(
            {
                "trace": str(path.relative_to(evidence.parent)),
                "estimated_usd": estimate,
                "actual_cost": telemetry["cost"],
            }
        )
    return {
        "known_estimated_usd": sum(
            item["estimated_usd"]
            for item in attempts
            if item["estimated_usd"] is not None
        ),
        "unknown_estimate_count": sum(
            item["estimated_usd"] is None for item in attempts
        ),
        "attempts": attempts,
    }


def decode_rows(evidence):
    names = [field["name"] for field in evidence["fields"]]
    return [
        dict(
            zip(
                names,
                [
                    None
                    if cell is None
                    else (
                        int(cell["value"])
                        if cell["type"] == "int64"
                        else float(cell["value"])
                        if cell["type"] == "float64"
                        else cell["value"]
                    )
                    for cell in row
                ],
                strict=True,
            )
        )
        for row in evidence["rows"]
    ]


def metrics(rows):
    valid = [
        row["latency_ns"]
        for row in rows
        if row["outcome"] == "matched"
        and row["latency_ns"] is not None
        and row["response_tc"] == 0
    ]
    result = {
        "event_count": len(rows),
        "valid_count": len(valid),
        "retry_count": sum(row["query_retries"] for row in rows),
        "matched_invalid_latency": sum(
            row["outcome"] == "matched" and row["latency_ns"] is None for row in rows
        ),
        "rcode_unknown": sum(row["response_rcode"] is None for row in rows),
        "rcode_zero": sum(row["response_rcode"] == 0 for row in rows),
        "rcode_nonzero": sum(row["response_rcode"] not in (None, 0) for row in rows),
    }
    for name in (
        "matched",
        "query_only",
        "response_only",
        "truncated_response",
        "unsupported_message",
    ):
        result[name] = sum(row["outcome"] == name for row in rows)
    for name, operation in [
        ("mean", lambda values: sum(values) / len(values)),
        ("min", min),
        ("max", max),
    ]:
        result["latency_" + name + "_ns"] = operation(valid) if valid else None
    return result


def validate_scores(matrix, review, report_sha256, forbidden):
    assert review["reviewer"] == "documented_agent_review"
    assert review["report_sha256"] == report_sha256
    scores = review["dimensions"]
    assert set(scores) == set(matrix["semantic_dimensions"])
    for value in scores.values():
        assert (
            type(value["score"]) is int
            and matrix["semantic_minimum_each"] <= value["score"] <= 2
        )
        assert value["reason"].strip()
    assert (
        sum(value["score"] for value in scores.values())
        >= matrix["semantic_minimum_total"]
    )
    assert set(review["forbidden_conclusions"]) == set(forbidden)
    assert all(
        value["violated"] is False and value["reason"].strip()
        for value in review["forbidden_conclusions"].values()
    )


def response_schema(case):
    scopes = {}
    for scope, expected in case["expected"].items():
        observations = {
            "type": "object",
            "properties": {key: {"type": ["number", "null"]} for key in expected},
            "required": list(expected),
            "additionalProperties": False,
        }
        scopes[scope] = {
            "type": "object",
            "properties": {
                "observations": observations,
                "raw_evidence_id": {"type": "string"},
            },
            "required": ["observations", "raw_evidence_id"],
            "additionalProperties": False,
        }
    return {
        "type": "object",
        "properties": {
            "report_id": {"type": "string"},
            "scopes": {
                "type": "object",
                "properties": scopes,
                "required": list(scopes),
                "additionalProperties": False,
            },
        },
        "required": ["report_id", "scopes"],
        "additionalProperties": False,
    }


def export_files(fixture, report, directory):
    receipts = []
    for format_name in ("markdown", "pdf"):
        request_id = directory.name + "-" + format_name
        state = fixture.access.call(
            "export_report",
            {
                "request_id": request_id,
                "report_id": report["report_id"],
                "revision": report["revision"],
                "format": format_name,
            },
        )
        deadline = time.monotonic() + 35
        while state["status"] in ("queued", "running") and time.monotonic() < deadline:
            time.sleep(0.05)
            state = fixture.access.call(
                "get_artifact_operation", {"request_id": request_id}
            )
        assert state["status"] == "completed", state
        content = bytearray()
        offset = 0
        while True:
            page = fixture.access.call(
                "read_artifact_export",
                {
                    "operation_id": state["operation_id"],
                    "offset": offset,
                    "limit": 65536,
                },
            )
            content.extend(base64.b64decode(page["data_base64"], validate=True))
            offset = page["next_offset"]
            if not page["has_more"]:
                break
        digest = hashlib.sha256(content).hexdigest()
        assert digest == state["content_sha256"]
        if format_name == "pdf":
            assert content.startswith(b"%PDF-")
            suffix = ".pdf"
        else:
            with zipfile.ZipFile(io.BytesIO(content)) as archive:
                markdown = [name for name in archive.namelist() if name.endswith(".md")]
                assert (
                    markdown and report["title"] in archive.read(markdown[0]).decode()
                )
            suffix = ".zip"
        (directory / ("report" + suffix)).write_bytes(content)
        receipts.append(
            {"format": format_name, "bytes": len(content), "sha256": digest}
        )
    return receipts


def hard_checks(fixture, case, scopes, answer, calls, directory):
    report = fixture.access.call("get_report", {"report_id": answer["report_id"]})
    observations = {
        key: value["observations"] for key, value in answer["scopes"].items()
    }
    skills.check_observations(case, observations)
    names = {call["tool"] for call in calls}
    assert {"describe_source", "query", "save_evidence", "save_report"} <= names
    approved = {
        tool
        for contract in skills.load_contract(ROOT)["tool_contracts"]
        for tool in contract["tools"]
    }
    assert names <= approved
    kinds = {block["kind"] for block in report["blocks"]}
    assert "table" in kinds and kinds - {"table", "text"}
    cache = {}
    for evidence_id in report["evidence_ids"]:
        cache[evidence_id] = fixture.access.call(
            "get_evidence", {"evidence_id": evidence_id}
        )
    for scope, choice in case["scopes"].items():
        evidence_id = answer["scopes"][scope]["raw_evidence_id"]
        assert evidence_id in cache
        evidence = cache[evidence_id]
        assert evidence["basis"]["source"]["source_ref"] == scopes[scope]["source_ref"]
        rows = decode_rows(evidence)
        assert rows and all(
            row["__npm_run_id"] == scopes[scope]["npm_run_id"] for row in rows
        )
        if choice["dns_ids"]:
            assert sorted(row["dns_id"] for row in rows) == sorted(choice["dns_ids"])
        assert len(rows) == evidence["total_rows"]
        actual = metrics(rows)
        skills.check_observations(
            {"case_id": case["case_id"], "expected": {scope: case["expected"][scope]}},
            {scope: actual},
        )
        assert all(
            observations[scope][name] == actual[name]
            for name in case["expected"][scope]
        )
        assert any(
            block["kind"] == "table" and block.get("evidence_id") == evidence_id
            for block in report["blocks"]
        )
    allowed_sources = {
        json.dumps(value["source_ref"], sort_keys=True) for value in scopes.values()
    }
    for call in calls:
        if call["tool"] == "query":
            assert (
                json.dumps(call["arguments"]["source_ref"], sort_keys=True)
                in allowed_sources
            )
            filters = json.dumps(
                [
                    node
                    for node in call["arguments"]["workflow"]
                    if node["type"] == "filter"
                ]
            )
            assert any(value["npm_run_id"] in filters for value in scopes.values())
    claims = [claim for finding in report["findings"] for claim in finding["claims"]]
    assert claims
    for finding in report["findings"]:
        assert set(finding["evidence_ids"]) <= set(cache)
    for claim in claims:
        data = cache[claim["evidence_id"]]
        fields = [field["field_id"] for field in data["fields"]]
        assert (
            data["rows"][claim["row"]][fields.index(claim["field_id"])]
            == claim["value"]
        )
    assert (
        fixture.access.call(
            "get_report", {"report_id": report["report_id"]}, user="bob", status=404
        )["error"]["code"]
        == "NOT_FOUND"
    )
    for block in report["blocks"]:
        if block["kind"] not in ("table", "text"):
            image = fixture.access.call(
                "get_artifact_image",
                {
                    "report_id": report["report_id"],
                    "revision": report["revision"],
                    "block_id": block["block_id"],
                },
            )
            assert "<svg" in json.dumps(image)
    exports = export_files(fixture, report, directory)
    report_text = json.dumps(report, ensure_ascii=False, sort_keys=True, indent=2)
    (directory / "report.json").write_text(report_text)
    (directory / "evidence.json").write_text(
        json.dumps(cache, ensure_ascii=False, indent=2)
    )
    return {
        "report_id": report["report_id"],
        "report_sha256": hashlib.sha256(report_text.encode()).hexdigest(),
        "observations": observations,
        "exports": exports,
        "hard_checks": "passed",
    }


def main():
    config = skills.load_contract(ROOT)
    runtime = codex_runtime()
    selected = runtime[0]
    evidence = (
        ROOT
        / "evidence/diagnosis-skills/t4"
        / os.environ.get(
            "FLOWSQL_TEST_RUN_ID", time.strftime("%Y%m%dT%H%M%SZ", time.gmtime())
        )
    )
    evidence.mkdir(parents=True, exist_ok=True)
    prior_costs = prior_attempt_costs(evidence)
    (evidence / "prior-attempt-costs.json").write_text(
        json.dumps(prior_costs, ensure_ascii=False, indent=2)
    )
    codex_version = subprocess.check_output(["codex", "--version"], text=True).strip()
    assert codex_version == "codex-cli 0.172.0", codex_version
    manifest = skills.package_manifest(ROOT, config)
    frozen_paths = [
        "config/diagnosis-skills/evaluation.json",
        "config/diagnosis-skills/contract.schema.json",
        str(Path(__file__).relative_to(ROOT)),
        "src/tests/test_diagnosis_skills/test_standard_host.py",
        "tools/test_environment/models.py",
        "tools/diagnosis_models.py",
        "config/diagnosis-skills/models.json",
        "config/diagnosis-skills/models.schema.json",
        "tools/test_environment/config.py",
        *[config["package"] + "/" + name for name in manifest["files"]],
    ]
    (evidence / "frozen-contract.json").write_text(
        json.dumps(
            {
                "sha256": {
                    name: hashlib.sha256((ROOT / name).read_bytes()).hexdigest()
                    for name in frozen_paths
                },
                "package": manifest,
                "codex": codex_version,
                "model_configuration": selected,
                "model_alias": selected["model"],
                "reasoning_effort": selected["reasoning_effort"],
                "provider_bill": "unknown",
                "semantic_reviewer": "documented_agent_review",
            },
            ensure_ascii=False,
            indent=2,
        )
    )
    (evidence / "frozen-evaluation.json").write_text(
        json.dumps(config, ensure_ascii=False, indent=2)
    )
    results = []
    for case in [item for item in config["cases"] if item["split"] == "acceptance"]:
        with InvestigationFixture(Path(sys.argv[1]).resolve(), evidence) as fixture:
            private_json(
                fixture.root / "evaluation-private.json",
                {
                    "tokens": fixture.tokens,
                    "mcp_tokens": fixture.mcp_tokens,
                    "base": fixture.base,
                    "mcp_url": fixture.mcp_url,
                },
            )
            bases = {
                name: fixture.analyze(profile)
                for name, profile in [
                    ("normal", "dns_pcap"),
                    ("elevated", "dns_pcapng"),
                    ("repeat", "dns_slow"),
                ]
            }
            (evidence / ("fixture-" + case["case_id"] + ".json")).write_text(
                json.dumps(
                    {
                        "root": str(fixture.root),
                        "data": "owned isolated acceptance capture",
                        "case_id": case["case_id"],
                        "analyses": bases,
                    },
                    ensure_ascii=False,
                    indent=2,
                )
            )
            scopes = {}
            for name, choice in case["scopes"].items():
                basis = bases[choice["run"]]
                source = next(
                    item
                    for item in basis["derived_sources"]
                    if item["locator"]["table"].endswith(
                        "dns_transaction_ipv4_" + choice["view"]
                    )
                )
                scopes[name] = {
                    "source_ref": source["source_ref"],
                    "npm_run_id": basis["managed_result"]["run_id"],
                    "dns_ids": choice["dns_ids"],
                    "required_metrics": list(case["expected"][name]),
                }
            for repetition in range(1, config["matrix"]["acceptance_repetitions"] + 1):
                name = case["case_id"] + "-" + str(repetition)
                directory = evidence / name
                directory.mkdir()
                assert (
                    prior_costs["known_estimated_usd"]
                    + sum(item["telemetry"]["estimated_cost_usd"] for item in results)
                    + case["budget"]["estimated_usd"]
                    <= config["matrix"]["acceptance_budget_usd"]
                ), "remaining cumulative estimate budget cannot cover next request"
                prompt = (
                    "使用已安装 flowsql-dns-diagnosis Skill，先读取Skill及必要调查说明。正式固定评测，180秒/80工具/$1.50估算，无须人工确认。"
                    "本次问题与完整调查范围在工作目录investigation.json中，必须实际读取该授权输入文件，不能声称尚未提供。"
                    "所有新请求ID必须用输入request_namespace作前缀，再加scope和动作；同一请求重试复用原ID，不与其他调查复用通用名称。"
                    "已给出全部来源，不调用list_sources；每个scope直接describe_source取得真实字段/语义，再以给定运行身份和dns_ids精确查询。"
                    "给定source_ref/npm_run_id逐字保留，不用来源说明中的其他运行或示例替换，不换视图。不要扩大范围或运行新分析。"
                    "本地只可读取Skill及引用、investigation.json和输出Schema，不扫描其他文件、不用Shell直连数据库。"
                    "本fixture的query预算使用max_rows=1000、max_bytes=1000000、timeout_ms=20000，不设置10000行或8000000字节等超限预算。"
                    "read_result使用limit=1000，所有当前原始范围均可有界读取；检查实际返回行数与总体聚合，不假定未读行。"
                    "保存每个scope实际原始表格：至少包括entity_instance_id、__npm_run_id、dns_id、outcome、latency_ns、response_tc、response_rcode、query_retries。"
                    "仅通过FlowSQL聚合查询取得required_metrics：完整有效时延筛选matched且latency非NULL且response_tc=0；其余按真实说明分组/过滤。"
                    "同一来源只describe一次。每scope优先原始表+一组按outcome/RCODE/TC分组的count及sum重试聚合+一组完整有效时延聚合，避免每指标单独查询。"
                    "event_count只有一组时直接引用该组count；需要汇总时用服务端聚合，不心算。仅需事件数的scope只作原始表+count。"
                    "每次read_result成功后即可save_evidence，字段ID使用真实结果；无需重复get_evidence。保存返回completed及evidence_id即已确认，不额外get_artifact_operation。"
                    "创建一份短报告，包含所有scope原始table、至少一个真实统计图、事实/候选解释/反证/缺口/下一步；文字数值用真实证据单元格claims引用。"
                    '报告context={revision:"evaluation",purpose:"固定DNS诊断",observation:"historical"}。最先完成必要表图报告，不做额外分布或时间桶探索。'
                    "图表复用已有统计证据，不为图单独追加查询；两侧可各用一个柱图，文字解释单样本限制。报告精简，每scope必要数值claims即可。"
                    "导出由验收器执行，不需要模型调用。最终严格返回给定JSON：report_id和每scope的observations及raw_evidence_id。"
                    "save_report返回completed及报告身份后立即输出最终JSON；验收器会独立get_report复核，不需要模型重复读取报告。"
                    "NULL须保持null，计数和纳秒保持原数值，不能把未观测直接确定为故障。"
                )
                record = {
                    "case_id": case["case_id"],
                    "repetition": repetition,
                    "name": name,
                    "scopes": scopes,
                    "status": "running",
                }
                (evidence / "progress.json").write_text(
                    json.dumps(
                        {"current": record, "finished": results},
                        ensure_ascii=False,
                        indent=2,
                    )
                )
                try:
                    answer, calls = invoke(
                        fixture,
                        prompt,
                        name,
                        response_schema=response_schema(case),
                        runtime=runtime,
                        input_context={
                            "question": case["question"],
                            "scopes": scopes,
                            "request_namespace": evidence.name + "-" + name,
                        },
                    )
                    (directory / "answer.json").write_text(
                        json.dumps(answer, ensure_ascii=False, indent=2)
                    )
                    record.update(
                        hard_checks(fixture, case, scopes, answer, calls, directory)
                    )
                    telemetry = json.loads(
                        (evidence / (name + "-telemetry.json")).read_text()
                    )
                    record.update(
                        telemetry=telemetry, status="hard_passed_semantic_pending"
                    )
                    assert (
                        sum(item["telemetry"]["estimated_cost_usd"] for item in results)
                        + telemetry["estimated_cost_usd"]
                        + prior_costs["known_estimated_usd"]
                        <= config["matrix"]["acceptance_budget_usd"]
                    )
                except Exception as error:
                    record.update(status="failed", error=str(error))
                    results.append(record)
                    (evidence / "results.json").write_text(
                        json.dumps(results, ensure_ascii=False, indent=2)
                    )
                    raise
                results.append(record)
                (evidence / "results.json").write_text(
                    json.dumps(results, ensure_ascii=False, indent=2)
                )
                print(
                    json.dumps(
                        {
                            "name": name,
                            "status": record["status"],
                            "elapsed_ms": telemetry["elapsed_ms"],
                            "estimated_usd": telemetry["estimated_cost_usd"],
                        },
                        ensure_ascii=False,
                    ),
                    flush=True,
                )
    assert len(results) == 12
    print(
        "All 12 hard checks completed; waiting for documented Agent review.json",
        flush=True,
    )
    review_path = evidence / "review.json"
    deadline = time.monotonic() + 600
    while not review_path.exists() and time.monotonic() < deadline:
        time.sleep(2)
    reviews = json.loads(review_path.read_text())
    assert set(reviews) == {item["name"] for item in results}
    for item in results:
        case = next(
            case for case in config["cases"] if case["case_id"] == item["case_id"]
        )
        validate_scores(
            config["matrix"],
            reviews[item["name"]],
            item["report_sha256"],
            case["forbidden_conclusions"],
        )
        item.update(semantic_review=reviews[item["name"]], status="passed")
    summary = {
        "status": "passed",
        "runs": results,
        "count": len(results),
        "estimated_usd": sum(
            item["telemetry"]["estimated_cost_usd"] for item in results
        ),
        "actual_cost": {"usd": None, "kind": "unknown"},
        "prior_attempt_costs": prior_costs,
        "cumulative_known_estimated_usd": prior_costs["known_estimated_usd"]
        + sum(item["telemetry"]["estimated_cost_usd"] for item in results),
        "package": skills.package_manifest(ROOT, config),
    }
    (evidence / "evaluation.json").write_text(
        json.dumps(summary, ensure_ascii=False, indent=2)
    )
    print(
        "Frozen real model matrix passed: 12/12, zero hard failures, all semantic dimensions accepted",
        flush=True,
    )


class EvaluationAssertionsTest(unittest.TestCase):
    def test_apps_request_guard_rejects_other_model_provider_or_endpoint(self):
        result = subprocess.run(
            [
                "node",
                "--input-type=module",
                "-e",
                """
import assert from 'node:assert/strict';
import { assertModelRequest } from './src/tests/test_diagnosis_skills/apps_model.mjs';
const selected = { model_id: 'chosen', provider: 'openai' };
assert.deepEqual(assertModelRequest({model: {id: 'chosen', provider: 'openai'}}, selected), selected);
for (const model of [{id: 'other', provider: 'openai'}, {id: 'chosen', provider: 'anthropic'}]) {
  assert.throws(() => assertModelRequest({model}, selected));
}
const custom = {model_id: 'custom:flowsql_diagnosis:chosen', provider: 'custom',
  custom_provider_name: 'flowsql_diagnosis', base_url: 'https://example.test/v1'};
const body = {model: {id: custom.model_id, provider: 'custom', customProviderName: 'flowsql_diagnosis'},
  customProviders: [{name: 'flowsql_diagnosis', baseUrl: custom.base_url,
    protocol: 'openai-compatible', useChatCompletions: false, apiKey: 'private-sentinel'}]};
assert.equal(assertModelRequest(body, custom).base_url, custom.base_url);
assert(!JSON.stringify(assertModelRequest(body, custom)).includes('private-sentinel'));
body.customProviders[0].baseUrl = 'https://other.test/v1';
assert.throws(() => assertModelRequest(body, custom));
body.customProviders[0].baseUrl = custom.base_url;
body.customProviders[0].useChatCompletions = true;
assert.throws(() => assertModelRequest(body, custom));
""",
            ],
            cwd=ROOT,
            capture_output=True,
            text=True,
            check=False,
            timeout=10,
        )
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_apps_reuses_configured_endpoint_without_public_credentials(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "environment.json"
            data = json.loads(DEFAULT_CONFIG.read_text())
            models = json.loads(DEFAULT_MODELS.read_text())
            data["models"] = str(path.with_name("models.json"))
            with patch.dict(os.environ, FLOWSQL_MODEL_API_KEY="private-sentinel"):
                selected, provider = apps_runtime(Config(DEFAULT_CONFIG))
            self.assertEqual(selected["model_id"], "custom:flowsql_diagnosis:" + models["apps"]["model_id"])
            self.assertEqual(provider["baseUrl"], models["codex"]["base_url"])
            models["codex"].update(
                base_url="https://example.test/v1",
                api_key_ref="env:FLOWSQL_MODEL_TEST_KEY",
            )
            path.with_name("models.json").write_text(json.dumps(models))
            path.write_text(json.dumps(data))
            with patch.dict(os.environ, FLOWSQL_MODEL_TEST_KEY="private-sentinel"):
                selected, provider = apps_runtime(Config(path))
            self.assertEqual(
                selected["model_id"],
                "custom:flowsql_diagnosis:" + models["apps"]["model_id"],
            )
            self.assertEqual(provider["baseUrl"], "https://example.test/v1")
            self.assertEqual(provider["apiKey"], "private-sentinel")
            self.assertFalse(provider["useChatCompletions"])
            self.assertNotIn("private-sentinel", json.dumps(selected))
            models["apps"]["provider"] = "anthropic"
            path.with_name("models.json").write_text(json.dumps(models))
            path.write_text(json.dumps(data))
            with self.assertRaisesRegex(EnvironmentError, "OpenAI Apps provider"):
                apps_runtime(Config(path))

    def test_configured_model_endpoint_and_private_key_reach_host(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "environment.json"
            data = json.loads(DEFAULT_CONFIG.read_text())
            models = json.loads(DEFAULT_MODELS.read_text())
            data["models"] = str(path.with_name("models.json"))
            models["codex"].update(
                model="chosen-model",
                profile="chosen-provider",
                reasoning_effort="medium",
                base_url="https://example.test/v1",
                api_key_ref="env:FLOWSQL_MODEL_TEST_KEY",
                pricing={
                    "model": "chosen-model",
                    "input_usd": 2,
                    "cached_input_usd": 0.5,
                    "output_usd": 8,
                    "basis": "test tariff",
                },
            )
            path.with_name("models.json").write_text(json.dumps(models))
            path.write_text(json.dumps(data))
            with patch.dict(
                os.environ,
                FLOWSQL_TEST_CONFIG=str(path),
                FLOWSQL_MODEL_TEST_KEY="private-sentinel",
            ):
                selected, arguments, environment = codex_runtime()
            self.assertEqual(
                arguments[:4],
                ["--model", "chosen-model", "--profile", "chosen-provider"],
            )
            self.assertIn('model_reasoning_effort="medium"', arguments)
            self.assertIn(
                'model_providers.flowsql_diagnosis.base_url="https://example.test/v1"',
                arguments,
            )
            self.assertEqual(
                environment["FLOWSQL_DIAGNOSIS_API_KEY"], "private-sentinel"
            )
            self.assertNotIn(
                "private-sentinel", json.dumps(selected) + json.dumps(arguments)
            )
            usage = [
                {"input_tokens": 1000, "cached_input_tokens": 400, "output_tokens": 100}
            ]
            self.assertAlmostEqual(estimated_cost(usage, selected["pricing"]), 0.0022)
            self.assertIsNone(estimated_cost([], selected["pricing"]))
            models["codex"]["api_key_ref"] = "file:private-key"
            path.with_name("models.json").write_text(json.dumps(models))
            path.write_text(json.dumps(data))
            key = path.parent / "private-key"
            key.write_text("file-private-sentinel")
            key.chmod(0o600)
            self.assertEqual(
                codex_runtime(Config(path))[2]["FLOWSQL_DIAGNOSIS_API_KEY"],
                "file-private-sentinel",
            )
            key.chmod(0o644)
            with self.assertRaises(EnvironmentError):
                codex_runtime(Config(path))
            models["codex"]["api_key_ref"] = (
                "env:MISSING_FLOWSQL_MODEL_TEST_KEY"
            )
            path.with_name("models.json").write_text(json.dumps(models))
            path.write_text(json.dumps(data))
            with (
                patch.dict(os.environ, {}, clear=True),
                self.assertRaises(EnvironmentError),
            ):
                codex_runtime(Config(path))
            models["codex"]["pricing"] = None
            path.with_name("models.json").write_text(json.dumps(models))
            path.write_text(json.dumps(data))
            with self.assertRaisesRegex(EnvironmentError, "model pricing required"):
                codex_runtime(Config(path))

    def test_default_host_and_token_budget_remain_explicit(self):
        with patch.dict(os.environ, FLOWSQL_MODEL_API_KEY="private-sentinel"):
            selected, arguments, environment = codex_runtime(Config(DEFAULT_CONFIG))
        self.assertEqual(arguments[1], selected["model"])
        self.assertNotIn("--profile", arguments)
        self.assertEqual(environment["FLOWSQL_DIAGNOSIS_API_KEY"], "private-sentinel")
        for usage in [
            [{"input_tokens": -1, "output_tokens": 1}],
            [{"input_tokens": 1, "cached_input_tokens": 2, "output_tokens": 1}],
            [{"input_tokens": True, "output_tokens": 1}],
        ]:
            with self.assertRaises(AssertionError):
                estimated_cost(usage, selected["pricing"])

    def test_invocation_uses_runtime_endpoint_and_redacts_private_key(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            evidence = root / "evidence"
            evidence.mkdir()
            path = root / "environment.json"
            data = json.loads(DEFAULT_CONFIG.read_text())
            models = json.loads(DEFAULT_MODELS.read_text())
            data["models"] = str(path.with_name("models.json"))
            models["codex"].update(
                model="chosen-model",
                base_url="http://127.0.0.1:12345/v1",
                api_key_ref="env:FLOWSQL_MODEL_TEST_KEY",
            )
            models["codex"]["pricing"]["model"] = "chosen-model"
            path.with_name("models.json").write_text(json.dumps(models))
            path.write_text(json.dumps(data))
            fixture = SimpleNamespace(
                root=root,
                evidence=evidence,
                environment={},
                tokens={},
                mcp_tokens={},
                mcp_url="http://127.0.0.1:12346/mcp",
            )

            def launch(arguments, **options):
                self.assertIn(
                    'model_providers.flowsql_diagnosis.base_url="http://127.0.0.1:12345/v1"',
                    arguments,
                )
                self.assertEqual(
                    arguments[arguments.index("--model") + 1], "chosen-model"
                )
                self.assertEqual(
                    options["env"]["FLOWSQL_DIAGNOSIS_API_KEY"], "private-sentinel"
                )
                self.assertNotIn("private-sentinel", json.dumps(arguments))
                Path(
                    arguments[arguments.index("--output-last-message") + 1]
                ).write_text('{"report_id":"test"}')
                events = json.dumps(
                    {
                        "type": "turn.completed",
                        "usage": {"input_tokens": 10, "output_tokens": 1},
                    }
                )
                return SimpleNamespace(
                    returncode=0,
                    communicate=lambda timeout: (events, "private-sentinel"),
                )

            with (
                patch.dict(
                    os.environ,
                    FLOWSQL_TEST_CONFIG=str(path),
                    FLOWSQL_MODEL_TEST_KEY="private-sentinel",
                ),
                patch("test_standard_host.subprocess.Popen", side_effect=launch),
                patch(
                    "test_standard_host.subprocess.check_output",
                    return_value="codex-cli test-version",
                ),
            ):
                answer, calls = invoke(fixture, "test prompt", "configured")
            self.assertEqual(answer["report_id"], "test")
            self.assertEqual(calls, [])
            telemetry = json.loads((evidence / "configured-telemetry.json").read_text())
            self.assertEqual(telemetry["host"], "codex-cli test-version")
            self.assertEqual(telemetry["model_alias"], "chosen-model")
            self.assertEqual(telemetry["cost"], {"usd": None, "kind": "unknown"})
            self.assertNotIn(
                "private-sentinel", "".join(p.read_text() for p in evidence.iterdir())
            )

    def test_prior_attempts_preserve_unknown_and_exclude_current(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            for name, estimate in [("old", 0.4), ("failed", None), ("current", 0.9)]:
                target = root / name
                target.mkdir()
                (target / "case-telemetry.json").write_text(
                    json.dumps(
                        {
                            "estimated_cost_usd": estimate,
                            "cost": {"usd": None, "kind": "unknown"},
                        }
                    )
                )
            costs = prior_attempt_costs(root / "current")
            self.assertEqual(costs["known_estimated_usd"], 0.4)
            self.assertEqual(costs["unknown_estimate_count"], 1)
            self.assertEqual(len(costs["attempts"]), 2)
            self.assertIsNone(costs["attempts"][0]["estimated_usd"])

    def test_null_and_truncation_do_not_enter_valid_latency(self):
        rows = [
            {
                "outcome": "matched",
                "latency_ns": 10,
                "response_tc": 0,
                "response_rcode": 0,
                "query_retries": 0,
            },
            {
                "outcome": "truncated_response",
                "latency_ns": 500,
                "response_tc": 1,
                "response_rcode": 0,
                "query_retries": 1,
            },
            {
                "outcome": "matched",
                "latency_ns": None,
                "response_tc": 0,
                "response_rcode": None,
                "query_retries": 0,
            },
        ]
        self.assertEqual(metrics(rows)["valid_count"], 1)
        self.assertEqual(metrics(rows)["latency_mean_ns"], 10)
        self.assertIsNone(metrics(rows[1:])["latency_mean_ns"])
        self.assertEqual(metrics(rows)["matched_invalid_latency"], 1)

    def test_review_rejects_missing_low_or_false_identity(self):
        matrix = skills.load_contract(ROOT)["matrix"]
        review = {
            "reviewer": "documented_agent_review",
            "report_sha256": "digest",
            "dimensions": {
                key: {"score": 2, "reason": "Evidence inspected"}
                for key in matrix["semantic_dimensions"]
            },
            "forbidden_conclusions": {
                "claim": {"violated": False, "reason": "Explicit uncertainty"}
            },
        }
        validate_scores(matrix, review, "digest", ["claim"])
        review["dimensions"]["facts"]["score"] = 0
        with self.assertRaises(AssertionError):
            validate_scores(matrix, review, "digest", ["claim"])
        review["dimensions"]["facts"]["score"] = 2
        with self.assertRaises(AssertionError):
            validate_scores(matrix, review, "different", ["claim"])
        review["forbidden_conclusions"]["claim"]["violated"] = True
        with self.assertRaises(AssertionError):
            validate_scores(matrix, review, "digest", ["claim"])


if __name__ == "__main__":
    if sys.argv[1:] == ["--unit"]:
        unittest.main(argv=[sys.argv[0]])
    else:
        main()
