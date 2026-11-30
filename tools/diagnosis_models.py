#!/usr/bin/env python3
# Copyright (C) 2026 LIHUO. All rights reserved.
# Licensed under the MIT License.
"""Product model configuration shared by external hosts and acceptance tests."""

import argparse
import copy
import json
import math
import os
import re
import stat
import subprocess
import sys
import time
import urllib.error
import urllib.request
from pathlib import Path
from urllib.parse import urlsplit

DEFAULT_MODELS = Path(__file__).resolve().parents[1] / "config/diagnosis-skills/models.json"


class NoRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, req, fp, code, msg, headers, newurl):
        return None


class ModelError(ValueError):
    def __init__(self, category, detail):
        self.category, self.detail = category, detail
        super().__init__(category + ": " + detail)


def object_pairs(pairs):
    data = {}
    for key, value in pairs:
        if key in data:
            raise ModelError("config_invalid", "duplicate model configuration field")
        data[key] = value
    return data


def fields(value, expected, location):
    if not isinstance(value, dict) or set(value) != set(expected):
        raise ModelError("config_invalid", "invalid fields at " + location)


def text(value, location):
    if not isinstance(value, str) or not value.strip() or any(ord(c) < 32 for c in value):
        raise ModelError("config_invalid", "invalid " + location)


class ModelConfiguration:
    def __init__(self, path=None):
        self.path = Path(path or DEFAULT_MODELS).resolve()
        try:
            self.data = json.loads(self.path.read_text(), object_pairs_hook=object_pairs)
        except FileNotFoundError:
            raise ModelError("config_missing", "model configuration file") from None
        except (OSError, ValueError) as error:
            if isinstance(error, ModelError):
                raise
            raise ModelError("config_invalid", "model configuration JSON") from None
        fields(self.data, ("codex", "apps"), "models")
        codex = self.data["codex"]
        fields(codex, ("model", "profile", "reasoning_effort", "base_url", "api_key_ref", "pricing"), "codex")
        for key in ("model", "reasoning_effort"):
            text(codex[key], "codex." + key)
        if codex["profile"] is not None and (
            not isinstance(codex["profile"], str) or not re.fullmatch(r"[a-zA-Z0-9_-]+", codex["profile"])
        ):
            raise ModelError("config_invalid", "invalid codex.profile")
        if codex["base_url"] is not None:
            text(codex["base_url"], "codex.base_url")
            try:
                url = urlsplit(codex["base_url"])
            except ValueError:
                raise ModelError("config_invalid", "invalid codex.base_url") from None
            if (url.scheme not in ("http", "https") or not url.hostname or url.username is not None
                    or url.password is not None or url.query or url.fragment
                    or any(c.isspace() for c in codex["base_url"])):
                raise ModelError("config_invalid", "invalid codex.base_url")
        reference = codex["api_key_ref"]
        if reference is not None:
            if not isinstance(reference, str) or not re.fullmatch(
                r"(?:env:[A-Za-z_][A-Za-z_0-9]*|file:[^\r\n]+)", reference
            ):
                raise ModelError("config_invalid", "invalid model credential reference")
            if codex["base_url"] is None:
                raise ModelError("config_invalid", "model API key requires base_url")
        pricing = codex["pricing"]
        if pricing is not None:
            fields(pricing, ("model", "input_usd", "cached_input_usd", "output_usd", "basis"), "pricing")
            if pricing["model"] != codex["model"]:
                raise ModelError("config_invalid", "pricing model differs from selected model")
            text(pricing["basis"], "pricing.basis")
            for key in ("input_usd", "cached_input_usd", "output_usd"):
                value = pricing[key]
                if type(value) not in (int, float) or not math.isfinite(value) or value < 0:
                    raise ModelError("config_invalid", "invalid model price")
        fields(self.data["apps"], ("model_id", "model_label", "provider"), "apps")
        for key, value in self.data["apps"].items():
            text(value, "apps." + key)

    def secret_path(self):
        reference = self.data["codex"]["api_key_ref"]
        return (self.path.parent / reference.split(":", 1)[1]).resolve()

    def secret(self):
        reference = self.data["codex"]["api_key_ref"]
        if reference is None:
            return None
        if reference.startswith("env:"):
            key = os.environ.get(reference[4:])
            if key is None:
                raise ModelError("config_missing", "model credential environment variable")
        else:
            path = self.secret_path()
            try:
                metadata = path.stat()
                if not stat.S_ISREG(metadata.st_mode) or stat.S_IMODE(metadata.st_mode) != 0o600:
                    raise ModelError("permission_denied", "model credential file requires mode 0600")
                if metadata.st_size > 65536:
                    raise ModelError("config_invalid", "model credential file too large")
                key = path.read_text().strip()
            except OSError:
                raise ModelError("config_missing", "model credential file") from None
        if not key or any(c in key for c in ";|\r\n"):
            raise ModelError("config_invalid", "empty or unsupported model credential encoding")
        return key

    def frozen_data(self):
        data = copy.deepcopy(self.data)
        reference = data["codex"]["api_key_ref"]
        if reference is not None and reference.startswith("file:"):
            data["codex"]["api_key_ref"] = "file:" + str(self.secret_path())
        return data

    def codex_runtime(self, require_pricing=False):
        selected = copy.deepcopy(self.data["codex"])
        if require_pricing and selected["pricing"] is None:
            raise ModelError("config_missing", "model pricing required before model calls")
        arguments = ["--model", selected["model"]]
        if selected["profile"] is not None:
            arguments += ["--profile", selected["profile"]]
        arguments += ["-c", "model_reasoning_effort=" + json.dumps(selected["reasoning_effort"])]
        environment = {}
        if selected["base_url"] is not None:
            overrides = {
                "model_provider": "flowsql_diagnosis",
                "model_providers.flowsql_diagnosis.name": "FlowSQL diagnosis endpoint",
                "model_providers.flowsql_diagnosis.base_url": selected["base_url"],
                "model_providers.flowsql_diagnosis.wire_api": "responses",
                "model_providers.flowsql_diagnosis.requires_openai_auth": False,
            }
            if selected["api_key_ref"] is not None:
                environment["FLOWSQL_DIAGNOSIS_API_KEY"] = self.secret()
                overrides["model_providers.flowsql_diagnosis.env_key"] = "FLOWSQL_DIAGNOSIS_API_KEY"
            for key, value in overrides.items():
                arguments += ["-c", key + "=" + json.dumps(value)]
        return selected, arguments, environment

    def apps_runtime(self):
        selected = copy.deepcopy(self.data["apps"])
        endpoint = self.data["codex"]
        if endpoint["base_url"] is None:
            return selected, None
        if selected["provider"] != "openai":
            raise ModelError("config_invalid", "custom base_url requires OpenAI Apps provider")
        provider = {
            "name": "flowsql_diagnosis", "protocol": "openai-compatible",
            "baseUrl": endpoint["base_url"], "apiKey": self.secret() or "",
            "modelIds": [selected["model_id"]], "useChatCompletions": False,
        }
        selected.update(
            model_label=selected["model_id"], model_id="custom:flowsql_diagnosis:" + selected["model_id"],
            provider="custom", base_url=endpoint["base_url"], custom_provider_name=provider["name"],
        )
        return selected, provider

    def probe(self, timeout=180):
        if type(timeout) is not int or not 1 <= timeout <= 180:
            raise ModelError("config_invalid", "probe timeout must be 1..180 seconds")
        selected = self.data["codex"]
        if selected["base_url"] is None:
            raise ModelError("config_missing", "probe requires explicit base_url")
        payload = {
            "model": selected["model"], "instructions": "Reply with OK only. Do not use tools.",
            "input": [{"role": "user", "content": [{"type": "input_text", "text": "Reply with OK only."}]}],
            "reasoning": {"effort": selected["reasoning_effort"]}, "store": False, "stream": True,
        }
        headers = {"Content-Type": "application/json", "Accept": "text/event-stream",
                   "User-Agent": "FlowSQL-model-connectivity-probe"}
        key = self.secret()
        if key is not None:
            headers["Authorization"] = "Bearer " + key
        url = selected["base_url"].rstrip("/") + "/responses"
        request = urllib.request.Request(url, data=json.dumps(payload).encode(), headers=headers, method="POST")
        started = time.monotonic()
        try:
            with urllib.request.build_opener(NoRedirect).open(request, timeout=min(20, timeout)) as response:
                if response.status != 200 or "text/event-stream" not in response.headers.get("Content-Type", ""):
                    raise ModelError("protocol_error", "expected HTTP 200 event stream")
                buffer = b""
                received = 0
                while True:
                    remaining = timeout - (time.monotonic() - started)
                    if remaining <= 0:
                        raise ModelError("model_timeout", "probe total time budget exhausted")
                    # CPython HTTPResponse exposes the live transport via its buffered reader.
                    # Set each single read to the remaining total budget as well as the I/O limit.
                    response.fp.raw._sock.settimeout(min(20, remaining))
                    chunk = response.read1(16384)
                    if not chunk:
                        break
                    received += len(chunk)
                    if received > 1024 * 1024:
                        raise ModelError("protocol_error", "probe response exceeds 1 MiB")
                    buffer += chunk
                    while b"\n" in buffer:
                        line, buffer = buffer.split(b"\n", 1)
                        if not line.startswith(b"data:") or line[5:].strip() == b"[DONE]":
                            continue
                        event = json.loads(line[5:].strip())
                        kind = event.get("type")
                        if kind in ("error", "response.failed", "response.incomplete"):
                            raise ModelError("model_failed", "provider did not complete probe")
                        if kind == "response.completed":
                            final = event["response"]
                            if final["status"] != "completed" or final["model"] != selected["model"]:
                                raise ModelError("protocol_error", "completed response model/status mismatch")
                            output = "".join(
                                part["text"] for item in final["output"] if item["type"] == "message"
                                for part in item["content"] if part["type"] == "output_text"
                            )
                            if output.strip() != "OK":
                                raise ModelError("model_failed", "probe did not return expected OK output")
                            usage = final.get("usage")
                            turns = []
                            if usage is not None:
                                usage = {"input_tokens": usage["input_tokens"], "output_tokens": usage["output_tokens"],
                                         "cached_input_tokens": usage.get("input_tokens_details", {}).get("cached_tokens", 0)}
                                if (any(type(n) is not int or n < 0 for n in usage.values())
                                        or usage["cached_input_tokens"] > usage["input_tokens"]):
                                    raise ModelError("protocol_error", "invalid provider token usage")
                                turns = [usage]
                            return {
                                "status": "passed", "http_status": 200, "endpoint": url,
                                "model": final["model"], "completed": True, "output": "OK", "usage": usage,
                                "elapsed_ms": round((time.monotonic() - started) * 1000),
                                "estimated_cost_usd": estimated_cost(turns, selected["pricing"]),
                                "pricing_basis": selected["pricing"]["basis"] if selected["pricing"] else None,
                                "cost": {"usd": None, "kind": "unknown"}, "redirects_followed": False,
                            }
        except urllib.error.HTTPError as error:
            category = "authentication_failed" if error.code == 401 else "gateway_rejected"
            error.close()
            raise ModelError(category, "HTTP " + str(error.code) + "; response body omitted") from None
        except (TimeoutError, OSError, urllib.error.URLError):
            raise ModelError("network_error", "model endpoint connection/read failed") from None
        except (json.JSONDecodeError, UnicodeDecodeError, KeyError, TypeError, AttributeError):
            raise ModelError("protocol_error", "invalid Responses event structure") from None
        raise ModelError("protocol_error", "stream ended without response.completed")


def estimated_cost(usage, pricing):
    if not usage or pricing is None:
        return None
    total = 0
    for turn in usage:
        uncached, cached, output = turn["input_tokens"], turn.get("cached_input_tokens", 0), turn["output_tokens"]
        assert all(type(n) is int and n >= 0 for n in (uncached, cached, output)), "invalid host token usage"
        assert cached <= uncached, "cached tokens exceed total input"
        total += ((uncached - cached) * pricing["input_usd"]
                  + cached * pricing["cached_input_usd"] + output * pricing["output_usd"])
    return round(total / 1000000, 8)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("command", choices=("validate", "probe", "codex"))
    parser.add_argument("--config", type=Path, default=DEFAULT_MODELS)
    parser.add_argument("--timeout", type=int, default=180)
    args, host_arguments = parser.parse_known_args()
    if host_arguments[:1] == ["--"]:
        host_arguments = host_arguments[1:]
    if args.command != "codex" and host_arguments:
        parser.error("unexpected arguments")
    try:
        config = ModelConfiguration(args.config)
        if args.command == "validate":
            result = {"status": "valid", "models": config.data}
        elif args.command == "probe":
            result = config.probe(args.timeout)
        else:
            _, arguments, environment = config.codex_runtime()
            return subprocess.run(["codex", *arguments, *host_arguments],
                                  env=dict(os.environ, **environment), check=False).returncode
        print(json.dumps(result, ensure_ascii=False, indent=2))
        return 0
    except ModelError as error:
        print(json.dumps({"status": "failed", "category": error.category, "detail": error.detail}), file=sys.stderr)
        return 1
    except OSError:
        print('{"status":"failed","category":"host_unavailable"}', file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
