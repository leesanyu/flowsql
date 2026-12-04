"""Verify standalone and real FlowSQL host theme behavior in Chromium."""

import os
import subprocess
import sys
from pathlib import Path

from fixture import ROOT, Fixture, private_json


def main():
    output, node = Path(sys.argv[1]).resolve(), sys.argv[2]
    evidence = (
        ROOT
        / "evidence/diagnosis-agent-experience/theme-ui"
        / os.environ.get("FLOWSQL_TEST_RUN_ID", "local")
    )
    with Fixture(output, evidence) as fixture:
        private = fixture.root / "theme-ui.json"
        private_json(
            private, {"direct": fixture.url("workspace"), "host": fixture.url("web")}
        )
        subprocess.run(
            [
                node,
                str(Path(__file__).with_name("theme_ui.mjs")),
                str(private),
                str(evidence),
            ],
            check=True,
            timeout=90,
        )
    print("PASS host/standalone theme, persistence, trusted bridge and single brand")


if __name__ == "__main__":
    main()
