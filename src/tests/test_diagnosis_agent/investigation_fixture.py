"""Real three-source business fixture; no external database or paid calls in setup."""

import json
import os
import sqlite3
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "src/tests/test_diagnosis_workspace"))
from fixture import Fixture, private_json


class InvestigationFixture(Fixture):
    def setup(self):
        self.evidence.mkdir(parents=True, exist_ok=True)
        self.database = self.root / "business.db"
        with sqlite3.connect(self.database) as db:
            db.executescript("""
                CREATE TABLE sales(sale_id INTEGER,customer_id INTEGER,day TEXT,amount REAL);
                INSERT INTO sales VALUES(1,10,'2026-12-01',100),(2,20,'2026-12-01',12),
                    (3,10,'2026-12-02',40),(4,20,'2026-12-02',11),(5,99,'2026-12-02',NULL);
                CREATE TABLE customers(customer_id INTEGER,region_id INTEGER);
                INSERT INTO customers VALUES(10,1),(20,2);
                CREATE TABLE regions(region_id INTEGER,label TEXT,promotion_on INTEGER);
                INSERT INTO regions VALUES(1,'east',0),(2,'west',0);
                CREATE TABLE private_margin(secret TEXT);
                INSERT INTO private_margin VALUES('not-authorized');
            """)
        grants = [
            {
                "locator": {
                    "kind": "database_table",
                    "type": "sqlite",
                    "name": "business",
                    "schema": "main",
                    "table": table,
                },
                "operations": ["query"],
            }
            for table in ("sales", "customers", "regions")
        ]
        private_json(
            self.root / "policy.json",
            {
                "subjects": [
                    {
                        "principal": name,
                        "token_env": "WORKSPACE_" + name.upper(),
                        "sources": grants if name == "alice" else [],
                    }
                    for name in ("alice", "bob")
                ]
            },
        )
        private_json(
            self.root / "artifacts.json",
            {
                "state_path": str(self.root / "artifacts.db"),
                "contract_file": str(
                    ROOT / "config/diagnosis-artifacts/api.schema.json"
                ),
                "web_root": str(self.output / "artifacts"),
                "subjects": [
                    {"principal": name, "permissions": ["read", "write"]}
                    for name in ("alice", "bob")
                ],
            },
        )
        self.start_role(
            "data",
            [
                self.plugin("config_channel", f"db_path={self.root}/config.db"),
                self.plugin(
                    "database", f"type=sqlite;name=business;path={self.database}"
                ),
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

    def call(self, name, arguments=None, principal="alice"):
        status, result = self.request(
            "/data-access/call",
            {"name": name, "arguments": arguments or {}},
            self.tokens[principal],
            "data",
        )
        assert status == 200, (name, result)
        return result

    def agent(self, path, body=None):
        status, result = self.request(path, body, self.tokens["agent"], "agent")
        assert status in (200, 202), result
        return result

    def wait(self, sid):
        deadline = time.monotonic() + 190
        while time.monotonic() < deadline:
            session = self.agent("/sessions/" + sid)
            if session["state"] not in {"queued", "running", "pausing", "cancelling"}:
                return session
            time.sleep(0.02)
        raise AssertionError("investigation did not finish within its budget")

    def start_agent(self, *, models=None, installed_site=None):
        config = json.loads(
            (ROOT / "config/diagnosis-agent/service.example.json").read_text()
        )
        model_data = (
            models.frozen_data()
            if models
            else json.loads((ROOT / "config/diagnosis-skills/models.json").read_text())
        )
        if models:
            model_data["codex"]["api_key_ref"] = "env:FLOWSQL_TEST_INVESTIGATION_KEY"
        private_json(self.root / "models.json", model_data)
        config.update(
            port=self.ports["agent"],
            upstream_url=self.url("data"),
            models=str(self.root / "models.json"),
            state_path=str(self.root / "agent.sqlite"),
            bindings=[
                {
                    "principal": "alice",
                    "token_env": "WORKSPACE_AGENT",
                    "upstream_token_env": "WORKSPACE_ALICE",
                }
            ],
        )
        private_json(self.root / "agent.json", config)
        environment = dict(
            self.environment,
            WORKSPACE_AGENT=self.tokens["agent"],
            FLOWSQL_MODEL_API_KEY="deterministic-model-no-paid-request",
            PYTHONPATH=os.pathsep.join(
                [str(ROOT / "src/diagnosis_agent"), str(ROOT / "tools")]
            ),
        )
        log = (self.evidence / "agent.log").open("a")
        if models:
            assert installed_site is not None
            environment.pop("PYTHONPATH", None)
            environment.pop("FLOWSQL_MODEL_API_KEY", None)
            environment["FLOWSQL_TEST_INVESTIGATION_KEY"] = models.secret()
            command = [
                os.environ.get("FLOWSQL_TEST_AGENT_PYTHON", sys.executable),
                "-I",
                "-c",
                "import sys;sys.path.insert(0,"
                + repr(str(installed_site))
                + ");from flowsql_diagnosis_agent.server import main;main()",
                "--config",
                str(self.root / "agent.json"),
            ]
        else:
            command = [
                os.environ.get("FLOWSQL_TEST_AGENT_PYTHON", sys.executable),
                str(Path(__file__).with_name("test_investigation.py")),
                "--agent",
                str(self.root / "agent.json"),
            ]
        process = subprocess.Popen(
            command,
            cwd=self.root,
            env=environment,
            stdout=log,
            stderr=log,
            start_new_session=True,
        )
        self.processes.append((process, log))
        deadline = time.monotonic() + 15
        while process.poll() is None and time.monotonic() < deadline:
            try:
                if self.request("/health", base="agent")[0] == 200:
                    return process
            except OSError:
                time.sleep(0.05)
        raise AssertionError("investigation Agent failed to start; inspect agent.log")

    def baseline(self):
        with sqlite3.connect(self.database) as db:
            return {
                "joined": db.execute(
                    "SELECT s.sale_id,s.customer_id,s.day,s.amount,c.region_id,r.label,r.promotion_on "
                    "FROM sales s LEFT JOIN customers c ON s.customer_id=c.customer_id "
                    "LEFT JOIN regions r ON c.region_id=r.region_id ORDER BY s.sale_id"
                ).fetchall(),
                "daily": db.execute(
                    "SELECT day,SUM(amount),COUNT(sale_id) FROM sales GROUP BY day ORDER BY day"
                ).fetchall(),
            }
