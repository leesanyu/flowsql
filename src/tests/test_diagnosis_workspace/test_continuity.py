"""Continuous investigation through real F1/F2/F7 and Chromium; no paid model."""

import os
import subprocess
import sys
from pathlib import Path

from fixture import ROOT, Fixture, private_json


def main():
    output, node = Path(sys.argv[1]).resolve(), sys.argv[2]
    evidence = (
        ROOT
        / "evidence/diagnosis-agent-experience/continuity"
        / os.environ.get("FLOWSQL_TEST_RUN_ID", "local")
    )
    with Fixture(output, evidence) as fixture:
        fixture.start_agent()
        private = fixture.root / "continuity.json"
        private_json(
            private,
            {"direct": fixture.url("workspace"), "logins": fixture.login_secrets},
        )
        subprocess.run(
            [
                node,
                str(Path(__file__).with_name("continuity.mjs")),
                str(private),
                str(evidence),
            ],
            check=True,
            timeout=180,
        )
    print(
        "PASS continuous steering, pause/continue, explicit answers, drafts and late-response isolation"
    )


if __name__ == "__main__":
    main()
