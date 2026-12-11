"""Actual framework + SQLite + saved reports + Chromium; no Agent or source after save."""
import hashlib
import json
import math
import os
import secrets
import signal
import socket
import sqlite3
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]


def main():
    output, node = Path(sys.argv[1]).resolve(), sys.argv[2]
    export_mode = len(sys.argv) > 3 and sys.argv[3] == "export"
    fixture = Path(tempfile.mkdtemp(prefix="flowsql-artifacts-browser-"))
    evidence = ROOT / ("evidence/diagnosis-artifacts/t3/export-browser" if export_mode else
        "evidence/diagnosis-artifacts/t2/browser") / os.environ.get("FLOWSQL_TEST_RUN_ID", secrets.token_hex(6))
    evidence.mkdir(parents=True, exist_ok=True)
    with socket.socket() as reservation:
        reservation.bind(("127.0.0.1", 0))
        port = reservation.getsockname()[1]
    base = f"http://127.0.0.1:{port}"
    tokens = {name: secrets.token_urlsafe(32) for name in ("alice", "bob")}
    environment = dict(os.environ, LD_LIBRARY_PATH=str(output))
    environment.update({f"FLOWSQL_ARTIFACT_BROWSER_{name.upper()}": token for name, token in tokens.items()})
    connection = urllib.request.build_opener(urllib.request.ProxyHandler({}))

    def call(name, args, principal="alice", expected=200, origin=None):
        headers = {"Authorization": "Bearer " + tokens[principal], "Content-Type": "application/json"}
        if origin:
            headers["Origin"] = origin
        request = urllib.request.Request(base + "/data-access/call", json.dumps({"name": name, "arguments": args}).encode(), headers)
        try:
            response = connection.open(request, timeout=15)
        except urllib.error.HTTPError as error:
            response = error
        assert response.status == expected, (name, response.status, response.read().decode())
        return json.load(response)

    def query(source, fields, prefix, extra=None, aggregate=None):
        workflow = (extra or []) + [{"type": "view", "query": aggregate or [{"op": "raw", "fields": fields}]}]
        operation = call("query", {"request_id": prefix, "source_ref": source, "workflow": workflow})
        deadline = time.monotonic() + 8
        while operation["status"] in ("queued", "running") and time.monotonic() < deadline:
            time.sleep(.01)
            operation = call("get_operation", {"operation_id": operation["operation_id"]})
        assert operation["status"] == "completed", operation
        return operation["result_ref"]

    def save(result, prefix):
        receipt = call("save_evidence", {"request_id": prefix, "result_ref": result})
        data = call("get_evidence", {"evidence_id": receipt["evidence_id"], "limit": 1000})
        return receipt["evidence_id"], data

    database = fixture / "source.db"
    scenarios = [("commerce", ["order_index", "segment", "amount", "region", "total", "record", "booked"], 1, "元"),
                 ("device", ["sample", "sensor", "reading", "line", "reference", "serial", "observed"], 10, "μm"),
                 ("network", ["ordinal", "endpoint", "duration", "direction", "population", "flow", "captured"], .1, "ms")]
    with sqlite3.connect(database) as db:
        for table, columns, scale, _ in scenarios:
            types = ["REAL", "TEXT", "REAL", "TEXT", "REAL", "INTEGER", "TEXT"]
            db.execute(f'CREATE TABLE "{table}"(' + ",".join(f'"{c}" {t}' for c, t in zip(columns, types, strict=True)) + ")")
            values = [1, 2, 3, 4, 100, None]
            db.executemany(f'INSERT INTO "{table}" VALUES(?,?,?,?,?,?,?)', [(i + 1, f"类别{i}", None if v is None else v * scale,
                "系列A" if i < 5 else "系列B", 110 * scale, 9007199254740993 + i,
                f"2026-11-29T00:00:0{i}.123456789Z") for i, v in enumerate(values)])
        db.execute("CREATE TABLE many(id INTEGER,value REAL)")
        db.executemany("INSERT INTO many VALUES(?,?)", [(9007199254740993 + i, i / 10) for i in range(125)])
    policy = {"subjects": [{"principal": name, "token_env": f"FLOWSQL_ARTIFACT_BROWSER_{name.upper()}", "sources": [
        {"locator": {"kind": "database_table", "type": "sqlite", "name": "fixture", "schema": "main", "table": table}, "operations": ["query"]}
        for table in [s[0] for s in scenarios] + ["many"]] if name == "alice" else []} for name in tokens]}
    (fixture / "policy.json").write_text(json.dumps(policy))
    artifact_config = {"state_path": str(fixture / "artifacts.db"),
        "contract_file": str(ROOT / "config/diagnosis-artifacts/api.schema.json"),
        "subjects": [{"principal": name, "permissions": ["read", "write"]} for name in tokens]}
    if export_mode:
        installed = sorted((Path.home() / ".cache/ms-playwright").glob(
            "chromium_headless_shell-*/chrome-headless-shell-linux64/chrome-headless-shell"))
        executable = os.environ.get("FLOWSQL_TEST_CHROMIUM") or (str(installed[-1]) if installed else None)
        assert executable and Path(executable).is_file(), "required native Chromium is unavailable"
        artifact_config["chromium_executable"] = executable
    (fixture / "artifacts.json").write_text(json.dumps(artifact_config))
    deployment = {"services": [{"name": "artifacts", "option": json.dumps({"host": "127.0.0.1", "port": port,
        "policy_file": str(fixture / "policy.json"), "state_path": str(fixture / "access.db"),
        "contract_file": str(ROOT / "config/agent-data-access/api.schema.json"), "browser_origins": [base]}), "plugins": [
        {"name": str(output / "libflowsql_config_channel.so"), "option": f"db_path={fixture}/config.db"},
        {"name": str(output / "libflowsql_database.so"), "option": f"type=sqlite;name=fixture;path={database}"},
        {"name": str(output / "libflowsql_data_access.so")},
        {"name": str(output / "libflowsql_diagnosis_artifacts.so"), "option": f"config_file={fixture}/artifacts.json"}]}]}
    (fixture / "deploy.json").write_text(json.dumps(deployment))
    log = (evidence / "service.log").open("w")
    process = None

    def start():
        nonlocal process
        process = subprocess.Popen([str(output / "flowsql"), "--config", str(fixture / "deploy.json")], cwd=fixture,
            env=environment, stdout=log, stderr=log, start_new_session=True)
        deadline = time.monotonic() + 12
        while time.monotonic() < deadline and process.poll() is None:
            try:
                with connection.open(base + "/artifacts/", timeout=1) as response:
                    if response.status == 200:
                        return
            except (OSError, urllib.error.HTTPError):
                time.sleep(.05)
        raise AssertionError("isolated framework reader did not start; see service.log")

    def stop():
        if process is not None and process.poll() is None:
            process.terminate()
            try:
                process.wait(timeout=8)
            except subprocess.TimeoutExpired:
                os.killpg(process.pid, signal.SIGKILL)
                process.wait(timeout=3)

    reports, saved_hashes = [], {}
    try:
        start()
        sources = {s["locator"]["table"]: s["source_ref"] for s in call("list_sources", {})["sources"]}
        for table, _, scale, unit in scenarios:
            ref = query(sources[table], [f"f{i}" for i in range(7)], table)
            raw_id, raw = save(ref, table + "-raw")
            computed = {}
            for kind, parameters in [("ratio", {"denominator_field_id": "f4"}), ("histogram", {"boundaries": [v * scale for v in [0, 1, 2, 4, 100]]}), ("box", {})]:
                op = call("derive_result", {"request_id": table + "-" + kind, "result_ref": ref,
                    "calculation": {"kind": kind, "field_id": "f2", **parameters}})
                computed[kind] = save(op["result_ref"], table + "-saved-" + kind)
            def values(kind, field, data_by_kind=computed):
                data = data_by_kind[kind][1]
                index = next(i for i, f in enumerate(data["fields"]) if f["field_id"] == field)
                return [r[index] for r in data["rows"]]
            assert [int(v["value"]) for v in values("histogram", "calc.count")] == [0, 1, 2, 2]
            for role, expected in [("q1", 2), ("median", 3), ("q3", 4), ("lower", 1), ("upper", 4)]:
                assert math.isclose(float(values("box", "calc." + role)[0]["value"]), expected * scale, rel_tol=1e-12)
            assert float(values("box", "calc.outlier")[1]["value"]) == 100 * scale
            formats = {"f2": {"style": "fixed", "fraction_digits": 2, "unit": unit}, "f6": {"style": "plain", "timezone": "Asia/Shanghai"}}
            mappings = {"line": {"x": "f6", "y": "f2", "series": "f3"}, "bar": {"x": "f1", "y": "f2", "series": "f3"},
                "pie": {"category": "f1", "value": "f2", "ratio": "calc.ratio", "denominator": "f4"},
                "histogram": {"lower": "calc.bin_lower", "upper": "calc.bin_upper", "count": "calc.count"},
                "stack": {"x": "f1", "series": "f3", "value": "f2", "ratio": "calc.ratio", "denominator": "f4"},
                "scatter": {"x": "f0", "y": "f2", "row_id": "f5"},
                "box": {"group": "calc.group", "q1": "calc.q1", "median": "calc.median", "q3": "calc.q3", "lower": "calc.lower", "upper": "calc.upper", "outlier": "calc.outlier"},
                "heatmap": {"x": "f1", "y": "f3", "value": "f2"}}
            blocks = []
            for kind, mapping in mappings.items():
                data_id, data = computed["ratio"] if kind in ("pie", "stack") else computed[kind] if kind in ("box", "histogram") else (raw_id, raw)
                field_ids = {f["field_id"] for f in data["fields"]}
                blocks.append({"block_id": kind, "kind": kind, "title": kind + " · " + table,
                    "evidence_id": data_id, "mapping": mapping, "formats": {k: v for k, v in formats.items() if k in field_ids},
                    "options": {"normalized": kind == "stack", **({"timezone": "Asia/Shanghai"} if kind == "line" else {})}})
            blocks += [{"block_id": "table", "kind": "table", "evidence_id": raw_id, "mapping": {}, "formats": formats},
                       {"block_id": "text", "kind": "text", "text": "保存证据的通用呈现；不推断领域含义。", "evidence_ids": [raw_id]}]
            report = {"title": table + " 通用报告", "context": {"revision": table + "-context", "purpose": "数据无关呈现",
                "observation": "historical", "time_window": {"field_id": "f6", "start": "2026-11-29T00:00:00.123456789Z", "end": "2026-11-29T00:00:06Z", "timezone": "Asia/Shanghai"}},
                "evidence_ids": [raw_id] + [v[0] for v in computed.values()], "blocks": blocks,
                "findings": [{"finding_id": "actual", "observation": "结构化声明引用保存原值", "evidence_ids": [raw_id], "claims": [{"evidence_id": raw_id, "row": 0, "field_id": "f2", "value": raw["rows"][0][2]}]}], "author": {"kind": "program"}}
            receipt = call("save_report", {"request_id": table + "-report", "expected_revision": 0, "report": report})
            reports.append({"id": receipt["report_id"], "name": table, "unit": unit, "raw_id": raw_id})
            for data_id in report["evidence_ids"]:
                saved_hashes[data_id] = call("get_evidence", {"evidence_id": data_id})["content_sha256"]
        extra_filter = [{"type": "filter", "filters": [{"fid": "f0", "rule": {"type": "comparison", "op": "lt", "value": 0}}]}]
        empty_ref = query(sources["commerce"], [f"f{i}" for i in range(7)], "empty", extra_filter)
        empty_id, _ = save(empty_ref, "saved-empty")
        zero_ref = query(sources["commerce"], [], "zero", extra_filter, [{"op": "aggregate", "groupBy": [], "measures": [{"field": "*", "agg": "count", "asFieldKey": "zero"}]}])
        zero_id, _ = save(zero_ref, "saved-zero")
        def simple_report(name, blocks, ids):
            receipt = call("save_report", {"request_id": name, "expected_revision": 0, "report": {"title": name, "context": {"revision": name, "purpose": "boundary", "observation": "historical"}, "evidence_ids": ids, "blocks": blocks, "findings": [], "author": {"kind": "program"}}})
            return {"id": receipt["report_id"], "name": name}
        empty_report = simple_report("empty-and-zero", [{"block_id": "empty", "kind": "line", "evidence_id": empty_id, "mapping": {"x": "f0", "y": "f2"}}, {"block_id": "zero", "kind": "pie", "evidence_id": zero_id, "mapping": {"category": "zero", "value": "zero"}}], [empty_id, zero_id])
        many_id, _ = save(query(sources["many"], ["f0", "f1"], "many"), "saved-many")
        many_report = simple_report("pagination", [{"block_id": "many", "kind": "table", "evidence_id": many_id, "mapping": {}}], [many_id])
        call("get_artifact_image", {"report_id": reports[0]["id"], "revision": 1, "block_id": "bar"}, "bob", 404)
        call("get_report", {"report_id": reports[0]["id"]}, origin="https://unapproved.invalid", expected=403)
        # Product reading must remain independent of current source state and process lifetime.
        with sqlite3.connect(database) as db:
            for table in sources:
                db.execute(f'DROP TABLE "{table}"')
        stop()
        start()
        with connection.open(base + "/artifacts/") as response:
            assert reports[0]["id"] not in response.read().decode()
        private = fixture / "browser-private.json"
        private.write_text(json.dumps({"base": base, "token": tokens["alice"], "other_token": tokens["bob"], "reports": reports, "empty": empty_report, "many": many_report}))
        private.chmod(0o600)
        script = "export_browser.mjs" if export_mode else "browser.mjs"
        subprocess.run([node, str(Path(__file__).with_name(script)), str(private), str(evidence)], check=True, timeout=180 if export_mode else 120)
        if not export_mode:
            subprocess.run([node, str(Path(__file__).with_name('apps_browser.mjs')), str(private), str(evidence)], check=True, timeout=90)
        for data_id, digest in saved_hashes.items():
            assert call("get_evidence", {"evidence_id": data_id})["content_sha256"] == digest
        if export_mode:
            result = json.loads((evidence / "exports.json").read_text())
            operations = {request: call("get_artifact_operation", {"request_id": request}) for request in result["requests"]}
            stop()
            start()
            for request, operation in operations.items():
                assert call("get_artifact_operation", {"request_id": request}) == operation
                page = call("read_artifact_export", {"operation_id": operation["operation_id"], "limit": 16})
                assert page["content_sha256"] == operation["content_sha256"]
                call("read_artifact_export", {"operation_id": operation["operation_id"]}, "bob", 404)
            result.update(source_tables_removed=True, restarted=True, completed_download_restart=True,
                evidence_hashes_unchanged=True)
            (evidence / "result.json").write_text(json.dumps(result, indent=2))
            print("PASS actual framework, immutable edits, cancelled worker, authenticated downloads and offline Markdown/PDF")
            return
        for report in reports:
            for kind in ["line", "bar", "pie", "histogram", "stack", "scatter", "box", "heatmap"]:
                image = call("get_artifact_image", {"report_id": report["id"], "revision": 1, "block_id": kind})
                assert hashlib.sha256(image["svg"].encode()).hexdigest() == image["content_sha256"]
                assert "<svg" in image["svg"] and "<script" not in image["svg"]
                (evidence / (report["name"] + "-" + kind + ".svg")).write_text(image["svg"])
        selection = json.loads((evidence / "browser.json").read_text())["selection_id"]
        read_before = call("get_selection", {"selection_id": selection})
        stop()
        start()
        assert call("get_selection", {"selection_id": selection}) == read_before
        call("get_selection", {"selection_id": selection}, "bob", 404)
        (evidence / "result.json").write_text(json.dumps({"status": "passed", "reports": 3, "charts": 24,
            "source_tables_removed": True, "restarted": True, "evidence_hashes_unchanged": True, "selection_restart_read": True}, indent=2))
        print("PASS actual framework, 3 generic datasets / 24 charts, saved sources removed, browser events and durable selections")
    finally:
        stop()
        log.close()


if __name__ == "__main__":
    main()
