"""Browser acceptance for the problem-first process layout."""

import os
import subprocess
import sys
from pathlib import Path

from fixture import ROOT, Fixture, private_json


def main():
    output, node = Path(sys.argv[1]).resolve(), sys.argv[2]
    evidence = (
        ROOT
        / "evidence/diagnosis-agent-experience/process-ui"
        / os.environ.get("FLOWSQL_TEST_RUN_ID", "local")
    )
    with Fixture(output, evidence) as fixture:
        fixture.start_agent()
        private = fixture.root / "process-ui.json"
        private_json(
            private,
            {"direct": fixture.url("workspace"), "logins": fixture.login_secrets},
        )
        subprocess.run(
            [
                node,
                str(Path(__file__).with_name("process_ui.mjs")),
                str(private),
                str(evidence),
            ],
            check=True,
            timeout=120,
        )
    print(
        "PASS problem-first conversation, real activity projection, skill drawer and responsive process layout"
    )


if __name__ == "__main__":
    main()
