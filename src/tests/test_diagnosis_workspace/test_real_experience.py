"""Budgeted browser acceptance of the installed workbench and real three-source Agent."""

import hashlib
import json
import os
import subprocess
import sys
import tarfile
import tempfile
import zipfile
from pathlib import Path

from fixture import ROOT, private_json

sys.path.insert(0, str(ROOT / "src/tests/test_diagnosis_agent"))
from investigation_fixture import InvestigationFixture
from test_investigation_model import check_daily, check_joined, install

sys.path.insert(0, str(ROOT / "tools"))
from test_environment.config import Config


def main():
    output, node = Path(sys.argv[1]).resolve(), sys.argv[2]
    config = Config()
    config.models.secret()
    model = config.models.data["codex"]
    assert model["pricing"] is not None
    run = os.environ["FLOWSQL_TEST_RUN_ID"]
    evidence = ROOT / "evidence/diagnosis-agent-experience/real-model" / run
    evidence.mkdir(parents=True, exist_ok=True)
    ledger = evidence.parent / "cost-ledger.json"
    if not ledger.exists():
        ledger.write_text("[]")
    frozen = {key: value for key, value in model.items() if key != "api_key_ref"}
    (evidence / "frozen.json").write_text(
        json.dumps(
            {
                "model": frozen,
                "model_configuration_sha256": hashlib.sha256(
                    json.dumps(frozen, sort_keys=True).encode()
                ).hexdigest(),
                "prior_conservative_usd": 36.070133,
                "task_limit_usd": 6,
                "total_authorization_usd": 50,
                "actual_bill_usd": None,
            },
            indent=2,
        )
    )
    root = Path(tempfile.mkdtemp(prefix="flowsql-experience-installed-"))
    site = install(
        output, root, os.environ.get("FLOWSQL_TEST_AGENT_PYTHON", sys.executable)
    )
    with tarfile.open(output / "flowsql-diagnosis-workspace.tar.gz") as archive:
        archive.extractall(root, filter="data")
    fixture = InvestigationFixture(output, evidence, static_dir=root / "diagnosis")
    # F2's default executable is resolved from this fixture's own PATH; no host
    # binary or user configuration is replaced.
    chromium = os.environ.get("FLOWSQL_TEST_CHROMIUM") or str(
        max(
            (Path.home() / ".cache/ms-playwright").glob(
                "chromium_headless_shell-*/chrome-headless-shell-linux64/chrome-headless-shell"
            )
        )
    )
    binaries = fixture.root / "bin"
    binaries.mkdir()
    (binaries / "chromium").symlink_to(chromium)
    fixture.environment["PATH"] = (
        str(binaries) + os.pathsep + fixture.environment["PATH"]
    )
    with fixture:
        fixture.start_agent(models=config.models, installed_site=site)
        fixture.start_workbench()
        private = fixture.root / "experience.json"
        private_json(
            private,
            {
                "direct": fixture.url("workspace"),
                "host": fixture.url("web"),
                "logins": fixture.login_secrets,
                "ledger": str(ledger),
                "run": run,
                "prior_usd": 36.070133,
            },
        )
        baseline = fixture.baseline()
        (evidence / "independent-sql.json").write_text(json.dumps(baseline, indent=2))
        subprocess.run(
            [
                node,
                str(Path(__file__).with_name("real_experience.mjs")),
                str(private),
                str(evidence),
            ],
            check=True,
            timeout=690,
        )
        browser = json.loads((evidence / "browser.json").read_text())
        saved = [
            fixture.call("get_evidence", {"evidence_id": identity})
            for identity in browser["before_evidence_ids"]
        ]
        matched = check_joined(saved, baseline)
        daily = check_daily(saved, baseline)
        report = fixture.call("get_report", {"report_id": browser["report_id"]})
        assert set(report["evidence_ids"]) & set(matched)
        (evidence / "saved-evidence.json").write_text(
            json.dumps(saved, ensure_ascii=False, indent=2)
        )
        (evidence / "report.json").write_text(
            json.dumps(report, ensure_ascii=False, indent=2)
        )
        activities, cursor = [], 0
        while True:
            page = fixture.agent(
                f"/sessions/{browser['session_id']}/activities?limit=100&after={cursor}"
            )
            activities.extend(page["items"])
            cursor = page["next_cursor"]
            if cursor is None:
                break
        (evidence / "activities.json").write_text(
            json.dumps(activities, ensure_ascii=False, indent=2)
        )
        downloads = evidence / "downloads"
        with zipfile.ZipFile(next(downloads.glob("*.zip"))) as archive:
            exported = json.loads(archive.read("report.json"))
            assert exported == report
            markdown = archive.read(
                next(name for name in archive.namelist() if name.endswith(".md"))
            ).decode()
            assert all(table in markdown for table in ("sales", "customers", "regions"))
        pdf = subprocess.check_output(
            ["pdftotext", str(next(downloads.glob("*.pdf"))), "-"], text=True
        )
        assert all(table in pdf for table in ("sales", "customers", "regions"))
        (evidence / "checks.json").write_text(
            json.dumps(
                {
                    "browser": browser["checks"],
                    "joined_sql": matched,
                    "daily_sql": daily,
                    "report_three_sources": True,
                    "markdown_pdf_three_sources": True,
                    "manual_content_review": "pending",
                },
                indent=2,
            )
        )
    print(
        "PASS real model workbench, three-source SQL, steering, installed standalone/embedded and MD/PDF; content review required"
    )


if __name__ == "__main__":
    main()
