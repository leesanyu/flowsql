"""Real F1/F2 saved evidence, ownership and read-only computation assertions."""

import sqlite3
import time


def check_evidence(fixture, source, alice, bob):
    token = fixture.tokens["alice"]

    def workspace(path, body, owner=alice):
        return owner.request(path, body, base="workspace")[:2]

    def call(name, arguments, base="data"):
        status, result = fixture.request(
            "/data-access/call", {"name": name, "arguments": arguments}, token, base
        )
        assert status == 200, result
        deadline = time.monotonic() + 20
        while result.get("status") in ("running", "queued"):
            assert time.monotonic() < deadline
            time.sleep(0.05)
            status, result = fixture.request(
                "/data-access/call",
                {
                    "name": "get_operation",
                    "arguments": {"request_id": arguments["request_id"]},
                },
                token,
                base,
            )
            assert status == 200, result
        return result

    described = call("describe_source", {"source_ref": source})
    fields = {f["name"]: f["field_id"] for f in described["description"]["fields"]}
    workflow = [
        {"type": "view", "query": [{"op": "raw", "fields": list(fields.values())}]}
    ]
    operation = call(
        "query",
        {
            "request_id": "workspace.test.query",
            "source_ref": source,
            "workflow": workflow,
        },
    )
    saved = call(
        "save_evidence",
        {
            "request_id": "workspace.test.evidence",
            "result_ref": operation["result_ref"],
        },
    )
    eid = saved["evidence_id"]
    original = call("get_evidence", {"evidence_id": eid})
    report = {
        "title": "DNS 已存证据",
        "context": {
            "revision": "entry-check",
            "purpose": "原始DNS观察",
            "observation": "historical",
        },
        "evidence_ids": [eid],
        "blocks": [
            {"block_id": "rows", "kind": "table", "evidence_id": eid, "mapping": {}},
            {
                "block_id": "latency",
                "kind": "bar",
                "title": "DNS时延原始值",
                "evidence_id": eid,
                "mapping": {
                    "x": fields["dns_id"],
                    "y": fields["latency_ns"],
                    "series": fields["__npm_run_id"],
                },
            },
        ],
        "findings": [],
        "author": {"kind": "program"},
    }
    saved_report = call(
        "save_report",
        {
            "request_id": "workspace.test.report",
            "expected_revision": 0,
            "report": report,
        },
    )
    selection = call(
        "save_selection",
        {
            "request_id": "workspace.test.selection",
            "report_id": saved_report["report_id"],
            "report_revision": 1,
            "block_id": "rows",
            "rows": [1],
        },
    )
    status, bound = workspace(
        "/workspace/selection", {"selection_id": selection["selection_id"]}
    )
    assert status == 200 and bound == {
        "selection_id": selection["selection_id"],
        "evidence_id": eid,
        "report_id": saved_report["report_id"],
    }, bound
    query = {
        "workflow": workflow
        + [{"type": "sort", "by": [fields["dns_id"]], "sort": "descending"}]
    }
    # Existing workflow sort contract uses descending/ascending.
    status, computed = workspace(
        "/workspace/evidence/compute", {"evidence_id": eid, "query": query}
    )
    assert status == 200, computed
    assert computed["input_evidence_ids"] == [eid]
    assert computed["content_sha256"] == original["content_sha256"]
    assert computed["rows"][0][1]["value"] == "2", computed
    assert any(row[3] is None for row in computed["rows"])
    assert (
        workspace(
            "/workspace/evidence/compute",
            {"evidence_id": eid, "query": query},
            bob,
        )[0]
        == 404
    )
    assert (
        workspace(
            "/workspace/selection",
            {"selection_id": selection["selection_id"]},
            bob,
        )[0]
        == 404
    )
    assert (
        call("get_evidence", {"evidence_id": eid})["content_sha256"]
        == original["content_sha256"]
    )
    with sqlite3.connect(fixture.root / "dns.db") as database:
        database.execute("DROP VIEW dns_transaction_ipv4_final")
    try:
        status, offline = workspace(
            "/workspace/evidence/compute", {"evidence_id": eid, "query": query}
        )
        assert status == 200 and offline["rows"] == computed["rows"], offline
    finally:
        with sqlite3.connect(fixture.root / "dns.db") as database:
            database.execute(
                "CREATE VIEW dns_transaction_ipv4_final AS SELECT * FROM dns_rows"
            )
    return {
        "evidence_id": eid,
        "report_id": saved_report["report_id"],
        "selection_id": selection["selection_id"],
    }
