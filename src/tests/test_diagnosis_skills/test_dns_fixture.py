"""Canonical F1 packets -> real NPM -> controlled queries -> fixed F3 expectations."""

import hashlib
import json
import os
import secrets
import struct
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools"))
sys.path.insert(0, str(ROOT / "src/tests/test_data_access"))
import diagnosis_skills as skills
import test_access_analysis as pipeline


def captures(root):
    pipeline.write_dns_capture(root / "pcap")
    content = (root / "pcap").read_bytes()
    scaled = bytearray(content[:24])
    offset = 24
    while offset < len(content):
        seconds, micros, size, wire = struct.unpack_from("<IIII", content, offset)
        offset += 16
        timestamp = (seconds * 1000000 + micros) * 10
        seconds, micros = divmod(timestamp, 1000000)
        scaled.extend(struct.pack("<IIII", seconds, micros, size, wire))
        scaled.extend(content[offset : offset + size])
        offset += size
    # The provider detects the actual capture format, independently of channel name.
    (root / "pcapng").write_bytes(scaled)
    (root / "slow").write_bytes(content)
    return {
        name: hashlib.sha256((root / file).read_bytes()).hexdigest()
        for name, file in (
            ("normal", "pcap"),
            ("elevated", "pcapng"),
            ("repeat", "slow"),
        )
    }


def compare(fields, name, op, value):
    return {
        "fid": fields[name],
        "rule": {"type": "comparison", "op": op, "value": value},
    }


def measure(access, reference, run, choice, required):
    description = access.call("describe_source", {"source_ref": reference})
    fields = {
        field["name"]: field["field_id"]
        for field in description["description"]["fields"]
    }
    filters = [compare(fields, "__npm_run_id", "eq", run)]
    if choice["dns_ids"]:
        filters.append(
            {
                "op": "or",
                "filters": [
                    compare(fields, "dns_id", "eq", i) for i in choice["dns_ids"]
                ],
            }
        )

    def query(extra, shape):
        return access.query(
            reference,
            [{"type": "filter", "filters": filters + extra}, pipeline.view(shape)],
        )["decoded"]

    count = {"field": "*", "agg": "count", "asFieldKey": "n"}

    def aggregate(extra=(), group=(), measures=None):
        return query(
            list(extra),
            {
                "op": "aggregate",
                "groupBy": list(group),
                "measures": measures or [count],
            },
        )

    total = aggregate(
        measures=[
            count,
            {"field": fields["query_retries"], "agg": "sum", "asFieldKey": "retries"},
        ]
    )[0]
    metrics = {"event_count": total["n"], "retry_count": total["retries"]}
    outcomes = {
        "matched",
        "query_only",
        "response_only",
        "truncated_response",
        "unsupported_message",
    }
    if required & outcomes:
        outcome = {r["outcome"]: r["n"] for r in aggregate(group=[fields["outcome"]])}
        metrics.update({name: outcome.get(name, 0) for name in outcomes})
    if any(name.startswith("rcode_") for name in required):
        rcodes = {
            r["response_rcode"]: r["n"]
            for r in aggregate(group=[fields["response_rcode"]])
        }
        metrics.update(
            rcode_unknown=rcodes.get(None, 0),
            rcode_zero=rcodes.get(0, 0),
            rcode_nonzero=sum(n for code, n in rcodes.items() if code not in (None, 0)),
        )
    matched = [compare(fields, "outcome", "eq", "matched")]
    valid = matched + [
        {"fid": fields["latency_ns"], "rule": {"type": "is not null"}},
        compare(fields, "response_tc", "eq", 0),
    ]
    if "valid_count" in required or any(
        name.startswith("latency_") for name in required
    ):
        actual = aggregate(
            extra=valid,
            measures=[count]
            + [
                {"field": fields["latency_ns"], "agg": op, "asFieldKey": op}
                for op in ("mean", "min", "max")
            ],
        )[0]
        metrics["valid_count"] = actual["n"]
        for name in ("mean", "min", "max"):
            metrics["latency_" + name + "_ns"] = actual[name]
    if "matched_invalid_latency" in required:
        metrics["matched_invalid_latency"] = aggregate(
            extra=matched + [{"fid": fields["latency_ns"], "rule": {"type": "is null"}}]
        )[0]["n"]
    trace = {}
    if not choice["dns_ids"]:
        rows = query(
            [],
            {
                "op": "raw",
                "fields": [fields["entity_instance_id"], fields["__npm_run_id"]],
            },
        )
        assert all(row["__npm_run_id"] == run for row in rows)
        identities = [row["entity_instance_id"] for row in rows]
        assert len(identities) == len(set(identities)) == 8
        trace["entity_ids"] = sorted(identities)
        if choice["run"] == "normal" and choice["view"] == "final":
            trace["distribution"] = aggregate(extra=valid, group=[fields["latency_ns"]])
            trace["time_histogram"] = query(
                [], {"op": "histogram", "field": fields["query_at_ns"], "bins": 2}
            )
    return metrics, trace


def main():
    config = skills.load_contract(ROOT)
    resources = list((ROOT / config["package"]).rglob("*.md")) + list(
        (ROOT / "config/diagnosis-skills").glob("*.json")
    )
    resource_hashes = {
        str(p.relative_to(ROOT)): hashlib.sha256(p.read_bytes()).hexdigest()
        for p in resources
    }
    requirements = {}
    for case in config["cases"]:
        for scope, choice in case["scopes"].items():
            requirements.setdefault(json.dumps(choice, sort_keys=True), set()).update(
                case["expected"][scope]
            )
    executable = Path(sys.argv[1]).resolve()
    evidence = (
        ROOT
        / "evidence/diagnosis-skills/t1"
        / os.environ.get("FLOWSQL_TEST_RUN_ID", secrets.token_hex(6))
    )
    evidence.mkdir(parents=True, exist_ok=True)
    pipeline.EVIDENCE = evidence
    tokens = {name: secrets.token_urlsafe(32) for name in ("alice", "bob")}
    environment = dict(
        os.environ, ACCESS_ALICE_TOKEN=tokens["alice"], ACCESS_BOB_TOKEN=tokens["bob"]
    )
    with tempfile.TemporaryDirectory(prefix="flowsql-diagnosis-fixture-") as temporary:
        root = Path(temporary)
        for directory in ("frames", "uploads"):
            (root / directory).mkdir()
        hashes = captures(root)
        assert hashes["normal"] == hashes["repeat"] != hashes["elevated"]
        policy = pipeline.policy()
        # Only DNS preparation is in this fixture's execution scope.
        for subject in policy["subjects"]:
            subject["analyses"] = [
                a for a in subject["analyses"] if a["name"].startswith("dns_")
            ]
        (root / "policy.json").write_text(json.dumps(policy))
        host = pipeline.Host(executable, root, environment)
        access = pipeline.Access(host, tokens)
        manifests, runs, traces = {}, {}, {}
        try:
            assert pipeline.publish_labels(host.control) == "config.npm-labels@1"
            for name, profile in (
                ("normal", "dns_pcap"),
                ("elevated", "dns_pcapng"),
                ("repeat", "dns_slow"),
            ):
                arguments = pipeline.prepare(access, profile)
                assert access.call("preflight_analysis", arguments)["available"]
                operation = access.call(
                    "submit_analysis", dict(arguments, request_id="fixture-" + name)
                )
                state = access.wait(operation["operation_id"])
                manifest = access.read(state["result_ref"])["basis"]
                manifests[name] = manifest
                runs[name] = manifest["managed_result"]["run_id"]
            assert len(set(runs.values())) == 3
            observations = {}
            cache = {}
            for case in config["cases"]:
                measured = {}
                for scope, choice in case["scopes"].items():
                    key = json.dumps(choice, sort_keys=True)
                    if key not in cache:
                        relation = next(
                            r
                            for r in manifests[choice["run"]]["derived_sources"]
                            if r["locator"]["table"].endswith(
                                f"dns_transaction_ipv{choice['family']}_{choice['view']}"
                            )
                        )
                        metrics, trace = measure(
                            access,
                            relation["source_ref"],
                            runs[choice["run"]],
                            choice,
                            requirements[key],
                        )
                        cache[key] = metrics
                        traces[key] = trace
                    measured[scope] = cache[key]
                skills.check_observations(case, measured)
                observations[case["case_id"]] = measured
            # Explicitly prove the shared minimum distribution/time-bucket capability.
            for family in (4, 6):
                choice = {
                    "run": "normal",
                    "view": "final",
                    "family": family,
                    "dns_ids": [],
                }
                actual = traces[json.dumps(choice, sort_keys=True)]
                assert actual["distribution"] == [{"latency_ns": 10000000, "n": 2}]
                assert [r["bin_count"] for r in actual["time_histogram"]] == [3, 4]
                assert [r["bin_lower"] for r in actual["time_histogram"]] == [
                    family * 1000000000,
                    family * 1000000000 + 56500000,
                ]
                assert [r["bin_upper"] for r in actual["time_histogram"]] == [
                    family * 1000000000 + 56500000,
                    family * 1000000000 + 113000000,
                ]
            views = [
                traces[
                    json.dumps(
                        {"run": "normal", "view": view, "family": 4, "dns_ids": []},
                        sort_keys=True,
                    )
                ]["entity_ids"]
                for view in ("final", "latest", "history")
            ]
            assert views[0] == views[1] == views[2]
            assert resource_hashes == {
                str(p.relative_to(ROOT)): hashlib.sha256(p.read_bytes()).hexdigest()
                for p in resources
            }
            payload = {
                "resource_sha256": resource_hashes,
                "fixture_sha256": hashes,
                "run_ids": runs,
                "package": skills.package_manifest(ROOT, config),
                "observations": observations,
                "distributions": traces,
                "fixture_assertions_passed": True,
                "model_acceptance_complete": False,
            }
            (evidence / "fixture.json").write_text(
                json.dumps(payload, ensure_ascii=False, indent=2)
            )
            print(
                "7 fixture cases passed via actual F1 queries; model/host acceptance not run"
            )
        finally:
            host.stop()


if __name__ == "__main__":
    main()
