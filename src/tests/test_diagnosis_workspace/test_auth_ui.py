"""Real browser login/restoration and owner-isolated report drafts."""

import os
import subprocess
import sys
from pathlib import Path

from fixture import ROOT, Fixture, private_json


def main():
    output, node = Path(sys.argv[1]).resolve(), sys.argv[2]
    evidence = (
        ROOT
        / "evidence/diagnosis-agent-experience/auth-ui"
        / os.environ.get("FLOWSQL_TEST_RUN_ID", "local")
    )
    with Fixture(output, evidence) as fixture:
        fixture.start_agent()
        private = fixture.root / "auth-ui.json"
        private_json(
            private,
            {
                "direct": fixture.url("workspace"),
                "host": fixture.url("web"),
                "logins": fixture.login_secrets,
                "upstream_tokens": list(fixture.tokens.values()),
            },
        )
        subprocess.run(
            [
                node,
                str(Path(__file__).with_name("auth_ui.mjs")),
                str(private),
                str(evidence),
            ],
            check=True,
            timeout=150,
        )
    print(
        "PASS browser single login, cookie restore, identity isolation and retained owner report draft"
    )


if __name__ == "__main__":
    main()
