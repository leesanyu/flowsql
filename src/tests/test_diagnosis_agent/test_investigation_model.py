"""Budgeted original-model acceptance using an installed Agent and real business data."""

import hashlib
import json
import os
import shutil
import sqlite3
import subprocess
import sys
import tarfile
import tempfile
import time
from pathlib import Path

from investigation_fixture import ROOT, InvestigationFixture
from test_investigation import provenance_sources, scalar

sys.path.insert(0, str(ROOT / "tools"))
from test_environment.config import Config

BASELINE_USD = 34.2257102
TASK_LIMIT_USD = 6.0
ROUND_LIMIT_USD = 1.5


def install(output, root, python):
    with tarfile.open(output / "flowsql-diagnosis-agent.tar.gz") as archive:
        archive.extractall(root, filter="data")
    source = root / "flowsql-diagnosis-agent"
    subprocess.run(
        [
            python,
            "-m",
            "build",
            "--wheel",
            "--no-isolation",
            "--outdir",
            str(root / "dist"),
            str(source),
        ],
        check=True,
        capture_output=True,
    )
    wheel = next((root / "dist").glob("*.whl"))
    site = root / "installed"
    subprocess.run(
        [
            shutil.which("pip"),
            "--python",
            python,
            "install",
            "--no-deps",
            "--target",
            str(site),
            str(wheel),
        ],
        check=True,
        capture_output=True,
    )
    probe = subprocess.run(
        [
            python,
            "-I",
            "-c",
            "import sys;sys.path.insert(0,"
            + repr(str(site))
            + ");import flowsql_diagnosis_agent;print(flowsql_diagnosis_agent.__file__)",
        ],
        check=True,
        capture_output=True,
        text=True,
        cwd=root,
    )
    assert str(site) in probe.stdout and str(ROOT) not in probe.stdout
    return site


def origin(basis, field_id):
    if "correlation" in basis:
        lineage = next(
            item for item in basis["field_lineage"] if item["field_id"] == field_id
        )
        source = basis["correlation"]["inputs"][0 if lineage["side"] == "left" else 1]
        return origin(source["basis"], lineage["input_field_id"])
    description = basis["source"]["description"]
    field = next(item for item in description["fields"] if item["field_id"] == field_id)
    return description["locator"]["table"], field["name"]


def check_joined(evidences, baseline):
    columns = [("sales", name) for name in ("sale_id", "customer_id", "day", "amount")]
    columns += [
        ("customers", "region_id"),
        ("regions", "label"),
        ("regions", "promotion_on"),
    ]
    candidates = []
    for data in evidences:
        if (
            "calculation" in data["basis"]
            or len(provenance_sources(data["basis"])) != 3
        ):
            continue
        origins = {
            origin(data["basis"], field["field_id"]): index
            for index, field in enumerate(data["fields"])
        }
        if not set(columns) <= set(origins):
            continue
        rows = sorted(
            [
                [scalar(row[origins[column]]) for column in columns]
                for row in data["rows"]
            ],
            key=lambda row: row[0],
        )
        if rows == [list(row) for row in baseline["joined"]]:
            candidates.append(data["evidence_id"])
    assert candidates, (
        "no complete three-source evidence matches the independent SQL and required lineage"
    )
    return candidates


def check_daily(evidences, baseline):
    for data in evidences:
        basis = data["basis"]
        if (
            "source" not in basis
            or basis["source"]["description"]["locator"]["table"] != "sales"
        ):
            continue
        descriptions = {
            f["name"]: f["field_id"] for f in basis["source"]["description"]["fields"]
        }
        for step in basis["effective_workflow"]["workflow"]:
            if step["type"] != "view":
                continue
            for query in step["query"]:
                if (
                    query["op"] != "aggregate"
                    or descriptions["day"] not in query["groupBy"]
                ):
                    continue
                for measure in query["measures"]:
                    if (
                        measure["field"] != descriptions["amount"]
                        or measure["agg"] != "sum"
                    ):
                        continue
                    indices = {f["field_id"]: i for i, f in enumerate(data["fields"])}
                    rows = sorted(
                        [
                            [
                                scalar(row[indices[descriptions["day"]]]),
                                scalar(row[indices[measure["asFieldKey"]]]),
                            ]
                            for row in data["rows"]
                        ]
                    )
                    if rows == [[row[0], row[1]] for row in baseline["daily"]]:
                        return data["evidence_id"]
    raise AssertionError("server-side daily sums do not match independent SQL")


class Acceptance:
    def __init__(self, fixture, evidence, ledger, run):
        self.fixture, self.evidence, self.ledger, self.run = (
            fixture,
            evidence,
            ledger,
            run,
        )
        self.records = json.loads(ledger.read_text()) if ledger.exists() else []

    def persist_costs(self):
        self.ledger.write_text(json.dumps(self.records, ensure_ascii=False, indent=2))

    def round(self, label, text, session=None, steer=False):
        spent = sum(item["charged_or_reserved_usd"] for item in self.records)
        assert spent + ROUND_LIMIT_USD <= TASK_LIMIT_USD, (
            "Task model budget exhausted; no request sent"
        )
        assert BASELINE_USD + spent + ROUND_LIMIT_USD <= 50, (
            "Total authorized model budget exhausted"
        )
        record = {
            "run": self.run,
            "label": label,
            "charged_or_reserved_usd": ROUND_LIMIT_USD,
            "state": "reserved",
            "actual_bill_usd": None,
        }
        self.records.append(record)
        self.persist_costs()
        started = time.monotonic()
        body = {"request_id": self.run + "-" + label, "text": text}
        if session:
            body["expected_context_revision"] = session["context_revision"]
            if session["pending_input"]:
                body["reply_to_question_id"] = session["pending_input"]["question_id"]
        sid = session["session_id"] if session else None
        try:
            submitted = self.fixture.agent(
                "/sessions/" + sid + "/messages" if sid else "/sessions", body
            )
            session = submitted["session"]
            sid = session["session_id"]
            steered = False
            deadline = started + 195
            while time.monotonic() < deadline:
                session = self.fixture.agent("/sessions/" + sid)
                if (
                    steer
                    and not steered
                    and session["state"] == "running"
                    and session["usage"].get("model_request_pending")
                ):
                    response = self.fixture.agent(
                        "/sessions/" + sid + "/messages",
                        {
                            "request_id": self.run + "-steer",
                            "text": "重点比较东区，但保留西区作为对照，也保留未匹配客户和未知金额；先回答，不需要报告。",
                            "expected_context_revision": session["context_revision"],
                        },
                    )
                    assert response["status"] == "accepted", response
                    steered = True
                if session["state"] not in {
                    "queued",
                    "running",
                    "pausing",
                    "cancelling",
                }:
                    break
                time.sleep(0.1)
            assert session["state"] not in {
                "queued",
                "running",
                "pausing",
                "cancelling",
            }, "model run exceeded bounded wait"
            if steer:
                assert steered and any(
                    m["request_id"] == self.run + "-steer"
                    and m["application_status"] == "applied"
                    for m in session["messages"]
                ), "running steering was not applied"
            assert session["state"] in {"completed", "waiting_input"}, session.get(
                "error"
            )
            return session
        finally:
            if sid:
                session = self.fixture.agent("/sessions/" + sid)
                (self.evidence / (label + "-session.json")).write_text(
                    json.dumps(session, ensure_ascii=False, indent=2)
                )
                usage = session["usage"]
                terminal = session["state"] not in {
                    "queued",
                    "running",
                    "pausing",
                    "cancelling",
                }
                known = (
                    terminal
                    and not usage.get("model_request_pending")
                    and usage.get("estimated_usd") is not None
                )
                record.update(
                    session_id=sid,
                    run_id=session["run_id"],
                    state=session["state"],
                    elapsed_seconds=round(time.monotonic() - started, 3),
                    usage=usage,
                )
                if known:
                    record["charged_or_reserved_usd"] = usage["estimated_usd"]
                activities, cursor = [], 0
                while True:
                    page = self.fixture.agent(
                        "/sessions/"
                        + sid
                        + "/activities?limit=100&after="
                        + str(cursor)
                    )
                    activities.extend(page["items"])
                    if page["next_cursor"] is None:
                        break
                    cursor = page["next_cursor"]
                (self.evidence / (label + "-activities.json")).write_text(
                    json.dumps(activities, ensure_ascii=False, indent=2)
                )
                with sqlite3.connect(self.fixture.root / "agent.sqlite") as db:
                    db.row_factory = sqlite3.Row
                    operations = [
                        {
                            **dict(row),
                            "arguments": json.loads(row["arguments"]),
                            "result": json.loads(row["result"])
                            if row["result"]
                            else None,
                        }
                        for row in db.execute(
                            "SELECT * FROM operations WHERE sid=?", (sid,)
                        )
                    ]
                (self.evidence / (label + "-operations.json")).write_text(
                    json.dumps(operations, ensure_ascii=False, indent=2)
                )
            self.persist_costs()
            print(
                json.dumps(
                    {
                        key: record[key]
                        for key in ("label", "state", "charged_or_reserved_usd")
                    },
                    ensure_ascii=False,
                ),
                flush=True,
            )


def main():
    config = Config()
    config.models.secret()
    selected = config.models.data["codex"]
    assert selected["pricing"] is not None
    output = Path(sys.argv[1]).resolve()
    run = os.environ.get(
        "FLOWSQL_TEST_RUN_ID", time.strftime("%Y%m%dT%H%M%SZ", time.gmtime())
    )
    evidence = ROOT / "evidence/diagnosis-investigation/real-model" / run
    evidence.mkdir(parents=True, exist_ok=True)
    ledger = evidence.parent / "cost-ledger.json"
    evidence.joinpath("frozen.json").write_text(
        json.dumps(
            {
                "model": selected["model"],
                "reasoning_effort": selected["reasoning_effort"],
                "pricing": selected["pricing"],
                "model_configuration_sha256": hashlib.sha256(
                    json.dumps(
                        {
                            key: value
                            for key, value in selected.items()
                            if key != "api_key_ref"
                        },
                        sort_keys=True,
                    ).encode()
                ).hexdigest(),
                "prior_conservative_usd": BASELINE_USD,
                "task_limit_usd": TASK_LIMIT_USD,
                "total_authorization_usd": 50,
                "actual_bill_usd": None,
            },
            indent=2,
        )
    )
    root = Path(tempfile.mkdtemp(prefix="flowsql-investigation-installed-"))
    python = os.environ.get("FLOWSQL_TEST_AGENT_PYTHON", sys.executable)
    site = install(output, root, python)
    with InvestigationFixture(output, evidence) as fixture:
        fixture.start_agent(models=config.models, installed_site=site)
        acceptance = Acceptance(fixture, evidence, ledger, run)
        baseline = fixture.baseline()
        evidence.joinpath("independent-sql.json").write_text(
            json.dumps(baseline, ensure_ascii=False, indent=2)
        )
        session = acceptance.round(
            "investigate",
            "12月2日销售额为什么比12月1日低？请从当前授权数据域自行发现来源，跨客户和地区核对，寻找反证和信息缺口。"
            "保存逐笔关联证据，保留销售ID、客户ID、日期、金额、地区ID、地区标签和促销状态，未匹配客户与未知金额不能丢失；同时给出按日期的服务端销售额汇总。"
            "先给简短调查答复，区分事实、候选原因、反证和缺口，不生成报告或额外图表。",
            steer=True,
        )
        if session["state"] == "waiting_input":
            assert session["pending_input"]["kind"] == "clarification", session[
                "pending_input"
            ]
            session = acceptance.round(
                "clarify",
                "业务口径确认：比较2026年12月1日与12月2日；销售记录的客户编号指向客户维表同一客户主键，客户的地区编号指向地区维表唯一主键。"
                "以销售为左侧保留未匹配记录；金额单位相同，NULL表示未知；促销状态是当前快照，缺少变更时间，不能据此认定因果。请继续并保留对照，不生成报告。",
                session,
            )
        assert session["state"] == "completed", session.get("pending_input")
        assert session["adopted_skills"].get("flowsql-source-correlation")
        assert not any(a["kind"] == "report_id" for a in session["artifacts"])
        evidence_ids = [
            a["id"] for a in session["artifacts"] if a["kind"] == "evidence_id"
        ]
        saved = [
            fixture.call("get_evidence", {"evidence_id": identity})
            for identity in evidence_ids
        ]
        matched = check_joined(saved, baseline)
        daily = check_daily(saved, baseline)
        evidence.joinpath("saved-evidence.json").write_text(
            json.dumps(saved, ensure_ascii=False, indent=2)
        )
        text = "\n".join(m["answer"] or "" for m in session["messages"])
        assert (
            any(word in text for word in ("候选", "可能", "假设"))
            and any(word in text for word in ("反证", "对照"))
            and any(word in text for word in ("缺口", "缺少", "不足"))
        )
        with sqlite3.connect(fixture.root / "agent.sqlite") as db:
            before = db.execute(
                "SELECT count(*) FROM operations WHERE sid=? AND tool IN ('query','correlate_results')",
                (session["session_id"],),
            ).fetchone()[0]
        report_session = acceptance.round(
            "report",
            "请只复用已经保存的证据生成一份可核对报告，包含关联明细、事实、候选解释、反证与信息缺口；不再查询，不必加图。",
            session,
        )
        assert report_session["state"] == "completed", report_session.get(
            "pending_input"
        )
        reports = [
            a["id"] for a in report_session["artifacts"] if a["kind"] == "report_id"
        ]
        assert reports
        report = fixture.call("get_report", {"report_id": reports[-1]})
        assert set(report["evidence_ids"]) <= set(evidence_ids) and set(
            report["evidence_ids"]
        ) & set(matched)
        with sqlite3.connect(fixture.root / "agent.sqlite") as db:
            assert (
                db.execute(
                    "SELECT count(*) FROM operations WHERE sid=? AND tool IN ('query','correlate_results')",
                    (session["session_id"],),
                ).fetchone()[0]
                == before
            )
        simple = acceptance.round(
            "simple",
            "你目前提供哪些调查方法？简要说明用途即可。无需查询数据、无需报告。",
        )
        assert simple["state"] == "completed" and not simple["artifacts"], simple.get(
            "error"
        )
        evidence.joinpath("checks.json").write_text(
            json.dumps(
                {
                    "three_source_sql_values": True,
                    "daily_sql_values": daily,
                    "skill_adopted": True,
                    "steering_applied": True,
                    "ordinary_answer_without_report": True,
                    "requested_report_reuses_evidence": True,
                    "simple_answer_without_artifacts": True,
                    "manual_content_review": "pending",
                },
                indent=2,
            )
        )
    print(
        "PASS real-model investigation checks; review saved answer/claims before accepting the Feature"
    )


if __name__ == "__main__":
    main()
