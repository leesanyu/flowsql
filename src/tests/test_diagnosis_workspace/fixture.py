"""Isolated native framework/F1/F2/exploration/workspace, no external services."""

import json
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


def port():
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]


def private_json(path, value):
    descriptor = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
    with os.fdopen(descriptor, "w") as stream:
        json.dump(value, stream, ensure_ascii=False)


class Fixture:
    def __init__(self, output, evidence, static_dir=None, *, workspace_auth=True):
        self.output, self.evidence = output, evidence
        self.static_dir = static_dir or output / "diagnosis"
        self.root = Path(tempfile.mkdtemp(prefix="flowsql-workspace-"))
        self.processes = []
        self.workspace_auth = workspace_auth
        self.tokens = {
            name: secrets.token_urlsafe(32)
            for name in ("alice", "bob", "agent", "agent_bob")
        }
        self.login_secrets = {
            name: secrets.token_urlsafe(32) for name in ("alice", "bob")
        }
        self.environment = dict(
            os.environ,
            LD_LIBRARY_PATH=str(output),
            WORKSPACE_ALICE=self.tokens["alice"],
            WORKSPACE_BOB=self.tokens["bob"],
            WORKSPACE_AGENT=self.tokens["agent"],
            WORKSPACE_AGENT_BOB=self.tokens["agent_bob"],
            WORKSPACE_LOGIN_ALICE=self.login_secrets["alice"],
            WORKSPACE_LOGIN_BOB=self.login_secrets["bob"],
        )
        self.ports = {
            name: port()
            for name in ("data", "visualization", "workspace", "web", "agent")
        }
        self.opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))

    def url(self, name):
        return f"http://127.0.0.1:{self.ports[name]}"

    def request(self, path, body=None, token=None, base="workspace"):
        headers = {"Content-Type": "application/json"}
        if token:
            headers["Authorization"] = "Bearer " + token
        request = urllib.request.Request(
            self.url(base) + path,
            None if body is None else json.dumps(body).encode(),
            headers,
        )
        try:
            response = self.opener.open(request, timeout=45)
        except urllib.error.HTTPError as failure:
            response = failure
        with response:
            data = response.read()
            return response.status, json.loads(data) if "json" in response.headers.get(
                "Content-Type", ""
            ) else data

    def start_role(self, name, plugins, option, endpoint):
        config = self.root / (name + "-deploy.json")
        private_json(
            config, {"services": [{"name": name, "option": option, "plugins": plugins}]}
        )
        log = (self.evidence / (name + ".log")).open("a")
        process = subprocess.Popen(
            [str(self.output / "flowsql"), "--config", str(config)],
            cwd=self.root,
            env=self.environment,
            stdout=log,
            stderr=log,
            start_new_session=True,
        )
        self.processes.append((process, log))
        deadline = time.monotonic() + 25
        while process.poll() is None and time.monotonic() < deadline:
            try:
                with self.opener.open(self.url(name) + endpoint, timeout=1) as response:
                    if response.status == 200:
                        return process
            except OSError:
                time.sleep(0.1)
        raise AssertionError(f"{name} did not start; inspect {name}.log")

    def plugin(self, name, option=None):
        result = {"name": str(self.output / ("libflowsql_" + name + ".so"))}
        if option is not None:
            result["option"] = option
        return result

    def __enter__(self):
        try:
            self.setup()
            return self
        except BaseException:
            self.__exit__(None, None, None)
            raise

    def setup(self):
        self.evidence.mkdir(parents=True, exist_ok=True)
        database = self.root / "dns.db"
        with sqlite3.connect(database) as db:
            db.execute(
                "CREATE TABLE dns_rows(__npm_run_id TEXT,dns_id INTEGER,outcome TEXT,latency_ns INTEGER)"
            )
            db.executemany(
                "INSERT INTO dns_rows VALUES(?,?,?,?)",
                [
                    ("run-a", 1, "complete", 10),
                    ("run-a", 2, "complete", 20),
                    ("run-b", 1, "query_only", None),
                ],
            )
            db.execute(
                "CREATE VIEW dns_transaction_ipv4_final AS SELECT * FROM dns_rows"
            )
        policy = {
            "subjects": [
                {
                    "principal": name,
                    "token_env": "WORKSPACE_" + name.upper(),
                    "sources": [
                        {
                            "locator": {
                                "kind": "database_table",
                                "type": "sqlite",
                                "name": "dns",
                                "schema": "main",
                                "table": "dns_transaction_ipv4_final",
                            },
                            "operations": ["query"],
                        }
                    ]
                    if name == "alice"
                    else [],
                }
                for name in ("alice", "bob")
            ]
        }
        private_json(self.root / "policy.json", policy)
        chromium = os.environ.get("FLOWSQL_TEST_CHROMIUM") or str(
            max(
                (Path.home() / ".cache/ms-playwright").glob(
                    "chromium_headless_shell-*/chrome-headless-shell-linux64/chrome-headless-shell"
                )
            )
        )
        private_json(
            self.root / "artifacts.json",
            {
                "state_path": str(self.root / "artifacts.db"),
                "contract_file": str(
                    ROOT / "config/diagnosis-artifacts/api.schema.json"
                ),
                "web_root": str(self.output / "artifacts"),
                "chromium_executable": chromium,
                "subjects": [
                    {"principal": name, "permissions": ["read", "write"]}
                    for name in ("alice", "bob")
                ],
            },
        )
        database_plugin = self.plugin(
            "database", f"type=sqlite;name=dns;path={database}"
        )
        self.start_role(
            "data",
            [
                self.plugin("config_channel", f"db_path={self.root}/config.db"),
                database_plugin,
                self.plugin("data_access"),
                self.plugin(
                    "diagnosis_artifacts",
                    "config_file=" + str(self.root / "artifacts.json"),
                ),
            ],
            json.dumps(
                {
                    "host": "127.0.0.1",
                    "port": self.ports["data"],
                    "policy_file": str(self.root / "policy.json"),
                    "state_path": str(self.root / "access.db"),
                    "contract_file": str(
                        ROOT / "config/agent-data-access/api.schema.json"
                    ),
                }
            ),
            "/artifacts/",
        )
        self.start_role(
            "visualization",
            [database_plugin, self.plugin("visualization")],
            json.dumps(
                {
                    "port": self.ports["visualization"],
                    "static_dir": str(self.output / "exploration"),
                }
            ),
            "/exploration/",
        )
        self.start_workbench()

    def start_workbench(self):
        if self.workspace_auth:
            private_json(
                self.root / "workspace-auth.json",
                {
                    "origins": [self.url("workspace"), self.url("web")],
                    "secure_cookie": False,
                    "ttl_seconds": 3600,
                    "bindings": [
                        {
                            "principal": name,
                            "display_name": name.title(),
                            "login_secret_env": "WORKSPACE_LOGIN_" + name.upper(),
                            "data_token_env": "WORKSPACE_" + name.upper(),
                            "agent_token_env": "WORKSPACE_AGENT"
                            + ("_BOB" if name == "bob" else ""),
                        }
                        for name in ("alice", "bob")
                    ],
                },
            )
        self.start_role(
            "workspace",
            [self.plugin("diagnosis_workspace")],
            json.dumps(
                {
                    "port": self.ports["workspace"],
                    "static_dir": str(self.static_dir),
                    "data_url": self.url("data"),
                    "agent_url": self.url("agent"),
                    "exploration_url": self.url("visualization"),
                    "auth_file": str(self.root / "workspace-auth.json")
                    if self.workspace_auth
                    else "",
                }
            ),
            "/workspace/health",
        )
        self.start_role(
            "web",
            [self.plugin("web")],
            f"port={self.ports['web']};db_path={self.root}/web.db;upload_dir={self.root}/uploads;visualization_upstream={self.url('visualization')};workspace_upstream={self.url('workspace')}",
            "/api/version",
        )

    def start_agent(self):
        configuration = json.loads(
            (ROOT / "config/diagnosis-agent/service.example.json").read_text()
        )
        models = json.loads((ROOT / "config/diagnosis-skills/models.json").read_text())
        private_json(self.root / "models.json", models)
        configuration.update(
            port=self.ports["agent"],
            upstream_url=self.url("data"),
            models=str(self.root / "models.json"),
            state_path=str(self.root / "agent.sqlite"),
            bindings=[
                {
                    "principal": name,
                    "token_env": "WORKSPACE_AGENT" + ("_BOB" if name == "bob" else ""),
                    "upstream_token_env": "WORKSPACE_" + name.upper(),
                }
                for name in ("alice", "bob")
            ],
        )
        configuration["limits"]["events"] = 8
        private_json(self.root / "agent.json", configuration)
        environment = dict(
            self.environment,
            WORKSPACE_AGENT=self.tokens["agent"],
            FLOWSQL_MODEL_API_KEY="scripted-model-credential-never-used",
            PYTHONPATH=os.pathsep.join(
                [str(ROOT / "src/diagnosis_agent"), str(ROOT / "tools")]
            ),
        )
        log = (self.evidence / "agent.log").open("a")
        process = subprocess.Popen(
            [
                os.environ.get("FLOWSQL_TEST_AGENT_PYTHON", sys.executable),
                str(Path(__file__).with_name("agent_fixture.py")),
                str(self.root / "agent.json"),
            ],
            env=environment,
            stdout=log,
            stderr=log,
            start_new_session=True,
        )
        self.processes.append((process, log))
        deadline = time.monotonic() + 20
        while process.poll() is None and time.monotonic() < deadline:
            try:
                if self.request("/health", base="agent")[0] == 200:
                    return process
            except OSError:
                time.sleep(0.1)
        raise AssertionError("真实Agent进程启动失败，请查看agent.log")

    def __exit__(self, *_):
        for process, log in reversed(self.processes):
            if process.poll() is None:
                os.killpg(process.pid, signal.SIGTERM)
                try:
                    process.wait(timeout=12)
                except subprocess.TimeoutExpired:
                    os.killpg(process.pid, signal.SIGKILL)
                    process.wait(timeout=3)
            log.close()
        # Keep the private owned fixture for failure investigation; never put tokens in evidence.
