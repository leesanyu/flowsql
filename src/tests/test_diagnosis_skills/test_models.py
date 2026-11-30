# Copyright (C) 2026 LIHUO. All rights reserved.
# Licensed under the MIT License.
"""Product model contract and distribution tests; no paid model dependency."""

import contextlib
import copy
import io
import json
import os
import shutil
import subprocess
import sys
import tarfile
import tempfile
import threading
import unittest
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from unittest.mock import patch

import jsonschema

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools"))
import diagnosis_skills
from diagnosis_models import DEFAULT_MODELS, ModelConfiguration, ModelError


@contextlib.contextmanager
def endpoint(mode="completed"):
    requests = []

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            requests.append({"path": self.path, "body": body,
                             "authenticated": self.headers.get("Authorization") == "Bearer private-sentinel"})
            if mode in ("401", "403", "404", "redirect"):
                self.send_response(307 if mode == "redirect" else int(mode))
                self.send_header("Location", "http://127.0.0.1:1/forbidden")
                self.end_headers()
                self.wfile.write(b'private-sentinel must never appear in error output')
                return
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.end_headers()
            if mode == "timeout":
                threading.Event().wait(2)
                return
            if mode == "bad-json":
                self.wfile.write(b"data: invalid-json\n\n")
                return
            result = {"type": "response.completed", "response": {
                "status": "completed", "model": "wrong-model" if mode == "wrong-model" else body["model"],
                "output": [{"type": "message", "content": [{"type": "output_text", "text": "OK"}]}],
                "usage": {"input_tokens": 10, "output_tokens": 1,
                          "input_tokens_details": {"cached_tokens": 2}},
            }}
            if mode == "missing-completion":
                result = {"type": "response.created"}
            self.wfile.write(("data: " + json.dumps(result) + "\n\n").encode())

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    try:
        yield f"http://127.0.0.1:{server.server_port}/codex", requests
    finally:
        server.shutdown()
        server.server_close()
        thread.join()


class ModelTests(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)
        self.path = self.root / "models.json"
        self.data = json.loads(DEFAULT_MODELS.read_text())
        self.save()

    def save(self):
        self.path.write_text(json.dumps(self.data))

    def test_product_schema_and_source_are_valid_without_credentials(self):
        schema = json.loads((ROOT / "config/diagnosis-skills/models.schema.json").read_text())
        with patch.dict(os.environ, {}, clear=True):
            loaded = ModelConfiguration(self.path)
        jsonschema.Draft202012Validator.check_schema(schema)
        jsonschema.Draft202012Validator(schema).validate(loaded.data)
        self.assertEqual(loaded.data, self.data)

    def test_inline_secrets_unknown_fields_and_duplicate_keys_are_rejected(self):
        for mutate in (
            lambda d: d["codex"].update(api_key="private-sentinel"),
            lambda d: d["codex"].update(base_url="https://user:private-sentinel@example.test"),
            lambda d: d["codex"].update(base_url="https://example.test?key=private-sentinel"),
            lambda d: d["codex"].update(base_url="https://[invalid"),
            lambda d: d["codex"].update(api_key_ref="env:INVALID KEY"),
            lambda d: d["codex"]["pricing"].update(model="different"),
            lambda d: d["codex"]["pricing"].update(input_usd=float("inf")),
        ):
            self.data = json.loads(DEFAULT_MODELS.read_text())
            mutate(self.data)
            self.save()
            with self.assertRaises(ModelError) as error:
                ModelConfiguration(self.path)
            self.assertNotIn("private-sentinel", str(error.exception))
        self.path.write_text('{"codex":{},"codex":{}}')
        with self.assertRaisesRegex(ModelError, "duplicate"):
            ModelConfiguration(self.path)

    def test_relative_secret_binding_survives_model_snapshot(self):
        key = self.root / "key"
        key.write_text("private-sentinel")
        key.chmod(0o600)
        self.data["codex"]["api_key_ref"] = "file:key"
        self.save()
        original = ModelConfiguration(self.path)
        frozen = original.frozen_data()
        self.assertEqual(frozen["codex"]["api_key_ref"], "file:" + str(key))
        snapshot = self.root / "snapshot" / "models.json"
        snapshot.parent.mkdir()
        snapshot.write_text(json.dumps(frozen))
        self.assertEqual(ModelConfiguration(snapshot).secret(), "private-sentinel")
        self.assertEqual(original.data["codex"]["api_key_ref"], "file:key")
        self.assertNotIn("private-sentinel", json.dumps(frozen))
        key.chmod(0o644)
        with self.assertRaisesRegex(ModelError, "permission_denied"):
            ModelConfiguration(snapshot).secret()

    def test_product_host_and_apps_share_settings_without_key_arguments(self):
        with patch.dict(os.environ, FLOWSQL_MODEL_API_KEY="private-sentinel"):
            model = ModelConfiguration(self.path)
            selected, arguments, environment = model.codex_runtime()
            apps, provider = model.apps_runtime()
        self.assertEqual(arguments[1], self.data["codex"]["model"])
        self.assertIn('model_providers.flowsql_diagnosis.wire_api="responses"', arguments)
        self.assertEqual(environment["FLOWSQL_DIAGNOSIS_API_KEY"], "private-sentinel")
        self.assertEqual(provider["baseUrl"], selected["base_url"])
        self.assertEqual(provider["apiKey"], "private-sentinel")
        self.assertEqual(apps["model_id"], "custom:flowsql_diagnosis:" + self.data["apps"]["model_id"])
        self.assertNotIn("private-sentinel", json.dumps([selected, arguments, apps]))

    def test_unknown_price_blocks_budgeted_tests_but_not_user_host_launch(self):
        self.data["codex"].update(pricing=None, base_url=None, api_key_ref=None)
        self.save()
        model = ModelConfiguration(self.path)
        model.codex_runtime()
        with self.assertRaisesRegex(ModelError, "model pricing required"):
            model.codex_runtime(require_pricing=True)

    def test_validation_does_not_modify_input(self):
        before = copy.deepcopy(self.data)
        model = ModelConfiguration(self.path)
        model.frozen_data()
        self.assertEqual(model.data, before)

    def test_probe_requires_completed_matching_model_and_hides_credentials(self):
        with endpoint() as (url, requests), patch.dict(os.environ, FLOWSQL_MODEL_API_KEY="private-sentinel"):
            self.data["codex"]["base_url"] = url
            self.save()
            result = ModelConfiguration(self.path).probe(timeout=5)
        self.assertEqual(result["output"], "OK")
        self.assertEqual(result["model"], self.data["codex"]["model"])
        self.assertEqual(result["cost"]["kind"], "unknown")
        self.assertEqual(len(requests), 1)
        self.assertEqual(requests[0]["path"], "/codex/responses")
        self.assertTrue(requests[0]["authenticated"])
        self.assertEqual(requests[0]["body"]["model"], result["model"])
        self.assertFalse(requests[0]["body"]["store"])
        self.assertNotIn("tools", requests[0]["body"])
        self.assertNotIn("private-sentinel", json.dumps(result))

    def test_probe_errors_do_not_retry_redirect_or_expose_response_secrets(self):
        for mode in ("401", "403", "404", "redirect", "wrong-model", "missing-completion", "bad-json", "timeout"):
            with self.subTest(mode=mode), endpoint(mode) as (url, requests), patch.dict(
                os.environ, FLOWSQL_MODEL_API_KEY="private-sentinel"
            ):
                self.data["codex"]["base_url"] = url
                self.save()
                with self.assertRaises(ModelError) as error:
                    ModelConfiguration(self.path).probe(timeout=1 if mode == "timeout" else 5)
                self.assertEqual(len(requests), 1)
                self.assertNotIn("private-sentinel", str(error.exception))
                if mode == "401":
                    result = subprocess.run(
                        [sys.executable, str(ROOT / "tools/diagnosis_models.py"), "probe", "--config", str(self.path)],
                        env=dict(os.environ), capture_output=True, text=True, check=False, timeout=10,
                    )
                    self.assertNotEqual(result.returncode, 0)
                    self.assertEqual(json.loads(result.stderr)["category"], "authentication_failed")
                    self.assertNotIn("private-sentinel", result.stdout + result.stderr)
                    self.assertEqual(len(requests), 2)

    def test_host_package_is_reproducible_complete_and_runs_outside_repository(self):
        config = diagnosis_skills.load_contract(ROOT)
        content = diagnosis_skills.host_package_bytes(ROOT, config)
        self.assertEqual(content, diagnosis_skills.host_package_bytes(ROOT, config))
        with tarfile.open(fileobj=io.BytesIO(content), mode="r:gz") as archive:
            archive.extractall(self.root, filter="data")
        package = self.root / "flowsql-diagnosis-host"
        manifest = json.loads((package / "manifest.json").read_text())
        import hashlib
        for name, digest in manifest["files"].items():
            self.assertEqual(hashlib.sha256((package / name).read_bytes()).hexdigest(), digest)
        self.assertIn("tools/diagnosis_models.py", manifest["files"])
        self.assertIn("config/diagnosis-skills/models.json", manifest["files"])
        self.assertIn("skills/flowsql-dns-diagnosis/SKILL.md", manifest["files"])
        result = subprocess.run(
            [sys.executable, "-I", str(package / "tools/diagnosis_models.py"), "validate"],
            cwd=self.root, capture_output=True, text=True, check=False,
            env=dict(os.environ, PYTHONPATH=""), timeout=10,
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(json.loads(result.stdout)["models"], self.data)
        self.assertNotIn(str(ROOT), result.stdout)
        with endpoint() as (url, requests):
            configuration = copy.deepcopy(self.data)
            configuration["codex"]["base_url"] = url
            (package / "config/diagnosis-skills/models.json").write_text(json.dumps(configuration))
            result = subprocess.run(
                [sys.executable, "-I", str(package / "tools/diagnosis_models.py"), "probe", "--timeout", "5"],
                cwd=self.root, capture_output=True, text=True, check=False, timeout=10,
                env=dict(os.environ, PYTHONPATH="", FLOWSQL_MODEL_API_KEY="private-sentinel"),
            )
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(json.loads(result.stdout)["output"], "OK")
            self.assertEqual(len(requests), 1)
            self.assertNotIn("private-sentinel", result.stdout + result.stderr)

    def test_model_and_cli_changes_change_host_release_identity(self):
        for name in ("config/diagnosis-skills/models.json", "tools/diagnosis_models.py"):
            tree = self.root / str(len(list(self.root.iterdir())))
            for directory in ("config/diagnosis-skills", "skills/flowsql-dns-diagnosis"):
                shutil.copytree(ROOT / directory, tree / directory)
            for item in ("VERSION", "LICENSE", "tools/diagnosis_models.py"):
                target = tree / item
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_bytes((ROOT / item).read_bytes())
            config = diagnosis_skills.load_contract(ROOT)
            for contract in config["tool_contracts"]:
                target = tree / contract["path"]
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_bytes((ROOT / contract["path"]).read_bytes())
            before = diagnosis_skills.host_package_manifest(tree, config)["content_sha256"]
            target = tree / name
            target.write_text(target.read_text() + "\n")
            self.assertNotEqual(before, diagnosis_skills.host_package_manifest(tree, config)["content_sha256"])

    def test_codex_launcher_binds_config_without_secret_arguments(self):
        executable = self.root / "codex"
        executable.write_text(
            "#!" + sys.executable + "\nimport json,os,sys\n"
            "print(json.dumps({'args':sys.argv[1:],'key_matches':os.environ.get('FLOWSQL_DIAGNOSIS_API_KEY')=='private-sentinel'}))\n"
        )
        executable.chmod(0o700)
        result = subprocess.run(
            [sys.executable, str(ROOT / "tools/diagnosis_models.py"), "codex", "--config", str(self.path), "--", "exec", "Reply OK"],
            env=dict(os.environ, FLOWSQL_MODEL_API_KEY="private-sentinel", PATH=str(self.root) + os.pathsep + os.environ["PATH"]),
            cwd=self.root, capture_output=True, text=True, check=False, timeout=10,
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        launched = json.loads(result.stdout)
        self.assertTrue(launched["key_matches"])
        self.assertIn(self.data["codex"]["model"], launched["args"])
        self.assertEqual(launched["args"][-2:], ["exec", "Reply OK"])
        self.assertNotIn("private-sentinel", result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
