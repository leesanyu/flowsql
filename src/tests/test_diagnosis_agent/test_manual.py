"""Manual commands isolate preparation from startup and retain deployment ownership."""

import contextlib
import io
import json
import os
import socket
import sys
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools"))
import diagnosis_manual as manual


class ManualTest(unittest.TestCase):
    def prepare_runtime(self, root):
        output = root / "output"
        output.mkdir()
        for name in (
            "flowsql",
            "diagnosis/index.html",
            "exploration/manifest.json",
            "artifacts/index.html",
            "static/index.html",
            *(
                "lib" + target + ".so"
                for target in manual.TARGETS
                if target.startswith("flowsql_")
                and target not in {"flowsql_artifact_reader", "flowsql_frontend"}
            ),
        ):
            path = output / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.touch()
        home = root / "home"
        python = home / "venv/bin/python"
        python.parent.mkdir(parents=True)
        python.touch()
        return manual.Manual(home), output

    def test_commands_accept_only_their_own_parameters(self):
        self.assertEqual(manual.parse_args(["build", "--jobs", "2"]).jobs, 2)
        self.assertEqual(manual.parse_args(["install"]).command, "install")
        self.assertEqual(
            manual.parse_args(["up", "--web-port", "19000"]).web_port, 19000
        )
        self.assertTrue(manual.parse_args(["ask", "调查DNS", "--continue"]).resume)
        for name in (
            "build",
            "install",
            "up",
            "status",
            "down",
            "reports",
            "chat",
            "show",
            "cancel",
            "pause",
        ):
            self.assertEqual(
                manual.parse_args([name, "--home", "/private/deployment"]).home,
                Path("/private/deployment"),
            )
        for arguments in (
            [],
            ["up", "--skip-build"],
            ["up", "--jobs", "2"],
            ["install", "--models", "models.json"],
            ["build", "--pcap", "dns.pcap"],
            ["status", "--web-port", "19000"],
            ["show", "--continue"],
            ["down", "--session", "session-id"],
            ["ask"],
            ["chat", "unexpected-text"],
        ):
            with (
                self.subTest(arguments=arguments),
                contextlib.redirect_stderr(io.StringIO()),
            ):
                with self.assertRaises(SystemExit) as error:
                    manual.parse_args(arguments)
                self.assertEqual(error.exception.code, 2)

    def test_build_needs_no_model_or_installed_environment(self):
        with tempfile.TemporaryDirectory() as temporary:
            app = manual.Manual(Path(temporary))
            with (
                patch.object(app, "run") as run,
                patch.object(app, "initialize") as initialize,
            ):
                app.build(SimpleNamespace(jobs=2))
            self.assertEqual(
                run.call_args_list[0].args,
                (["cmake", "-B", "build", "src"], "prepare.log"),
            )
            build = run.call_args_list[1].args[0]
            self.assertEqual(
                build,
                ["cmake", "--build", "build", "--target", *manual.TARGETS, "-j", "2"],
            )
            self.assertEqual(run.call_count, 2)
            initialize.assert_not_called()
            self.assertEqual(list(app.home.iterdir()), [])

    def test_cli_dispatches_only_the_requested_operation(self):
        for command in ("build", "install", "up", "down", "status"):
            with (
                self.subTest(command=command),
                tempfile.TemporaryDirectory() as temporary,
                patch.object(manual, "Manual") as application,
                patch.object(manual.os, "umask"),
            ):
                self.assertEqual(manual.main([command, "--home", temporary]), 0)
                app = application.return_value
                getattr(app, command).assert_called_once()
                for other in {"build", "install", "up", "down", "status"} - {command}:
                    getattr(app, other).assert_not_called()

    def test_cli_mutations_share_the_deployment_lock(self):
        with tempfile.TemporaryDirectory() as temporary:
            home = Path(temporary)
            with (home / "deployment.lock").open("a") as lock:
                manual.fcntl.flock(lock, manual.fcntl.LOCK_EX | manual.fcntl.LOCK_NB)
                for command in ("build", "install", "up", "down"):
                    with (
                        self.subTest(command=command),
                        patch.object(manual, "Manual") as application,
                        patch.object(manual.os, "umask"),
                        contextlib.redirect_stderr(io.StringIO()) as errors,
                    ):
                        self.assertEqual(manual.main([command, "--home", temporary]), 1)
                        self.assertIn("命令正在执行", errors.getvalue())
                        self.assertEqual(application.return_value.method_calls, [])

    def test_invalid_numeric_options_fail_before_preparation(self):
        for arguments in (
            ["build", "--jobs", "0"],
            ["up", "--web-port", "80"],
            ["up", "--agent-port", "65536"],
        ):
            with (
                self.subTest(arguments=arguments),
                tempfile.TemporaryDirectory() as temporary,
                patch.object(manual, "Manual") as application,
                patch.object(manual.os, "umask"),
                contextlib.redirect_stderr(io.StringIO()),
            ):
                self.assertEqual(manual.main([*arguments, "--home", temporary]), 1)
                application.assert_not_called()

    def test_install_only_prepares_python_and_installs_existing_package(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            app = manual.Manual(root / "home")
            app.home.mkdir()
            output = root / "output"
            output.mkdir()
            package = output / "flowsql-diagnosis-agent.tar.gz"
            package.touch()
            with (
                patch.object(manual, "OUTPUT", output),
                patch.object(app, "run") as run,
                patch.object(app, "initialize") as initialize,
                patch.object(manual.shutil, "which", return_value="/tools/pip"),
            ):
                app.install()
                self.assertEqual(run.call_count, 2)
                self.assertEqual(
                    run.call_args_list[0].args[0][1:4], ["-m", "venv", "--without-pip"]
                )
                install = run.call_args_list[1].args[0]
                self.assertEqual(
                    install[:4],
                    [
                        "/tools/pip",
                        "--python",
                        str(app.home / "venv/bin/python"),
                        "install",
                    ],
                )
                self.assertEqual(install[-1], str(package))
                self.assertIn("--upgrade", install)
                python = app.home / "venv/bin/python"
                python.parent.mkdir(parents=True)
                python.touch()
                run.reset_mock()
                app.install()
                self.assertEqual(run.call_count, 1)
            initialize.assert_not_called()
            self.assertFalse((app.home / "deployment.json").exists())

    def test_install_missing_package_does_not_create_environment(self):
        with tempfile.TemporaryDirectory() as temporary:
            app = manual.Manual(Path(temporary))
            with (
                patch.object(manual, "OUTPUT", app.home / "missing"),
                patch.object(app, "run") as run,
                self.assertRaisesRegex(manual.DeploymentError, "build"),
            ):
                app.install()
            run.assert_not_called()

    def test_preparation_refuses_to_change_a_running_deployment(self):
        with tempfile.TemporaryDirectory() as temporary:
            app = manual.Manual(Path(temporary))
            manual.write_json(
                app.home / "processes.json",
                {
                    "agent": {
                        "pid": os.getpid(),
                        "identity": manual.process_identity(os.getpid()),
                    }
                },
            )
            with patch.object(app, "run") as run:
                for prepare in (
                    lambda: app.build(SimpleNamespace(jobs=2)),
                    app.install,
                ):
                    with (
                        self.subTest(prepare=prepare),
                        self.assertRaisesRegex(manual.DeploymentError, "down"),
                    ):
                        prepare()
            run.assert_not_called()

    def test_up_starts_services_without_build_install_or_distributable_archives(self):
        with tempfile.TemporaryDirectory() as temporary:
            app, output = self.prepare_runtime(Path(temporary))
            config = {name + "_port": port for name, port in manual.PORTS.items()}
            with (
                patch.object(manual, "OUTPUT", output),
                patch.object(
                    manual.subprocess, "run", return_value=SimpleNamespace(returncode=0)
                ) as probe,
                patch.object(app, "run") as prepare,
                patch.object(app, "initialize", return_value=config),
                patch.object(app, "prepare_configs"),
                patch.object(manual, "check_ports"),
                patch.object(app, "framework_command", return_value=["framework"]),
                patch.object(app, "gui_command", side_effect=lambda name: [name]),
                patch.object(app, "seed"),
                patch.object(app, "start") as start,
                patch.object(app, "wait_ready"),
                patch.object(app, "agent"),
                patch.object(app, "status", return_value=True),
            ):
                app.up(SimpleNamespace())
            prepare.assert_not_called()
            self.assertEqual(probe.call_count, 1)
            self.assertIn("flowsql_diagnosis_agent.server", probe.call_args.args[0][-1])
            self.assertEqual(
                [call.args[0] for call in start.call_args_list], list(manual.PROCESSES)
            )

    def test_up_missing_runtime_fails_before_configuration_or_start(self):
        for missing, expected in (
            ("output/flowsql", "build"),
            ("output/libflowsql_data_access.so", "build"),
            ("output/artifacts/index.html", "build"),
            ("output/exploration/manifest.json", "build"),
            ("home/venv/bin/python", "install"),
        ):
            with (
                self.subTest(missing=missing),
                tempfile.TemporaryDirectory() as temporary,
            ):
                root = Path(temporary)
                app, output = self.prepare_runtime(root)
                (root / missing).unlink()
                with (
                    patch.object(manual, "OUTPUT", output),
                    patch.object(app, "initialize") as initialize,
                    patch.object(app, "start") as start,
                    self.assertRaisesRegex(manual.DeploymentError, expected),
                ):
                    app.up(SimpleNamespace())
                initialize.assert_not_called()
                start.assert_not_called()

    def test_up_rejects_unusable_agent_environment(self):
        with tempfile.TemporaryDirectory() as temporary:
            app, output = self.prepare_runtime(Path(temporary))
            with (
                patch.object(manual, "OUTPUT", output),
                patch.object(
                    manual.subprocess, "run", return_value=SimpleNamespace(returncode=1)
                ),
                patch.object(app, "initialize") as initialize,
                patch.object(app, "start") as start,
                self.assertRaisesRegex(manual.DeploymentError, "install"),
            ):
                app.up(SimpleNamespace())
            initialize.assert_not_called()
            start.assert_not_called()

    def test_healthy_repeated_up_does_no_preparation_or_restart(self):
        with tempfile.TemporaryDirectory() as temporary:
            app = manual.Manual(Path(temporary))
            identity = {
                "pid": os.getpid(),
                "identity": manual.process_identity(os.getpid()),
            }
            manual.write_json(
                app.home / "processes.json",
                {name: identity for name in manual.PROCESSES},
            )
            with (
                patch.object(app, "status", return_value=True),
                patch.object(app, "initialize") as initialize,
                patch.object(app, "run") as prepare,
                patch.object(app, "start") as start,
            ):
                app.up(SimpleNamespace())
            initialize.assert_called_once()
            prepare.assert_not_called()
            start.assert_not_called()

    def test_does_not_signal_reused_pid(self):
        record = {"pid": os.getpid(), "identity": "different-process"}
        with (
            patch.object(manual.os, "killpg") as signal,
            self.assertRaises(manual.DeploymentError),
        ):
            manual.stop_owned(record)
        signal.assert_not_called()

    def test_port_conflict_is_not_a_successful_deployment(self):
        with socket.socket() as listener:
            listener.bind(("127.0.0.1", 0))
            with self.assertRaises(manual.DeploymentError):
                manual.check_ports([listener.getsockname()[1]])

    def test_unknown_submission_keeps_same_request_on_retry(self):
        with tempfile.TemporaryDirectory() as temporary:
            app = manual.Manual(Path(temporary))
            manual.write_json(app.home / "context.json", {"domain_id": "domain-a"})
            with patch.object(
                app, "agent", side_effect=manual.DeploymentError("lost response")
            ):
                with self.assertRaises(manual.DeploymentError):
                    app.submit("调查DNS")
                first = json.loads((app.home / "pending.json").read_text())
                with self.assertRaises(manual.DeploymentError):
                    app.submit("调查DNS")
                self.assertEqual(
                    first, json.loads((app.home / "pending.json").read_text())
                )
                with self.assertRaises(manual.DeploymentError):
                    app.submit("different question")
            with patch.object(
                app,
                "agent",
                return_value={"session": {"session_id": "original-session"}},
            ) as send:
                result = app.submit("调查DNS")
            self.assertEqual(
                send.call_args.args[1]["request_id"], first["payload"]["request_id"]
            )
            self.assertEqual(result["session_id"], "original-session")
            self.assertFalse((app.home / "pending.json").exists())

    def test_control_retries_keep_request_and_revision(self):
        with tempfile.TemporaryDirectory() as temporary:
            app = manual.Manual(Path(temporary))
            reads, payloads = [], []

            def send(path, payload=None):
                if payload is None:
                    reads.append(path)
                    return {"context_revision": 7}
                payloads.append(payload)
                if len(payloads) < 3:
                    raise manual.DeploymentError("lost response")
                return {"state": "paused"}

            with patch.object(app, "agent", side_effect=send):
                for _ in range(2):
                    with self.assertRaisesRegex(
                        manual.DeploymentError, "lost response"
                    ):
                        app.control("session", "pause")
                with self.assertRaisesRegex(manual.DeploymentError, "原操作"):
                    app.control("session", "cancel")
                self.assertEqual(app.control("session", "pause")["state"], "paused")
            self.assertEqual(reads, ["/sessions/session"])
            self.assertEqual(payloads, [payloads[0]] * 3)
            self.assertEqual(payloads[0]["expected_context_revision"], 7)
            self.assertFalse((app.home / "control-pending.json").exists())

    def test_followup_preserves_server_focus(self):
        with tempfile.TemporaryDirectory() as temporary:
            app = manual.Manual(Path(temporary))
            context = {"domain_id": "domain-a"}
            manual.write_json(app.home / "context.json", context)
            with patch.object(
                app,
                "agent",
                return_value={
                    "session": {"session_id": "session-a"},
                    "pending_input": {"question_id": "a" * 64},
                    "context_revision": 7,
                },
            ) as send:
                app.submit("哪些来源能解释交易下降？")
                self.assertEqual(send.call_args.args[1]["context"], context)
                for resume in (False, True):
                    app.submit("继续核对地区维度", "session-a", resume)
                    self.assertNotIn("context", send.call_args.args[1])
                    self.assertEqual(
                        send.call_args.args[1]["expected_context_revision"], 7
                    )
                    self.assertEqual(
                        send.call_args.args[1]["reply_to_question_id"], "a" * 64
                    )

    def test_seed_uses_authorized_domain_without_table_binding(self):
        with tempfile.TemporaryDirectory() as temporary:
            app = manual.Manual(Path(temporary))
            manual.write_json(app.home / "context.json", {"domain_id": "domain-a"})
            with patch.object(
                app, "call", return_value={"domains": [{"domain_id": "domain-a"}]}
            ) as call:
                app.seed()
                call.assert_called_once_with("list_access_domains", {})
            with (
                patch.object(app, "call", return_value={"domains": []}),
                self.assertRaisesRegex(manual.DeploymentError, "数据域"),
            ):
                app.seed()

    def test_repeated_explicit_configuration_preserves_deployment(self):
        with tempfile.TemporaryDirectory() as temporary:
            app = manual.Manual(Path(temporary))
            config = {
                "model_source": "/private/models.json",
                "capture_source": "/private/dns.pcap",
                "data_port": 19001,
                "agent_port": 19002,
                "admin_port": 19003,
                "workspace_port": 19004,
                "exploration_port": 19005,
                "web_port": 19006,
            }
            manual.write_json(app.home / "deployment.json", config)
            args = SimpleNamespace(
                models="/private/models.json",
                pcap="/private/dns.pcap",
                data_port=19001,
                agent_port=19002,
                admin_port=19003,
                workspace_port=19004,
                exploration_port=19005,
                web_port=19006,
            )
            self.assertEqual(app.initialize(args), config)
            args.agent_port = 19004
            with self.assertRaises(manual.DeploymentError):
                app.initialize(args)
            self.assertEqual(manual.read_json(app.home / "deployment.json"), config)

    def test_gui_json_uses_service_default_not_comma_split_plugin_options(self):
        with tempfile.TemporaryDirectory() as temporary:
            app = manual.Manual(Path(temporary))
            manual.write_json(
                app.home / "deployment.json",
                {name + "_port": port for name, port in manual.PORTS.items()},
            )
            command = app.gui_command("workspace")
            config = manual.read_json(Path(command[-1]))["services"][0]
            self.assertEqual(config["plugins"][0]["option"], "")
            options = json.loads(config["option"])
            self.assertEqual(options["port"], manual.PORTS["workspace"])
            self.assertEqual(options["agent_url"], app.endpoint("agent"))
            self.assertEqual(
                options["auth_file"], str(app.home / "workspace-auth.json")
            )

    def test_workspace_auth_binds_private_env_and_all_local_entries(self):
        with tempfile.TemporaryDirectory() as temporary:
            app = manual.Manual(Path(temporary))
            manual.write_json(
                app.home / "deployment.json",
                {name + "_port": port for name, port in manual.PORTS.items()},
            )
            app.prepare_configs()
            config = manual.read_json(app.home / "workspace-auth.json")
            self.assertEqual(
                config["bindings"],
                [
                    {
                        "principal": "analyst",
                        "display_name": "诊断分析员",
                        "login_secret_env": "FLOWSQL_MANUAL_LOGIN_SECRET",
                        "data_token_env": "FLOWSQL_MANUAL_ACCESS_TOKEN",
                        "agent_token_env": "FLOWSQL_MANUAL_AGENT_TOKEN",
                    }
                ],
            )
            self.assertIn(app.endpoint("workspace"), config["origins"])
            self.assertIn(app.endpoint("web"), config["origins"])
            self.assertIn("http://localhost:8081", config["origins"])
            self.assertFalse(config["secure_cookie"])
            self.assertEqual(
                (app.home / "workspace-auth.json").stat().st_mode & 0o777, 0o600
            )

    def test_secrets_are_private(self):
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "secret.json"
            manual.write_json(path, {"token": "private"})
            self.assertEqual(path.stat().st_mode & 0o777, 0o600)


if __name__ == "__main__":
    unittest.main()
