"""Explicit paid acceptance of the current one-click deployment; never part of regular CTest."""

import json
import sqlite3
import subprocess
import sys
import time
from pathlib import Path

from fixture import ROOT, private_json

sys.path.insert(0, str(ROOT / "tools"))
from diagnosis_manual import Manual, default_home
from diagnosis_models import ModelConfiguration
from test_environment.config import Config


def main():
    node = sys.argv[1]
    app = Manual(default_home())
    canonical = Config().models.data["codex"]
    selected = ModelConfiguration(app.home / "models.json").data["codex"]
    assert all(
        selected[k] == canonical[k]
        for k in ["model", "reasoning_effort", "base_url", "pricing"]
    )
    assert selected["model"] == "gpt-6.1-sol" and selected["reasoning_effort"] == "low"
    assert app.status()
    credentials = app.environment()
    evidence = (
        Path(sys.argv[2]).resolve()
        if len(sys.argv) > 2
        else (
            ROOT
            / "evidence/diagnosis-workspace"
            / ("real-" + time.strftime("%Y%m%dT%H%M%SZ", time.gmtime()))
        )
    )
    evidence.mkdir(parents=True, exist_ok=len(sys.argv) > 2)
    private = app.home / "workspace-acceptance.json"
    private_json(
        private,
        {
            "direct": app.endpoint("workspace"),
            "host": app.endpoint("web"),
            "principal": "analyst",
            "logins": {"analyst": credentials["FLOWSQL_MANUAL_LOGIN_SECRET"]},
            "resume_runs": json.loads((evidence / "runs.json").read_text())
            if len(sys.argv) > 2
            else [],
        },
    )
    print("EVIDENCE", evidence, flush=True)
    try:
        result = subprocess.run(
            [
                node,
                str(Path(__file__).with_name("real_browser.mjs")),
                str(private),
                str(evidence),
            ],
            check=False,
            timeout=760,
        )
    finally:
        runs_path = evidence / "runs.json"
        runs = json.loads(runs_path.read_text()) if runs_path.exists() else []
        for run in runs:
            path = evidence / (run["label"] + "-session.json")
            if not path.exists():
                snapshot = app.agent("/sessions/" + run["session_id"])
                if snapshot["state"] in {"queued", "running", "cancelling"}:
                    app.control(run["session_id"], "cancel")
                path.write_text(json.dumps(snapshot, ensure_ascii=False, indent=2))
        sessions = [
            json.loads(path.read_text()) for path in evidence.glob("*-session.json")
        ]
        # Unknown/in-flight usage consumes its full run cap; never count it as zero.
        estimates = {}
        for session in sessions:
            usage = session["usage"]
            estimates[session["run_id"]] = (
                1.5
                if usage.get("model_request_pending")
                or usage.get("estimated_usd") is None
                else usage["estimated_usd"]
            )
        estimated = sum(estimates.values())
        (evidence / "cost.json").write_text(
            json.dumps(
                {
                    "model": selected["model"],
                    "reasoning_effort": selected["reasoning_effort"],
                    "estimated_usd": estimated,
                    "actual_bill_usd": None,
                    "provider_bill": "unknown",
                    "run_count": len(estimates),
                },
                indent=2,
            )
        )
        print("ESTIMATED_USD", estimated, flush=True)
    assert result.returncode == 0
    assert len(sessions) == 3
    # Model reports must reference actual durable data and leave NULL unchanged.
    with sqlite3.connect(
        "file:" + str(app.home / "results.db") + "?mode=ro", uri=True
    ) as database:
        baseline = database.execute(
            "SELECT __npm_run_id,entity_instance_id,dns_id,outcome,latency_ns "
            "FROM npm_dns_transaction_ipv4_final"
        ).fetchall()
    assert len(baseline) == 1 and baseline[0][3:] == ("response_only", None)
    checked_raw = checked_count = False
    for session in sessions:
        assert session["state"] == "completed"
        latest = next(
            a for a in reversed(session["artifacts"]) if a["kind"] == "report_id"
        )
        report = app.call(
            "get_report", {"report_id": latest["id"], "revision": latest["revision"]}
        )
        (evidence / (session["run_id"] + "-report.json")).write_text(
            json.dumps(report, ensure_ascii=False, indent=2)
        )
        assert any(b["kind"] == "table" for b in report["blocks"])
        assert any(b["kind"] not in {"table", "text"} for b in report["blocks"])
        assert report["findings"] and any(f["claims"] for f in report["findings"])
        for eid in report["evidence_ids"]:
            data = app.call("get_evidence", {"evidence_id": eid, "limit": 1000})
            assert data["evidence_kind"] == "data" and data["content_sha256"]
            assert data["basis"]["source"]["source_ref"] in [
                s["source_ref"] for s in session["context"]["source_bindings"]
            ]
            (evidence / (eid + "-evidence.json")).write_text(
                json.dumps(data, ensure_ascii=False, indent=2)
            )
            names = [field["name"] for field in data["fields"]]
            if "latency_ns" in names:
                assert data["rows"] and all(
                    row[names.index("latency_ns")] is None for row in data["rows"]
                )
                assert all(
                    row[names.index("outcome")]["value"] == "response_only"
                    for row in data["rows"]
                )
                checked_raw = True
            for block in report["blocks"]:
                if block["kind"] == "bar" and block.get("evidence_id") == eid:
                    fields = {
                        field["field_id"]: index
                        for index, field in enumerate(data["fields"])
                    }
                    assert len(data["rows"]) == 1
                    row = data["rows"][0]
                    assert (
                        row[fields[block["mapping"]["x"]]]["value"] == "response_only"
                    )
                    assert row[fields[block["mapping"]["y"]]]["value"] == "1"
                    checked_count = True
        if session["context"]["focus"]["selection_refs"]:
            assert any(
                binding["role"].startswith("selection:")
                for binding in session["context"]["source_bindings"]
            )
    assert checked_raw and checked_count
    (evidence / "fact-check.json").write_text(
        json.dumps(
            {
                "status": "passed",
                "source": "npm_dns_transaction_ipv4_final",
                "rows": 1,
                "outcome": "response_only",
                "latency_ns": None,
                "count_checked_against_source": True,
                "raw_null_preserved": True,
            },
            indent=2,
        )
    )
    print(
        "PASS original model, one-click production services, actual NPM DNS and dual-entry browser investigation"
    )


if __name__ == "__main__":
    main()
