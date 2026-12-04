"""Browser investigation against the real Agent and F1/F2, with paid model scripted."""

import json
import os
import subprocess
import sys
from pathlib import Path

from fixture import ROOT, Fixture, private_json


def main():
    output, node = Path(sys.argv[1]).resolve(), sys.argv[2]
    evidence = (
        ROOT
        / "evidence/diagnosis-workspace/conversation"
        / os.environ.get("FLOWSQL_TEST_RUN_ID", "local")
    )
    with Fixture(output, evidence) as fixture:
        fixture.start_agent()
        private = fixture.root / "conversation.json"
        private_json(
            private,
            {
                "direct": fixture.url("workspace"),
                "host": fixture.url("web"),
                "logins": fixture.login_secrets,
            },
        )
        subprocess.run(
            [
                node,
                str(Path(__file__).with_name("conversation.mjs")),
                str(private),
                str(evidence),
            ],
            check=True,
            timeout=150,
        )
        result = json.loads((evidence / "browser.json").read_text())
        status, session = fixture.request(
            "/sessions/" + result["session_id"],
            token=fixture.tokens["agent"],
            base="agent",
        )
        assert status == 200 and session["state"] == "completed", session
        assert len(session["messages"]) == 2
        bindings = session["context"]["source_bindings"]
        assert any(
            rule.get("rule", {}).get("value") == "run-a"
            for binding in bindings
            for rule in binding["constraints"]
        )
        assert session["context"]["focus"]["selection_refs"]
        assert any(binding["role"].startswith("selection:") for binding in bindings)
        reports = [a for a in session["artifacts"] if a["kind"] == "report_id"]
        assert len(reports) == 2, reports
        for index, artifact in enumerate(reports):
            status, report = fixture.request(
                "/data-access/call",
                {"name": "get_report", "arguments": {"report_id": artifact["id"]}},
                fixture.tokens["alice"],
                base="data",
            )
            assert status == 200
            status, data = fixture.request(
                "/data-access/call",
                {
                    "name": "get_evidence",
                    "arguments": {"evidence_id": report["evidence_ids"][0]},
                },
                fixture.tokens["alice"],
                base="data",
            )
            assert status == 200 and data["total_rows"] == (2 if index == 0 else 1), (
                data
            )
            assert all(row[0]["value"] == "run-a" for row in data["rows"])
        status, resync = fixture.request(
            "/sessions/" + session["session_id"] + "/events?after=0",
            token=fixture.tokens["agent"],
            base="agent",
        )
        assert status == 409 and resync["error"]["code"] == "RESYNC_REQUIRED"
    print(
        "PASS real Agent session, saved chart selection, constrained follow-up, cursor resync and browser history"
    )


if __name__ == "__main__":
    main()
