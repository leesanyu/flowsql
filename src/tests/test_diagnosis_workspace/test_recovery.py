"""Real process kill and network/response loss, isolated owned resources only."""

import json
import os
import signal
import subprocess
import sys
import time
from pathlib import Path

from fixture import ROOT, Fixture, private_json


def main():
    output, node = Path(sys.argv[1]).resolve(), sys.argv[2]
    evidence = (
        ROOT
        / "evidence/diagnosis-workspace/recovery"
        / os.environ.get("FLOWSQL_TEST_RUN_ID", "local")
    )
    with Fixture(output, evidence) as fixture:
        agent = fixture.start_agent()
        private = fixture.root / "recovery.json"
        private_json(
            private,
            {
                "direct": fixture.url("workspace"),
                "token": fixture.tokens["alice"],
                "agent_token": fixture.tokens["agent"],
            },
        )
        phase = evidence / "phase"
        phase.write_text("start")
        browser = subprocess.Popen(
            [
                node,
                str(Path(__file__).with_name("recovery.mjs")),
                str(private),
                str(evidence),
            ]
        )
        try:
            deadline = time.monotonic() + 60
            while phase.read_text() != "restart":
                assert browser.poll() is None and time.monotonic() < deadline
                time.sleep(0.1)
            os.killpg(agent.pid, signal.SIGKILL)
            agent.wait(timeout=5)
            fixture.start_agent()
            assert browser.wait(timeout=120) == 0
        finally:
            if browser.poll() is None:
                browser.terminate()
                browser.wait(timeout=5)
        result = json.loads((evidence / "browser.json").read_text())
        status, sessions = fixture.request(
            "/sessions", token=fixture.tokens["agent"], base="agent"
        )
        assert status == 200 and len(sessions["items"]) == 2, sessions
        assert sorted(len(s["messages"]) for s in sessions["items"]) == [1, 3]
        import sqlite3

        with sqlite3.connect(fixture.root / "agent.sqlite") as database:
            assert (
                database.execute(
                    "SELECT count(*) FROM requests WHERE scope='create' AND request_id=?",
                    (result["request_id"],),
                ).fetchone()[0]
                == 1
            )
    print(
        "PASS real browser disconnect, cancellation, process restart and unknown-response reconciliation"
    )


if __name__ == "__main__":
    main()
