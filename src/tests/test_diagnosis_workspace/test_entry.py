import os
import subprocess
import sys
import zipfile
from pathlib import Path

from evidence_checks import check_evidence
from fixture import ROOT, Fixture, private_json


def main():
    output, node = Path(sys.argv[1]).resolve(), sys.argv[2]
    evidence = (
        ROOT
        / "evidence/diagnosis-workspace/entry"
        / os.environ.get("FLOWSQL_TEST_RUN_ID", "local")
    )
    with Fixture(output, evidence) as fixture:
        token = fixture.tokens["alice"]
        status, listing = fixture.request("/workspace/sources", {}, token)
        assert status == 200 and len(listing["sources"]) == 1, listing
        source = listing["sources"][0]["source_ref"]
        assert (
            fixture.request(
                "/workspace/describe", {"source_ref": source}, fixture.tokens["bob"]
            )[0]
            == 403
        )
        status, data = fixture.request("/workspace/runs", {"source_ref": source}, token)
        assert status == 200 and {row[0]["value"] for row in data["rows"]} == {
            "run-a",
            "run-b",
        }, data
        assert (
            fixture.request(
                "/data-access/call", {"name": "query", "arguments": {}}, token
            )[0]
            == 403
        )
        assert (
            fixture.request("/agent/sessions", token=fixture.tokens["agent"])[0] == 503
        )
        status, catalog = fixture.request("/api/visualization/sources")
        assert status == 200
        assert any(
            s["label"].endswith(".dns_transaction_ipv4_final")
            for s in catalog["sources"]
        )
        exploration = next(
            s
            for s in catalog["sources"]
            if s["label"].endswith(".dns_transaction_ipv4_final")
        )
        handoff = {
            "source_id": exploration["source_id"],
            "schema_revision": "stale",
            "source_ref": source,
        }
        assert fixture.request("/workspace/handoff", handoff, token)[0] == 409
        status, described = fixture.request(
            "/api/visualization/sources/" + exploration["source_id"]
        )
        assert status == 200
        handoff["schema_revision"] = described["schema_revision"]
        assert fixture.request("/workspace/handoff", handoff, token)[0] == 200
        artifacts = check_evidence(fixture, source)
        private = fixture.root / "browser.json"
        private_json(
            private,
            {
                **artifacts,
                "direct": fixture.url("workspace"),
                "host": fixture.url("web"),
                "token": token,
                "denied_token": fixture.tokens["bob"],
                "agent_token": fixture.tokens["agent"],
            },
        )
        subprocess.run(
            [
                node,
                str(Path(__file__).with_name("browser.mjs")),
                str(private),
                str(evidence),
            ],
            check=True,
            timeout=210,
        )
        downloads = evidence / "downloads"
        archives = list(downloads.glob("*.zip"))
        pdfs = list(downloads.glob("*.pdf"))
        assert archives and pdfs
        with zipfile.ZipFile(archives[-1]) as archive:
            markdown = next(name for name in archive.namelist() if name.endswith(".md"))
            text = archive.read(markdown).decode()
            assert "冲突时必须保留的本地草稿" in text and "人工" in text
        text = subprocess.check_output(["pdftotext", str(pdfs[-1]), "-"], text=True)
        assert "冲突时必须保留的本地草稿" in text, text
    print(
        "PASS actual framework source isolation, public DNS view, standalone and embedded browser handoff"
    )


if __name__ == "__main__":
    main()
