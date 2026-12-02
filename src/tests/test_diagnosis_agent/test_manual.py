"""Manual deployment must retain ownership and request identities on failures."""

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
            manual.write_json(app.home / "context.json", {"scopes": {}})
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

    def test_secrets_are_private(self):
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "secret.json"
            manual.write_json(path, {"token": "private"})
            self.assertEqual(path.stat().st_mode & 0o777, 0o600)


if __name__ == "__main__":
    unittest.main()
