#!/usr/bin/env python3
# Copyright (C) 2026 LIHUO. All rights reserved.
# Licensed under the MIT License.
"""Local, persistent DNS demonstration using the production framework and Agent."""

from __future__ import annotations

import argparse
import base64
import fcntl
import getpass
import json
import os
import secrets
import shutil
import signal
import socket
import subprocess
import sys
import time
import urllib.error
import urllib.request
import uuid
from pathlib import Path

from diagnosis_models import ModelConfiguration, ModelError

ROOT = Path(__file__).resolve().parents[1]
OUTPUT = ROOT / "build/output"
TARGETS = [
    "flowsql",
    "flowsql_router",
    "flowsql_config_channel",
    "flowsql_builtin",
    "flowsql_catalog",
    "flowsql_binaddon",
    "flowsql_database",
    "flowsql_npi",
    "flowsql_pcapfile",
    "flowsql_flow_labeling",
    "flowsql_scheduler",
    "flowsql_data_access",
    "flowsql_diagnosis_artifacts",
    "flowsql_npm_basic",
    "diagnosis_agent_package",
    "flowsql_artifact_reader",
    "flowsql_visualization",
    "flowsql_diagnosis_workspace",
    "flowsql_web",
    "flowsql_frontend",
    "diagnosis_workspace_package",
]
PORTS = {
    "data": 18815,
    "agent": 18816,
    "admin": 18817,
    "workspace": 18818,
    "exploration": 18819,
    "web": 18820,
}
PROCESSES = ("framework", "agent", "exploration", "workspace", "web")
ACTIVE = {"queued", "running", "pausing", "cancelling"}


class DeploymentError(RuntimeError):
    pass


def write_json(path, data):
    descriptor = os.open(path, os.O_CREAT | os.O_TRUNC | os.O_WRONLY, 0o600)
    os.fchmod(descriptor, 0o600)
    with os.fdopen(descriptor, "w") as output:
        json.dump(data, output, ensure_ascii=False, indent=2)
        output.flush()
        os.fsync(output.fileno())


def read_json(path):
    return json.loads(path.read_text())


def process_identity(pid):
    try:
        fields = Path(f"/proc/{pid}/stat").read_text().rsplit(")", 1)[1].split()
    except FileNotFoundError:
        return None
    if fields[0] == "Z":
        return None
    return (
        Path("/proc/sys/kernel/random/boot_id").read_text().strip() + ":" + fields[19]
    )


def stop_owned(record):
    identity = process_identity(record["pid"])
    if identity is None:
        return
    if identity != record["identity"]:
        raise DeploymentError("PID已被其他进程使用，拒绝发送停止信号。")
    os.killpg(record["pid"], signal.SIGTERM)
    deadline = time.monotonic() + 50
    while time.monotonic() < deadline:
        if process_identity(record["pid"]) is None:
            return
        time.sleep(0.1)
    raise DeploymentError("服务未在50秒内退出；保留进程记录和数据，请查看日志。")


def check_ports(ports, timeout=0):
    if len(set(ports)) != len(ports):
        raise DeploymentError("各服务监听端口必须不同。")
    for port in ports:
        deadline = time.monotonic() + timeout
        while True:
            try:
                with socket.socket() as probe:
                    probe.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
                    probe.bind(("127.0.0.1", port))
                break
            except OSError:
                with socket.socket() as probe:
                    probe.settimeout(0.3)
                    listening = probe.connect_ex(("127.0.0.1", port)) == 0
                if listening or time.monotonic() >= deadline:
                    raise DeploymentError(
                        f"本地端口{port}已占用或仍未释放；不会停止占用者。首次部署可指定端口。"
                    ) from None
                print(f"等待上次服务的TCP连接释放端口{port}…", flush=True)
                time.sleep(2)


class NoRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, *_args, **_kwargs):
        return None


def request(url, data=None, token=None):
    headers = {"Content-Type": "application/json"}
    if token:
        headers["Authorization"] = "Bearer " + token
    message = urllib.request.Request(
        url,
        data=None if data is None else json.dumps(data).encode(),
        headers=headers,
    )
    opener = urllib.request.build_opener(urllib.request.ProxyHandler({}), NoRedirect())
    try:
        with opener.open(message, timeout=35) as response:
            return json.load(response)
    except urllib.error.HTTPError as error:
        # Never print a remote body, URL credentials or request headers.
        raise DeploymentError(f"HTTP {error.code}：请检查状态与私有日志。") from None
    except (OSError, ValueError):
        raise DeploymentError(
            "HTTP请求失败或响应无效；请检查服务状态与私有日志。"
        ) from None


class Manual:
    def __init__(self, home):
        self.home = home

    def config(self):
        path = self.home / "deployment.json"
        if not path.exists():
            raise DeploymentError("尚未部署，请先运行up。")
        return read_json(path)

    def environment(self):
        return dict(os.environ, **read_json(self.home / "credentials.json"))

    def endpoint(self, name):
        return "http://127.0.0.1:" + str(self.config()[name + "_port"])

    def agent(self, path, data=None):
        return request(
            self.endpoint("agent") + path,
            data,
            self.environment()["FLOWSQL_MANUAL_AGENT_TOKEN"],
        )

    def call(self, tool, arguments):
        return request(
            self.endpoint("data") + "/data-access/call",
            {"name": tool, "arguments": arguments},
            self.environment()["FLOWSQL_MANUAL_ACCESS_TOKEN"],
        )

    def admin(self, path, data):
        return request(self.endpoint("admin") + path, data)

    def run(self, command, log):
        with (self.home / log).open("a") as output:
            result = subprocess.run(
                command, cwd=ROOT, stdout=output, stderr=output, check=False
            )
        if result.returncode:
            raise DeploymentError(
                f"准备命令失败，退出码{result.returncode}；详见{self.home / log}"
            )

    def initialize(self, args):
        if (self.home / "deployment.json").exists():
            config = self.config()
            changed_path = any(
                supplied and str(Path(supplied).expanduser().resolve()) != config[key]
                for supplied, key in (
                    (args.models, "model_source"),
                    (args.pcap, "capture_source"),
                )
            )
            changed_port = any(
                getattr(args, name + "_port") is not None
                and getattr(args, name + "_port") != config[name + "_port"]
                for name in PORTS
            )
            if changed_path or changed_port:
                raise DeploymentError(
                    "现有目录复用已保存配置；更换模型/抓包/端口请使用新的--home目录。"
                )
            return config
        private_models = (
            Path(os.environ.get("XDG_CONFIG_HOME", str(Path.home() / ".config")))
            / "flowsql/gateway-models.json"
        )
        model_path = (
            Path(args.models)
            if args.models
            else (
                private_models
                if private_models.exists()
                else ROOT / "config/diagnosis-skills/models.json"
            )
        )
        selected = ModelConfiguration(model_path)
        try:
            key = selected.secret()
        except ModelError as error:
            reference = selected.data["codex"]["api_key_ref"]
            if (
                error.category != "config_missing"
                or not reference
                or not reference.startswith("env:")
            ):
                raise
            if not sys.stdin.isatty():
                raise DeploymentError(
                    "缺少模型Key；请先设置模型配置引用的环境变量，或使用--models选择已配置文件。"
                ) from None
            key = getpass.getpass("模型 API Key（隐藏输入）：")
        models = selected.frozen_data()
        if key is not None:
            secret_path = self.home / "model-api-key"
            with secret_path.open("w") as secret:
                secret.write(key)
            secret_path.chmod(0o600)
            models["codex"]["api_key_ref"] = "file:" + str(secret_path)
        write_json(self.home / "models.json", models)
        ModelConfiguration(self.home / "models.json").secret()
        source = Path(args.pcap or ROOT / "src/tests/data/packets/Dns.pcap").resolve()
        if not source.is_file() or not 24 <= source.stat().st_size <= 67108864:
            raise DeploymentError("抓包必须是24字节至64MiB的本地PCAP/PCAPNG文件。")
        shutil.copyfile(source, self.home / "dns.pcap")
        ports = {
            name + "_port": getattr(args, name + "_port") or port
            for name, port in PORTS.items()
        }
        check_ports(list(ports.values()))
        write_json(
            self.home / "credentials.json",
            {
                "FLOWSQL_MANUAL_AGENT_TOKEN": secrets.token_urlsafe(32),
                "FLOWSQL_MANUAL_ACCESS_TOKEN": secrets.token_urlsafe(32),
                "FLOWSQL_MANUAL_LOGIN_SECRET": secrets.token_urlsafe(32),
            },
        )
        write_json(
            self.home / "channels.json",
            {
                "channels": {
                    "database_channels": [
                        {
                            "type": "sqlite",
                            "name": "diagnosis_results",
                            "path": str(self.home / "results.db"),
                            "dataset_instance_id": str(uuid.uuid4()),
                        }
                    ]
                }
            },
        )
        config = dict(
            ports, model_source=str(selected.path), capture_source=str(source)
        )
        write_json(self.home / "deployment.json", config)
        return config

    def prepare_configs(self):
        source = {
            "kind": "block_stream",
            "type": "pcapfile",
            "name": "diagnosis_capture",
        }
        labels = "config.npm-labels@1"
        parameters = {
            "schema_version": 1,
            "core": {"labeling": labels},
            "dns": {"primary_label_ids": [1002]},
        }
        write_json(
            self.home / "policy.json",
            {
                "subjects": [
                    {
                        "principal": "analyst",
                        "token_env": "FLOWSQL_MANUAL_ACCESS_TOKEN",
                        "timeout_ms": 30000,
                        "max_rows": 1000,
                        "max_bytes": 8388608,
                        "sources": [
                            {"locator": source, "operations": ["analyze"]},
                            {
                                "locator": {"kind": "config", "reference": labels},
                                "operations": ["analyze"],
                            },
                        ],
                        "analyses": [
                            {
                                "name": "diagnosis_dns",
                                "operator": {"category": "npm", "name": "basic"},
                                "source": source,
                                "parameters": {
                                    "features": "basic,session,labeling,dns",
                                    "observing": "dns_transaction_ipv4",
                                    "parameters": json.dumps(
                                        parameters, separators=(",", ":")
                                    ),
                                },
                                "config_refs": [labels],
                                "max_input_bytes": 67108864,
                                "output": {
                                    "kind": "managed_database",
                                    "type": "sqlite",
                                    "name": "diagnosis_results",
                                },
                            }
                        ],
                    }
                ]
            },
        )
        artifacts = {
            "state_path": str(self.home / "artifacts.db"),
            "contract_file": str(ROOT / "config/diagnosis-artifacts/api.schema.json"),
            "web_root": str(OUTPUT / "artifacts"),
            "subjects": [{"principal": "analyst", "permissions": ["read", "write"]}],
        }
        chromium = (
            os.environ.get("FLOWSQL_CHROMIUM")
            or shutil.which("chromium")
            or shutil.which("chromium-browser")
        )
        if not chromium:
            installed = sorted(
                (Path.home() / ".cache/ms-playwright").glob(
                    "chromium_headless_shell-*/chrome-headless-shell-linux64/chrome-headless-shell"
                )
            )
            chromium = str(installed[-1]) if installed else None
        if chromium:
            artifacts["chromium_executable"] = chromium
        else:
            print(
                "未找到Chromium：在线报告与Markdown可用，PDF需另装Chromium和中文字体。"
            )
        write_json(self.home / "artifacts.json", artifacts)
        agent = read_json(ROOT / "config/diagnosis-agent/service.example.json")
        agent.update(
            port=self.config()["agent_port"],
            upstream_url=self.endpoint("data"),
            models=str(self.home / "models.json"),
            state_path=str(self.home / "agent.sqlite"),
            bindings=[
                {
                    "principal": "analyst",
                    "token_env": "FLOWSQL_MANUAL_AGENT_TOKEN",
                    "upstream_token_env": "FLOWSQL_MANUAL_ACCESS_TOKEN",
                }
            ],
        )
        write_json(self.home / "agent.json", agent)
        write_json(
            self.home / "workspace-auth.json",
            {
                "origins": [
                    f"http://{host}:{port}"
                    for host in ("127.0.0.1", "localhost")
                    for port in sorted(
                        {
                            self.config()["workspace_port"],
                            self.config()["web_port"],
                            8081,
                        }
                    )
                ],
                "secure_cookie": False,
                "ttl_seconds": 28800,
                "bindings": [
                    {
                        "principal": "analyst",
                        "display_name": "诊断分析员",
                        "login_secret_env": "FLOWSQL_MANUAL_LOGIN_SECRET",
                        "data_token_env": "FLOWSQL_MANUAL_ACCESS_TOKEN",
                        "agent_token_env": "FLOWSQL_MANUAL_AGENT_TOKEN",
                    }
                ],
            },
        )

    def framework_command(self):
        plugins = [
            ("config_channel", "db_path=" + str(self.home / "config.db")),
            ("builtin", ";"),
            (
                "catalog",
                f"data_dir={self.home}/frames;operator_db_path={self.home}/catalog.db",
            ),
            (
                "binaddon",
                f"operator_db_path={self.home}/catalog.db;upload_dir={self.home}/uploads",
            ),
            ("database", "config_file=" + str(self.home / "channels.json")),
            (
                "npi",
                json.dumps(
                    {"ldfile": str(ROOT / "src/plugins/npi/conf/protocols.yml")}
                ),
            ),
            ("pcapfile", "db_path=" + str(self.home / "pcap.db")),
            ("flow_labeling", "eal_memory_mib=512"),
            ("scheduler", ";"),
            ("diagnosis_artifacts", "config_file=" + str(self.home / "artifacts.json")),
            (
                "router",
                "host=127.0.0.1;gateway=;port=" + str(self.config()["admin_port"]),
            ),
        ]
        # The CLI splits plugin entries at commas. Keep the F1 JSON in its separate default-option argument.
        options = ",".join(
            "libflowsql_" + name + ".so:" + option for name, option in plugins
        )
        access = {
            "host": "127.0.0.1",
            "port": self.config()["data_port"],
            "policy_file": str(self.home / "policy.json"),
            "state_path": str(self.home / "access.db"),
            "contract_file": str(ROOT / "config/agent-data-access/api.schema.json"),
            "browser_origins": [self.endpoint("data")],
        }
        return [
            str(OUTPUT / "flowsql"),
            "--role",
            "diagnosis_manual",
            "--plugins",
            options + ",libflowsql_data_access.so",
            "--option",
            json.dumps(access),
        ]

    def gui_command(self, name):
        plugin = lambda module, option: {
            "name": str(OUTPUT / ("libflowsql_" + module + ".so")),
            "option": option,
        }
        if name == "exploration":
            option = json.dumps(
                {
                    "host": "127.0.0.1",
                    "port": self.config()["exploration_port"],
                    "static_dir": str(OUTPUT / "exploration"),
                }
            )
            plugins = [
                plugin("database", "config_file=" + str(self.home / "channels.json")),
                plugin("visualization", ""),
            ]
        elif name == "workspace":
            option = json.dumps(
                {
                    "host": "127.0.0.1",
                    "port": self.config()["workspace_port"],
                    "static_dir": str(OUTPUT / "diagnosis"),
                    "data_url": self.endpoint("data"),
                    "agent_url": self.endpoint("agent"),
                    "auth_file": str(self.home / "workspace-auth.json"),
                    "exploration_url": self.endpoint("exploration"),
                }
            )
            plugins = [plugin("diagnosis_workspace", "")]
        else:
            option = f"host=127.0.0.1;port={self.config()['web_port']};db_path={self.home}/web.db;upload_dir={self.home}/uploads;visualization_upstream={self.endpoint('exploration')};workspace_upstream={self.endpoint('workspace')}"
            plugins = [plugin("web", "")]
        path = self.home / (name + "-deployment.json")
        write_json(
            path,
            {
                "services": [
                    {"name": "diagnosis_" + name, "option": option, "plugins": plugins}
                ]
            },
        )
        return [str(OUTPUT / "flowsql"), "--config", str(path)]

    def start(self, name, command, records):
        with (self.home / (name + ".log")).open("a") as log:
            child = subprocess.Popen(
                command,
                cwd=self.home,
                env=self.environment(),
                stdin=subprocess.DEVNULL,
                stdout=log,
                stderr=log,
                start_new_session=True,
            )
        records[name] = {"pid": child.pid, "identity": process_identity(child.pid)}
        write_json(self.home / "processes.json", records)
        return child

    def wait_ready(self, child, probe, name):
        deadline = time.monotonic() + 25
        while child.poll() is None and time.monotonic() < deadline:
            try:
                probe()
                return
            except DeploymentError:
                time.sleep(0.2)
        raise DeploymentError(f"{name}启动失败；请查看{self.home / (name + '.log')}")

    def seed(self):
        domains = self.call("list_access_domains", {})["domains"]
        if (self.home / "context.json").exists():
            context = read_json(self.home / "context.json")
            if context["domain_id"] not in {d["domain_id"] for d in domains}:
                raise DeploymentError("当前凭证已无法访问部署的数据域。")
            return
        if len(domains) != 1:
            raise DeploymentError("隔离部署需要一个可用数据域，请检查接入策略。")
        # All setup operations are confined to this newly created private deployment.
        marker = self.home / "setup.json"
        setup = read_json(marker) if marker.exists() else {}
        if "plugin" not in setup:
            upload = self.home / "npm-upload.so"
            shutil.copyfile(OUTPUT / "libflowsql_npm_basic.so", upload)
            plugin = self.admin(
                "/operators/upload",
                {"type": "cpp", "filename": "npm.so", "tmp_path": str(upload)},
            )
            setup["plugin"] = plugin["plugin_id"]
            write_json(marker, setup)
        if not setup.get("activated"):
            self.admin(
                "/operators/activate", {"type": "cpp", "plugin_id": setup["plugin"]}
            )
            setup["activated"] = True
            write_json(marker, setup)
        if not setup.get("labels"):
            template = (
                (ROOT / "config/flow-labeling-template.yaml")
                .read_text()
                .split("  labels:\n", 1)[0]
            )
            content = (
                template
                + """  labels:
    - {id: 1002, priority: 2000, name: dns, display_name: DNS, description: Manual DNS sample}
  rules:
    - id: dns
      label_id: 1002
      direction: bidirectional
      matches:
        - {field: destination_port, min: 53, max: 53}
"""
            )
            self.admin(
                "/channels/config/publish",
                {
                    "name": "npm-labels",
                    "expected_current_revision": 0,
                    "format": "yaml",
                    "schema_id": "flowsql.io/flow-labeling",
                    "content_base64": base64.b64encode(content.encode()).decode(),
                },
            )
            setup["labels"] = True
            write_json(marker, setup)
        if not setup.get("capture"):
            self.admin(
                "/channels/stream/add",
                {
                    "type": "pcapfile",
                    "name": "diagnosis_capture",
                    "role": "source",
                    "options": {"path": str(self.home / "dns.pcap"), "format": "auto"},
                },
            )
            setup["capture"] = True
            write_json(marker, setup)
        operations = self.call("list_operations", {})["operations"]
        operation = next(
            p
            for p in operations
            if p["operation_ref"]["operation_id"] == "diagnosis_dns"
        )
        sources = self.call("list_sources", {"limit": 100})["sources"]
        source = next(s for s in sources if s["locator"] == operation["source"])
        arguments = {
            "source_ref": source["source_ref"],
            "operation_ref": operation["operation_ref"],
        }
        if not self.call("preflight_analysis", arguments)["available"]:
            raise DeploymentError("DNS分析预检失败；请核查框架日志和插件。")
        result = self.call(
            "submit_analysis", dict(arguments, request_id="manual-dns-initial-analysis")
        )
        deadline = time.monotonic() + 60
        while result["status"] in ACTIVE and time.monotonic() < deadline:
            time.sleep(0.1)
            result = self.call(
                "get_operation", {"request_id": "manual-dns-initial-analysis"}
            )
        if result["status"] != "completed":
            raise DeploymentError(
                "初始DNS分析未完成；保留原请求身份，请检查操作状态，未盲目重跑。"
            )
        write_json(
            self.home / "context.json",
            {"domain_id": domains[0]["domain_id"]},
        )

    def process_records(self):
        path = self.home / "processes.json"
        return read_json(path) if path.exists() else {}

    def require_stopped(self):
        if any(
            r["identity"] is not None and process_identity(r["pid"]) == r["identity"]
            for r in self.process_records().values()
        ):
            raise DeploymentError("本部署仍有服务运行；请先运行down，再构建或安装。")

    def build(self, args):
        self.require_stopped()
        print("构建所需服务和Agent包；日志：", self.home / "prepare.log", flush=True)
        self.run(["cmake", "-B", "build", "src"], "prepare.log")
        self.run(
            ["cmake", "--build", "build", "--target", *TARGETS, "-j", str(args.jobs)],
            "prepare.log",
        )
        print("构建完成；使用install安装Agent环境，使用up启动服务。")

    def check_runtime(self):
        for path in [
            OUTPUT / "flowsql",
            OUTPUT / "diagnosis/index.html",
            OUTPUT / "exploration/manifest.json",
            OUTPUT / "artifacts/index.html",
            OUTPUT / "static/index.html",
            *(
                OUTPUT / ("lib" + target + ".so")
                for target in TARGETS
                if target.startswith("flowsql_")
                and target not in {"flowsql_artifact_reader", "flowsql_frontend"}
            ),
        ]:
            if not path.is_file():
                raise DeploymentError(
                    "缺少运行产物：" + str(path) + "；请先运行build。"
                )
        python = self.home / "venv/bin/python"
        if not python.is_file():
            raise DeploymentError("缺少Agent Python环境；请先运行install。")
        with (self.home / "prepare.log").open("a") as log:
            result = subprocess.run(
                [str(python), "-I", "-c", "import flowsql_diagnosis_agent.server"],
                cwd=self.home,
                stdout=log,
                stderr=log,
                check=False,
            )
        if result.returncode:
            raise DeploymentError(
                "Agent Python环境不可用；请先运行install；详见"
                + str(self.home / "prepare.log")
            )
        return python

    def install(self):
        self.require_stopped()
        package = OUTPUT / "flowsql-diagnosis-agent.tar.gz"
        if not package.is_file():
            raise DeploymentError("缺少Agent安装包；请先运行build。")
        pip = shutil.which("pip") or shutil.which("pip3")
        if not pip:
            raise DeploymentError("需要支持--python参数的pip，请先安装Python pip。")
        print("安装独立Python环境；日志：", self.home / "prepare.log", flush=True)
        python = self.home / "venv/bin/python"
        if not python.exists():
            self.run(
                [
                    sys.executable,
                    "-m",
                    "venv",
                    "--without-pip",
                    str(self.home / "venv"),
                ],
                "prepare.log",
            )
        self.run(
            [
                pip,
                "--python",
                str(python),
                "install",
                "--disable-pip-version-check",
                "--upgrade",
                str(package),
            ],
            "prepare.log",
        )
        print("安装完成；使用up启动服务。")

    def up(self, args):
        records = self.process_records()
        if any(
            r["identity"] is not None and process_identity(r["pid"]) == r["identity"]
            for r in records.values()
        ):
            self.initialize(args)
            if len(records) == len(PROCESSES) and self.status():
                return
            raise DeploymentError("部署处于部分运行状态；请先down，再up。")
        python = self.check_runtime()
        config = self.initialize(args)
        check_ports(
            [config[name + "_port"] for name in PORTS],
            timeout=65 if (self.home / "processes.json").exists() else 0,
        )
        self.prepare_configs()
        for name in ("frames", "uploads"):
            (self.home / name).mkdir(exist_ok=True)
        print("启动服务；复用现有构建产物和Python环境。", flush=True)
        records = {}
        try:
            child = self.start("framework", self.framework_command(), records)
            self.wait_ready(
                child, lambda: self.call("list_sources", {"limit": 1}), "framework"
            )
            self.seed()
            child = self.start(
                "agent",
                [
                    str(python),
                    "-m",
                    "flowsql_diagnosis_agent",
                    "--config",
                    str(self.home / "agent.json"),
                ],
                records,
            )
            self.wait_ready(child, lambda: self.agent("/health"), "agent")
            self.agent("/sessions?limit=1")
            for name, health in (
                ("exploration", "/api/visualization/sources"),
                ("workspace", "/workspace/health"),
                ("web", "/api/version"),
            ):
                child = self.start(name, self.gui_command(name), records)
                self.wait_ready(
                    child,
                    lambda name=name, health=health: request(
                        self.endpoint(name) + health
                    ),
                    name,
                )
            if not self.status():
                raise DeploymentError("最终部署预检失败，停止本次启动的服务。")
        except BaseException:
            for record in reversed(list(records.values())):
                stop_owned(record)
            raise
        print(
            "部署完成。开始对话：python3 tools/diagnosis_manual.py chat"
            + ("" if self.home == default_home() else " --home " + repr(str(self.home)))
        )

    def status(self):
        config = self.config()
        records = self.process_records()
        healthy = len(records) == len(PROCESSES)
        for name in PROCESSES:
            record = records.get(name)
            running = (
                record is not None
                and record["identity"] is not None
                and process_identity(record["pid"]) == record["identity"]
            )
            print(f"{name}: {'运行中' if running else '未运行'}")
            healthy = healthy and running
        if healthy:
            try:
                self.call("list_sources", {"limit": 1})
                info = self.agent("/health")
                self.agent("/sessions?limit=1")
                for name, health in (
                    ("exploration", "/api/visualization/sources"),
                    ("workspace", "/workspace/health"),
                    ("web", "/api/version"),
                ):
                    request(self.endpoint(name) + health)
                print("模型：", info["model"], "（就绪检查未调用模型）")
            except DeploymentError:
                healthy = False
                print("HTTP或认证预检失败。")
        print("Agent：", self.endpoint("agent"))
        print("独立诊断工作台：", self.endpoint("workspace") + "/diagnosis/")
        print("Web内嵌工作台：", self.endpoint("web") + "/diagnose")
        print("数据探索：", self.endpoint("web") + "/explore")
        print(
            "诊断账号：analyst；登录凭证取私有credentials.json的FLOWSQL_MANUAL_LOGIN_SECRET，不会在终端显示。"
        )
        print("报告页：", self.endpoint("data") + "/artifacts/")
        print("状态、配置和私有日志：", self.home)
        print("抓包：", config["capture_source"])
        return healthy

    def down(self):
        path = self.home / "processes.json"
        records = read_json(path) if path.exists() else {}
        for name in reversed(PROCESSES):
            if name in records:
                stop_owned(records[name])
                del records[name]
                write_json(path, records)
        print("已停止本脚本服务；配置、会话、原始数据和报告全部保留。")

    def submit(self, text, sid=None, resume=False):
        endpoint = (
            "/sessions"
            if sid is None
            else "/sessions/" + sid + ("/continue" if resume else "/messages")
        )
        path = self.home / "pending.json"
        if path.exists():
            pending = read_json(path)
            if pending["endpoint"] != endpoint or pending["payload"]["text"] != text:
                raise DeploymentError(
                    "有响应未知的原请求，请先用原问题、原会话重试；记录位于pending.json。"
                )
        else:
            pending = {
                "endpoint": endpoint,
                "payload": {
                    "request_id": "manual-" + uuid.uuid4().hex,
                    "text": text,
                },
            }
            if sid is None:
                pending["payload"]["context"] = read_json(self.home / "context.json")
            else:
                snapshot = self.agent("/sessions/" + sid)
                pending["payload"]["expected_context_revision"] = snapshot[
                    "context_revision"
                ]
                if snapshot["pending_input"] is not None:
                    pending["payload"]["reply_to_question_id"] = snapshot[
                        "pending_input"
                    ]["question_id"]
            write_json(path, pending)
        result = self.agent(endpoint, pending["payload"])
        session = result["session"]
        write_json(
            self.home / "last-session.json", {"session_id": session["session_id"]}
        )
        path.unlink()
        return session

    def control(self, sid, action):
        path = self.home / "control-pending.json"
        endpoint = "/sessions/" + sid + "/" + action
        if path.exists():
            pending = read_json(path)
            if pending["endpoint"] != endpoint:
                raise DeploymentError("有响应未知的控制请求，请先重试原会话的原操作。")
        else:
            session = self.agent("/sessions/" + sid)
            pending = {
                "endpoint": endpoint,
                "payload": {
                    "request_id": "control-" + uuid.uuid4().hex,
                    "expected_context_revision": session["context_revision"],
                },
            }
            write_json(path, pending)
        result = self.agent(endpoint, pending["payload"])
        path.unlink()
        return result

    def session_id(self, sid=None):
        if sid:
            # Session IDs are path segments, never arbitrary URLs or query strings.
            if not sid.isascii() or any(
                c
                not in "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-"
                for c in sid
            ):
                raise DeploymentError("无效会话ID。")
            return sid
        path = self.home / "last-session.json"
        if not path.exists():
            raise DeploymentError("尚无会话，请先ask或chat。")
        return read_json(path)["session_id"]

    def watch(self, sid):
        print("会话：", sid, flush=True)
        previous = None
        deadline = (
            time.monotonic()
            + read_json(self.home / "agent.json")["budget"]["seconds"]
            + 60
        )
        while time.monotonic() < deadline:
            session = self.agent("/sessions/" + sid)
            progress = (session["state"], session["usage"].get("tool_calls", 0))
            if progress != previous:
                print(f"{progress[0]}，工具调用{progress[1]}次", flush=True)
                previous = progress
            if session["state"] not in ACTIVE:
                self.print_session(session)
                return session
            time.sleep(1)
        raise DeploymentError(
            "等待结束，调查未自动取消；使用show查看或cancel显式取消。"
        )

    def print_session(self, session):
        print("状态：", session["state"])
        if session.get("error"):
            print("错误：", session["error"])
        if session.get("pending_input"):
            question = session["pending_input"]
            print("待补充：", question["text"])
            print("原因：", question["reason"])
            if question["options"]:
                print("可选：", " / ".join(question["options"]))
        waiting = sum(
            message["application_status"] == "accepted"
            for message in session["messages"]
        )
        if waiting:
            print("待应用补充：", waiting)
        if session["messages"] and session["messages"][-1].get("answer"):
            print(session["messages"][-1]["answer"])
        print("用量：", json.dumps(session["usage"], ensure_ascii=False))
        print("产物：", json.dumps(session["artifacts"], ensure_ascii=False))

    def chat(self, sid=None):
        sid = self.session_id(sid) if sid else None
        print("输入问题开始调查；/new新会话，/quit退出。退出不停止后台服务。")
        print("示例：分析这批DNS的时延、响应错误与观测缺口，保存证据、表图和报告。")
        while True:
            try:
                text = input("你> ").strip()
            except EOFError:
                return
            if text == "/quit":
                return
            if text == "/new":
                sid = None
                continue
            if not text:
                continue
            resume = sid is not None and self.agent("/sessions/" + sid)["state"] in {
                "interrupted",
                "authorization_required",
            }
            session = self.submit(text, sid, resume)
            sid = session["session_id"]
            self.watch(sid)


def default_home():
    return (
        Path(os.environ.get("XDG_DATA_HOME", str(Path.home() / ".local/share")))
        / "flowsql/diagnosis-manual"
    )


def parse_args(argv=None):
    parser = argparse.ArgumentParser(
        description="本机DNS诊断：build构建、install安装、up启动；ask/chat才调用模型。"
    )
    subcommands = parser.add_subparsers(dest="command", required=True)
    commands = {}
    for name, description in (
        ("build", "构建所需服务、前端及Agent包"),
        ("install", "从已有包安装或更新独立Agent Python环境"),
        ("up", "使用已有产物和Python环境启动服务"),
        ("status", "查看服务状态与就绪情况"),
        ("down", "停止本部署服务并保留数据"),
        ("chat", "交互式诊断对话"),
        ("ask", "提交问题并等待调查结果"),
        ("show", "查看诊断会话"),
        ("cancel", "取消正在执行的调查"),
        ("pause", "暂停后续调度并保留调查"),
        ("reports", "列出已保存报告"),
    ):
        command = subcommands.add_parser(
            name, help=description, description=description
        )
        command.add_argument(
            "--home", type=Path, default=default_home(), help="Linux本地持久目录"
        )
        commands[name] = command
    commands["build"].add_argument(
        "--jobs", type=int, default=min(os.cpu_count() or 1, 8), help="并行构建任务数"
    )
    commands["up"].add_argument("--models", help="首次部署的正式模型配置")
    commands["up"].add_argument(
        "--pcap", help="首次部署的DNS抓包，默认仓库Dns.pcap样本"
    )
    for name in PORTS:
        commands["up"].add_argument(
            "--" + name + "-port", type=int, help="首次部署的本机端口"
        )
    for name in ("chat", "ask", "show", "cancel", "pause"):
        commands[name].add_argument(
            "--session", help="会话ID；show/cancel/pause默认最近会话"
        )
    commands["ask"].add_argument("text", help="引号括起的调查问题")
    commands["ask"].add_argument(
        "--continue", dest="resume", action="store_true", help="ask显式继续中断的会话"
    )
    return parser.parse_args(argv)


def main(argv=None):
    args = parse_args(argv)
    os.umask(0o077)
    try:
        if sys.platform != "linux" or sys.version_info < (3, 11):
            raise DeploymentError("需要Linux/WSL和Python3.11以上。")
        home = args.home.expanduser().resolve()
        if any(c in str(home) for c in ",;=\n\r"):
            raise DeploymentError("运行目录不能包含插件参数分隔符。")
        if args.command == "build" and args.jobs < 1:
            raise DeploymentError("jobs必须为正数。")
        if args.command == "up" and any(
            getattr(args, name + "_port") is not None
            and not 1024 <= getattr(args, name + "_port") <= 65535
            for name in PORTS
        ):
            raise DeploymentError("端口必须在1024至65535之间。")
        home.mkdir(parents=True, exist_ok=True, mode=0o700)
        if home.stat().st_uid != os.getuid() or home.stat().st_mode & 0o077:
            raise DeploymentError(
                "运行目录必须属于当前用户且权限为0700；WSL请使用Linux用户目录。"
            )
        app = Manual(home)
        if args.command in {"build", "install", "up", "down"}:
            with (home / "deployment.lock").open("a") as lock:
                try:
                    fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
                except BlockingIOError:
                    raise DeploymentError(
                        "另一个构建/安装/启停命令正在执行。"
                    ) from None
                if args.command == "build":
                    app.build(args)
                elif args.command == "install":
                    app.install()
                elif args.command == "up":
                    app.up(args)
                else:
                    app.down()
        elif args.command == "status":
            return 0 if app.status() else 1
        elif args.command == "chat":
            app.chat(args.session)
        elif args.command == "ask":
            if not args.text:
                raise DeploymentError("ask需要一个引号括起的问题。")
            sid = app.session_id(args.session) if args.session or args.resume else None
            session = app.submit(args.text, sid, args.resume)
            result = app.watch(session["session_id"])
            return 0 if result["state"] == "completed" else 1
        elif args.command == "show":
            app.print_session(app.agent("/sessions/" + app.session_id(args.session)))
        elif args.command in {"cancel", "pause"}:
            app.control(app.session_id(args.session), args.command)
            app.watch(app.session_id(args.session))
        else:
            print(
                json.dumps(
                    app.call("list_artifacts", {"kind": "report"}),
                    ensure_ascii=False,
                    indent=2,
                )
            )
            print("报告页：", app.endpoint("data") + "/artifacts/")
            print(
                "独立产物阅读器凭证位于私有credentials.json的FLOWSQL_MANUAL_ACCESS_TOKEN字段，请勿分享。"
            )
    except (DeploymentError, ModelError) as error:
        print("失败：" + str(error), file=sys.stderr)
        return 1
    except KeyboardInterrupt:
        print(
            "\n已退出当前命令；已受理的调查可能仍在运行，使用show/cancel查看或取消。",
            file=sys.stderr,
        )
        return 130
    except (OSError, ValueError, KeyError, StopIteration) as error:
        print(
            "部署/配置错误：" + type(error).__name__ + "；请检查运行目录和私有日志。",
            file=sys.stderr,
        )
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
