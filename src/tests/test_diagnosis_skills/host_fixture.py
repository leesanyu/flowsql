"""Owned DNS, F1/F2 and independently installed MCP for actual host tests."""

from __future__ import annotations

import json
import os
import secrets
import signal
import subprocess
import sys
import tempfile
import time
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "src/tests/test_data_access"))
import test_access_analysis as pipeline
from test_dns_fixture import captures


def private_json(path, value):
    fd = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
    with os.fdopen(fd, "w") as output:
        json.dump(value, output, ensure_ascii=False)


def stop(process):
    if process is not None and process.poll() is None:
        os.killpg(process.pid, signal.SIGTERM)
        try:
            process.wait(timeout=8)
        except subprocess.TimeoutExpired:
            os.killpg(process.pid, signal.SIGKILL)
            process.wait(timeout=3)


class InvestigationFixture:
    def __init__(self, executable, evidence, *, capture_qname=None):
        self.root = Path(tempfile.mkdtemp(prefix="flowsql-diagnosis-host-"))
        self.evidence = evidence
        evidence.mkdir(parents=True, exist_ok=True)
        self.host = self.adapter = self.log = None
        self.tokens = {name: secrets.token_urlsafe(32) for name in ("alice", "bob")}
        self.mcp_tokens = {name: secrets.token_urlsafe(32) for name in ("alice", "bob")}
        self.environment = dict(os.environ)
        self.environment.pop("PYTHONPATH", None)
        for name in self.tokens:
            self.environment["ACCESS_" + name.upper() + "_TOKEN"] = self.tokens[name]
            self.environment["MCP_" + name.upper() + "_TOKEN"] = self.mcp_tokens[name]
        self.executable = executable
        self.capture_qname = capture_qname

    def __enter__(self):
        try:
            self.start()
            return self
        except BaseException:
            self.close()
            raise

    def start(self):
        root = self.root
        for directory in ("frames", "uploads"):
            (root / directory).mkdir()
        if self.capture_qname is None:
            self.capture_hashes = captures(root)
        else:
            generator = sys.modules[pipeline.write_dns_capture.__module__]
            original = generator.dns
            wire = (
                b"".join(
                    bytes([len(label)]) + label.encode("ascii")
                    for label in self.capture_qname.split(".")
                )
                + b"\0"
            )
            generator.dns = lambda identifier, flags=0: (
                original(identifier, flags)[:12]
                + wire
                + original(identifier, flags)[-4:]
            )
            try:
                self.capture_hashes = captures(root)
            finally:
                generator.dns = original
        policy = pipeline.policy()
        for subject in policy["subjects"]:
            subject["analyses"] = [
                a for a in subject["analyses"] if a["name"].startswith("dns_")
            ]
            subject["sources"] = [
                s
                for s in subject["sources"]
                if s["locator"]["kind"] in ("block_stream", "config")
            ]
        private_json(root / "policy.json", policy)
        chromium = os.environ.get("FLOWSQL_TEST_CHROMIUM")
        if not chromium:
            installed = sorted(
                (Path.home() / ".cache/ms-playwright").glob(
                    "chromium_headless_shell-*/chrome-headless-shell-linux64/chrome-headless-shell"
                )
            )
            if installed:
                chromium = str(installed[-1])
        if not chromium or not Path(chromium).is_file():
            raise RuntimeError(
                "native Chromium required for actual PDF and page acceptance"
            )
        private_json(
            root / "artifacts.json",
            {
                "state_path": str(root / "artifacts.db"),
                "contract_file": str(
                    ROOT / "config/diagnosis-artifacts/api.schema.json"
                ),
                "subjects": [
                    {"principal": name, "permissions": ["read", "write"]}
                    for name in self.tokens
                ],
                "chromium_executable": chromium,
            },
        )
        artifact_contract = json.loads(
            (ROOT / "config/diagnosis-artifacts/api.schema.json").read_text()
        )
        for tool in artifact_contract["tools"]:
            for schema in ("inputSchema", "outputSchema"):
                tool[schema]["definitions"] = artifact_contract["definitions"]
            pipeline.SCHEMAS[tool["name"]] = tool
        pipeline.EVIDENCE = self.evidence
        self.host = pipeline.Host(self.executable, root, self.environment)
        self.access = pipeline.Access(self.host, self.tokens)
        self.base = f"http://127.0.0.1:{self.host.port}"
        assert pipeline.publish_labels(self.host.control) == "config.npm-labels@1"
        self.mcp_url = f"http://127.0.0.1:{pipeline.port()}/mcp"
        private_json(
            root / "mcp.json",
            {
                "host": "127.0.0.1",
                "port": int(self.mcp_url.split(":")[-1].split("/")[0]),
                "public_url": self.mcp_url,
                "upstream_url": self.base,
                "bindings": [
                    {
                        "principal": name,
                        "token_env": "MCP_" + name.upper() + "_TOKEN",
                        "upstream_token_env": "ACCESS_" + name.upper() + "_TOKEN",
                    }
                    for name in self.tokens
                ],
            },
        )
        python = os.environ.get("FLOWSQL_TEST_MCP_PYTHON", sys.executable)
        probe = subprocess.run(
            [python, "-c", "import flowsql_mcp; print(flowsql_mcp.__file__)"],
            cwd="/tmp",
            env=self.environment,
            capture_output=True,
            text=True,
            timeout=5,
            check=False,
        )
        if probe.returncode or str(ROOT) in probe.stdout:
            raise RuntimeError("an independently installed flowsql-mcp is required")
        self.log = (root / "mcp-private.log").open("w")
        self.adapter = subprocess.Popen(
            [python, "-m", "flowsql_mcp", "--config", str(root / "mcp.json")],
            cwd=root,
            env=self.environment,
            stdout=self.log,
            stderr=self.log,
            start_new_session=True,
        )
        opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
        deadline = time.monotonic() + 10
        while time.monotonic() < deadline and self.adapter.poll() is None:
            try:
                with opener.open(
                    self.mcp_url.removesuffix("/mcp") + "/ready", timeout=1
                ) as response:
                    if response.status == 200:
                        return
            except OSError:
                time.sleep(0.05)
        raise RuntimeError("installed MCP did not become ready")

    def analyze(self, name="dns_pcap"):
        arguments = pipeline.prepare(self.access, name)
        assert self.access.call("preflight_analysis", arguments)["available"]
        operation = self.access.call(
            "submit_analysis", dict(arguments, request_id="host-" + name)
        )
        state = self.access.wait(operation["operation_id"])
        return self.access.read(state["result_ref"])["basis"]

    def close(self):
        stop(self.adapter)
        if self.log is not None:
            self.log.close()
        if self.host is not None:
            self.host.stop()

    def __exit__(self, *_):
        self.close()
