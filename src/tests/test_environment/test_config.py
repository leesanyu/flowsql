# Copyright (C) 2026 LIHUO. All rights reserved.
# Licensed under the MIT License.
import copy
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "tools"))
from diagnosis_models import DEFAULT_MODELS
from test_environment.config import Config, DEFAULT_CONFIG, EnvironmentError, dependencies

BINARY = sys.argv.pop() if len(sys.argv) > 1 and not sys.argv[-1].startswith("-") else None


class ConfigurationTests(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.root = Path(self.directory.name)
        self.path = self.root / "environment.json"
        self.data = json.loads(DEFAULT_CONFIG.read_text())
        self.models = json.loads(DEFAULT_MODELS.read_text())
        self.data["models"] = "models.json"
        for db in self.data["databases"].values():
            db["password_ref"] = "file:secret"
        self.data["kafka"]["password_ref"] = "file:secret"
        (self.root / "secret").write_text("private-sentinel")
        (self.root / "secret").chmod(0o600)
        self.save()

    def save(self):
        self.path.write_text(json.dumps(self.data))
        (self.root / "models.json").write_text(json.dumps(self.models))

    def test_runtime_location_and_role(self):
        config = Config(self.path)
        self.assertEqual(config.database("mysql", "npm", "native")["port"], 23306)
        self.assertEqual(config.database("mysql", "source", "docker")["host"], "mysql")
        self.data["databases"]["mysql"]["endpoints"]["native"]["port"] = 23307
        self.save()
        self.assertEqual(Config(self.path).database("mysql", "npm", "native")["port"], 23307)

    def test_rejects_unknown_missing_duplicate_and_wrong_types(self):
        for mutate in [lambda d: d.update(unknown=True), lambda d: d.pop("kafka"),
                       lambda d: d.update(schema_version=True),
                       lambda d: d["databases"]["mysql"]["endpoints"]["native"].update(port="3306")]:
            self.data = json.loads(DEFAULT_CONFIG.read_text())
            self.data["models"] = "models.json"
            mutate(self.data)
            self.save()
            with self.assertRaises(EnvironmentError):
                Config(self.path)
        self.path.write_text('{"schema_version":1,"schema_version":1}')
        with self.assertRaisesRegex(EnvironmentError, "duplicate JSON field"):
            Config(self.path)

    def test_inline_model_object_is_rejected(self):
        self.data["models"] = self.models
        self.save()
        with self.assertRaisesRegex(EnvironmentError, "models must reference"):
            Config(self.path)

    def test_missing_and_private_credentials_do_not_leak(self):
        config = Config(self.path)
        (self.root / "secret").chmod(0o644)
        with self.assertRaises(EnvironmentError) as error:
            config.database("mysql", "driver", "native")
        self.assertNotIn("private-sentinel", str(error.exception))
        (self.root / "secret").unlink()
        with self.assertRaisesRegex(EnvironmentError, "config_missing"):
            config.database("mysql", "driver", "native")

    def test_kafka_profiles_and_dependency_manifest(self):
        self.assertIn("GSSAPI", Config(self.path).data["kafka"]["profiles"])
        manifest = dependencies()
        self.assertEqual(manifest["test_kafka_real_docker"]["services"], ["kafka"])
        self.data["kafka"]["profiles"].remove("GSSAPI")
        self.save()
        with self.assertRaises(EnvironmentError):
            Config(self.path)

    def test_model_selection_is_runtime_configuration(self):
        self.models = {
            "codex": {
                "model": "test-model", "profile": "test-provider", "reasoning_effort": "medium",
                "base_url": "https://example.test/v1", "api_key_ref": "env:FLOWSQL_TEST_MODEL_KEY",
                "pricing": {"model": "test-model", "input_usd": 2, "cached_input_usd": 0.5,
                            "output_usd": 8, "basis": "test tariff"},
            },
            "apps": {"model_id": "test-model", "model_label": "Test Model", "provider": "custom"},
        }
        self.save()
        self.assertEqual(Config(self.path).models.data, self.models)
        self.models["codex"].update(profile=None, pricing=None)
        self.save()
        self.assertIsNone(Config(self.path).models.data["codex"]["pricing"])

    def test_invalid_model_or_price_configuration_fails_before_calls(self):
        original = json.loads(DEFAULT_MODELS.read_text())
        for mutate in [
            lambda d: d.pop("codex"),
            lambda d: d["codex"].update(model=""),
            lambda d: d["codex"].update(api_key="secret-sentinel"),
            lambda d: d["codex"].update(profile="../another"),
            lambda d: d["codex"].update(reasoning_effort=""),
            lambda d: d["codex"].update(base_url="https://user:secret-sentinel@example.test/v1"),
            lambda d: d["codex"].update(base_url="https://example.test/v1?key=secret-sentinel"),
            lambda d: d["codex"].update(base_url="file:///tmp/model"),
            lambda d: d["codex"].update(api_key_ref="plain-secret-sentinel"),
            lambda d: d["codex"].update(base_url=None, api_key_ref="env:FLOWSQL_TEST_MODEL_KEY"),
            lambda d: d["codex"]["pricing"].update(model="different-model"),
            lambda d: d["codex"]["pricing"].update(input_usd=-1),
            lambda d: d["codex"]["pricing"].update(input_usd=True),
            lambda d: d["codex"]["pricing"].update(output_usd=float("inf")),
            lambda d: d["apps"].update(model_id=""),
            lambda d: d["apps"].update(provider=None),
        ]:
            self.models = copy.deepcopy(original)
            mutate(self.models)
            self.save()
            with self.assertRaises(EnvironmentError) as error:
                Config(self.path)
            self.assertNotIn("secret-sentinel", str(error.exception))

    @unittest.skipUnless(BINARY, "C++ helper is exercised by its CMake target")
    def test_cpp_helper_uses_same_runtime_config_and_private_reference(self):
        env = dict(os.environ, FLOWSQL_TEST_CONFIG=str(self.path))
        for location, expected in [("native", "127.0.0.1:23306"), ("docker", "mysql:3306")]:
            result = subprocess.run([BINARY], env=dict(env, FLOWSQL_TEST_LOCATION=location), capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout.strip(), expected)
            self.assertNotIn("private-sentinel", result.stdout + result.stderr)
        (self.root / "secret").unlink()
        result = subprocess.run([BINARY], env=env, capture_output=True, text=True)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("config_missing", result.stderr)


if __name__ == "__main__":
    unittest.main()
