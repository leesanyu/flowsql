"""Actual standalone installed Agent, original model, F1/F2, frozen F3 cases."""

import hashlib
import json
import math
import os
import secrets
import shutil
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools"))
sys.path.insert(0, str(ROOT / "src/tests/test_diagnosis_skills"))
import test_evaluation as evaluation
from host_fixture import InvestigationFixture, pipeline, private_json, stop
from test_environment.config import Config


def invoke(fixture, case, scopes, directory, model_path):
    import httpx

    state_directory = fixture.root / (directory.name + "-state")
    state_directory.mkdir(mode=0o700)
    state_path = state_directory / "agent.sqlite"
    (directory / "state-location.json").write_text(
        json.dumps({"state_path": str(state_path)})
    )
    token = secrets.token_urlsafe(32)
    config = json.loads(
        (ROOT / "config/diagnosis-agent/service.example.json").read_text()
    )
    config.update(
        port=pipeline.port(),
        upstream_url=fixture.base,
        models=str(model_path),
        state_path=str(state_path),
        bindings=[
            {
                "principal": "alice",
                "token_env": "DIAGNOSIS_AGENT_TEST_TOKEN",
                "upstream_token_env": "ACCESS_ALICE_TOKEN",
            }
        ],
    )
    path = fixture.root / (directory.name + "-agent.json")
    private_json(path, config)
    environment = dict(fixture.environment, DIAGNOSIS_AGENT_TEST_TOKEN=token)
    environment.pop("PYTHONPATH", None)
    log = (directory / "agent.log").open("w")
    process = subprocess.Popen(
        [
            os.environ.get("FLOWSQL_TEST_AGENT_PYTHON", sys.executable),
            "-m",
            "flowsql_diagnosis_agent",
            "--config",
            str(path),
        ],
        cwd=fixture.root,
        env=environment,
        stdout=log,
        stderr=log,
        start_new_session=True,
    )
    base = "http://127.0.0.1:" + str(config["port"])
    headers = {"Authorization": "Bearer " + token}
    started = time.monotonic()
    try:
        deadline = started + 15
        while time.monotonic() < deadline:
            if process.poll() is not None:
                raise AssertionError(
                    "installed Agent failed to start; inspect agent.log"
                )
            try:
                if httpx.get(base + "/health", timeout=0.3).status_code == 200:
                    break
            except httpx.HTTPError:
                time.sleep(0.05)
        prompt = (
            case["question"]
            + "\n使用全部给定角色范围（context.source_bindings 的 role），分别直接describe_source，严格保留绑定筛选，不重新枚举或分析。"
            "每个角色保存原始表（entity_instance_id、__npm_run_id、dns_id、outcome、latency_ns、response_tc、response_rcode、query_retries）；"
            "只通过F1聚合计算各角色要求的指标；仅要求event_count时每个角色只需原始表和总计数，不查时延或其他指标。"
            "需要完整有效时延时取matched且latency非NULL且response_tc=0；NULL不能变零。"
            "至少一张真实统计图，文字数值有claims，报告包含事实、候选、反证、缺口、下一步；只保存必要表图，不额外导出，验收器独立下载。"
            "计数用服务端聚合，不心算。字段身份从description绑定。需要状态/RCODE时一组分组计数与sum重试，需要时延才另查统计。"
            "使用query_evidence的source_ref及对应角色的binding_id查询，不填workflow；raw是字段ID列表，aggregates是[字段ID,聚合名,输出名]三元组列表，group_by是字段ID列表，conditions是[字段ID,比较符,值]列表。"
            "描述完成后先规划全部required_metrics，与raw同轮批量提交，避免逐指标补查。需要哪些才查哪些："
            "总体count及sum重试、单独按outcome分组count、单独按response_rcode分组count、完整有效时延count/mean/min/max、matched空时延过滤count。"
            "不要把outcome和RCODE混在同组，或加入incomplete_reason/opcode等额外分组维度；多组需要总计时用服务端聚合。"
            "统计图复用已有分组证据，不为图追加query。原始表有完整性依据；不为非必需解释追加查询。"
            "同一来源只describe一次；批量描述不同来源，再同轮批量提交各角色必要query，不能逐角色逐动作单独调用模型。"
            "query_evidence自动绑定该binding_id的来源与固定筛选，并按原请求核对、读取并保存证据，返回真实fields/rows及evidence_id；不要重复get_operation/read_result/save_evidence。"
            "取得query返回证据后直接save_report；保存报告成功后立即输出最终JSON，不调用无关工具。"
            "最终仅输出符合此JSON Schema的JSON，不加Markdown或解释："
            + json.dumps(evaluation.response_schema(case), ensure_ascii=False)
            + "\n各角色必要指标="
            + json.dumps(
                {role: scope["required_metrics"] for role, scope in scopes.items()},
                ensure_ascii=False,
            )
        )
        context = {"handoffs": []}
        for role, scope in scopes.items():
            described = fixture.access.call(
                "describe_source", {"source_ref": scope["source_ref"]}
            )
            fields = {
                field["name"]: field["field_id"]
                for field in described["description"]["fields"]
            }
            filters = [
                {
                    "fid": fields["__npm_run_id"],
                    "rule": {
                        "type": "comparison",
                        "op": "eq",
                        "value": scope["npm_run_id"],
                    },
                }
            ]
            if scope["dns_ids"]:
                filters.append(
                    {
                        "fid": fields["dns_id"],
                        "rule": {"type": "one of", "value": scope["dns_ids"]},
                    }
                )
            context["handoffs"].append(
                {"source_ref": scope["source_ref"], "role": role, "filters": filters}
            )
        response = httpx.post(
            base + "/sessions",
            headers=headers,
            json={"request_id": directory.name, "text": prompt, "context": context},
            timeout=5,
        )
        assert response.status_code == 200, response.text
        sid = response.json()["session"]["session_id"]
        while time.monotonic() - started < 210:
            session = httpx.get(
                base + "/sessions/" + sid, headers=headers, timeout=5
            ).json()
            if session["state"] not in ("queued", "running", "cancelling"):
                break
            time.sleep(0.15)
        (directory / "session.json").write_text(
            json.dumps(session, ensure_ascii=False, indent=2)
        )
        events = httpx.get(
            base + "/sessions/" + sid + "/events", headers=headers, timeout=5
        )
        if events.status_code == 200:
            (directory / "events.json").write_text(
                json.dumps(events.json(), ensure_ascii=False, indent=2)
            )
        import sqlite3

        with sqlite3.connect(state_path) as db:
            db.row_factory = sqlite3.Row
            trace = [
                {
                    "tool": r["tool"],
                    "arguments": json.loads(r["arguments"]),
                    "state": r["state"],
                }
                for r in db.execute("SELECT * FROM operations ORDER BY rowid")
            ]
        (directory / "tools.json").write_text(
            json.dumps(trace, ensure_ascii=False, indent=2)
        )
        assert session["state"] == "completed", (
            session.get("error") or session.get("pending_input") or session["state"]
        )
        answer = json.loads(session["messages"][-1]["answer"])
        telemetry = dict(
            session["usage"],
            elapsed_ms=round((time.monotonic() - started) * 1000),
            model=Config().models.data["codex"]["model"],
            cost={"usd": None, "kind": "unknown"},
        )
        (directory / "telemetry.json").write_text(json.dumps(telemetry, indent=2))
        assert telemetry["estimated_usd"] is not None
        assert telemetry["estimated_usd"] <= case["budget"]["estimated_usd"]
        assert telemetry["tool_calls"] <= case["budget"]["tool_calls"]
        assert telemetry["elapsed_ms"] <= case["budget"]["seconds"] * 1000
        (directory / "answer.json").write_text(
            json.dumps(answer, ensure_ascii=False, indent=2)
        )
        # Stop the Agent before re-reading reports: F2 owns all durable evidence.
        stop(process)
        assert (
            fixture.access.call("get_report", {"report_id": answer["report_id"]})[
                "report_id"
            ]
            == answer["report_id"]
        )
        return answer, trace, telemetry
    finally:
        stop(process)
        log.close()
        # Native fixture state lives on Linux storage; archive only after all writers stop.
        for path in state_directory.iterdir():
            if path.is_file():
                shutil.copy2(path, directory / path.name)
        # Preserve usage even when an HTTP assertion fails before the normal snapshot.
        import sqlite3

        if (directory / "agent.sqlite").exists():
            with sqlite3.connect(directory / "agent.sqlite") as db:
                row = db.execute("SELECT document FROM sessions").fetchone()
                if row is not None:
                    (directory / "session.json").write_text(row[0])


def main():
    config = Config()
    matrix = evaluation.skills.load_contract(ROOT)
    acceptance_budget = float(
        os.environ.get(
            "FLOWSQL_TEST_AGENT_ACCEPTANCE_BUDGET_USD",
            matrix["matrix"]["acceptance_budget_usd"],
        )
    )
    assert math.isfinite(acceptance_budget) and acceptance_budget > 0
    run = os.environ.get(
        "FLOWSQL_TEST_RUN_ID", time.strftime("%Y%m%dT%H%M%SZ", time.gmtime())
    )
    evidence = ROOT / "evidence/diagnosis-agent/t4" / run
    evidence.mkdir(parents=True, exist_ok=True)
    prior = []
    for path in evidence.parent.glob("*/*/session.json"):
        if evidence in path.parents:
            continue
        usage = json.loads(path.read_text()).get("usage", {})
        prior.append(
            usage.get("reserved_estimated_usd")
            if usage.get("model_request_pending") or usage.get("estimated_usd") is None
            else usage["estimated_usd"]
        )
    assert all(value is not None for value in prior), (
        "prior unknown costs require explicit reconciliation"
    )
    selected = config.models.data["codex"]
    (evidence / "frozen.json").write_text(
        json.dumps(
            {
                "model": selected["model"],
                "base_url": selected["base_url"],
                "reasoning_effort": selected["reasoning_effort"],
                "pricing": selected["pricing"],
                "actual_bill": "unknown",
                "matrix_sha256": hashlib.sha256(
                    (ROOT / "config/diagnosis-skills/evaluation.json").read_bytes()
                ).hexdigest(),
                "prior_estimated_usd": sum(prior),
                "acceptance_budget_usd": acceptance_budget,
            },
            indent=2,
        )
    )
    results = []
    for case in [c for c in matrix["cases"] if c["split"] == "acceptance"]:
        with InvestigationFixture(Path(sys.argv[1]).resolve(), evidence) as fixture:
            bases = {
                name: fixture.analyze(profile)
                for name, profile in [
                    ("normal", "dns_pcap"),
                    ("elevated", "dns_pcapng"),
                    ("repeat", "dns_slow"),
                ]
            }
            scopes = {}
            for name, choice in case["scopes"].items():
                basis = bases[choice["run"]]
                source = next(
                    s
                    for s in basis["derived_sources"]
                    if s["locator"]["table"].endswith(
                        "dns_transaction_ipv4_" + choice["view"]
                    )
                )
                scopes[name] = {
                    "source_ref": source["source_ref"],
                    "npm_run_id": basis["managed_result"]["run_id"],
                    "dns_ids": choice["dns_ids"],
                    "required_metrics": list(case["expected"][name]),
                }
            for repetition in range(1, matrix["matrix"]["acceptance_repetitions"] + 1):
                assert (
                    sum(prior)
                    + sum(r["telemetry"]["estimated_usd"] for r in results)
                    + case["budget"]["estimated_usd"]
                    <= acceptance_budget
                )
                name = case["case_id"] + "-" + str(repetition)
                directory = evidence / name
                directory.mkdir()
                (directory / "input.json").write_text(
                    json.dumps(
                        {"question": case["question"], "scopes": scopes},
                        ensure_ascii=False,
                        indent=2,
                    )
                )
                answer, calls, telemetry = invoke(
                    fixture, case, scopes, directory, config.models.path
                )
                checks = evaluation.hard_checks(
                    fixture, case, scopes, answer, calls, directory
                )
                results.append(dict(name=name, telemetry=telemetry, **checks))
                (evidence / "results.json").write_text(
                    json.dumps(results, ensure_ascii=False, indent=2)
                )
                print(
                    json.dumps(
                        {
                            "case": name,
                            "status": "hard_passed_review_pending",
                            "elapsed_ms": telemetry["elapsed_ms"],
                            "estimated_usd": telemetry["estimated_usd"],
                        },
                        ensure_ascii=False,
                    ),
                    flush=True,
                )
    assert len(results) == 12
    print(
        "Awaiting documented review.json for 12 actual reports: " + str(evidence),
        flush=True,
    )
    deadline = time.monotonic() + 600
    while time.monotonic() < deadline and not all(
        (evidence / r["name"] / "review.json").exists() for r in results
    ):
        time.sleep(1)
    for record in results:
        case = next(
            c for c in matrix["cases"] if record["name"].startswith(c["case_id"] + "-")
        )
        review = json.loads((evidence / record["name"] / "review.json").read_text())
        evaluation.validate_scores(
            matrix["matrix"],
            review,
            record["report_sha256"],
            case["forbidden_conclusions"],
        )
    (evidence / "acceptance.json").write_text(
        json.dumps(
            {
                "status": "passed",
                "cases": 12,
                "estimated_usd": sum(r["telemetry"]["estimated_usd"] for r in results),
                "bill": "unknown",
                "zero_skips": True,
                "results": results,
            },
            ensure_ascii=False,
            indent=2,
        )
    )


if __name__ == "__main__":
    main()
