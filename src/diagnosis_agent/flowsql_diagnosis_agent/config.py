"""Deployment and external request contracts. Credentials never enter the ledger."""

from __future__ import annotations

import json
import math
import os
import re
from dataclasses import dataclass
from pathlib import Path
from urllib.parse import urlsplit

from pydantic import BaseModel, ConfigDict, Field, field_validator


def validate_filters(filters):
    if not isinstance(filters, list) or len(filters) > 256:
        raise ValueError("invalid scope filters")
    for item in filters:
        if not isinstance(item, dict):
            raise ValueError("invalid scope filter")  # noqa: TRY004 -- Pydantic ingress validation
        if "op" in item:
            if (
                set(item) != {"op", "filters"}
                or item["op"] not in {"and", "or"}
                or not item["filters"]
            ):
                raise ValueError("invalid filter group")
            validate_filters(item["filters"])
            continue
        if (
            set(item) != {"fid", "rule"}
            or not isinstance(item["fid"], str)
            or not item["fid"]
        ):
            raise ValueError("invalid scope field")
        rule = item["rule"]
        if not isinstance(rule, dict) or set(rule) - {"type", "op", "value"}:
            raise ValueError("invalid scope rule")
        kind = rule.get("type")
        if kind not in {
            "comparison",
            "range",
            "one of",
            "not in",
            "is null",
            "is not null",
        }:
            raise ValueError("unsupported scope rule")
        if kind == "comparison" and rule.get("op") not in {
            "eq",
            "ne",
            "lt",
            "lte",
            "gt",
            "gte",
        }:
            raise ValueError("invalid comparison")
        if kind in {"range", "one of", "not in"} and not isinstance(
            rule.get("value"), list
        ):
            raise ValueError("invalid set or range")
        if kind == "range" and len(rule["value"]) != 2:
            raise ValueError("invalid range")
        if kind not in {"is null", "is not null"} and "value" not in rule:
            raise ValueError("missing filter value")
        values = rule.get("value", [])
        values = values if isinstance(values, list) else [values]
        if len(values) > 1024 or any(
            type(v) not in {str, int, float, bool, type(None)} for v in values
        ):
            raise ValueError("invalid filter values")


class Issue(Exception):
    def __init__(self, code: str, status: int = 409, details=None):
        self.code, self.status, self.details = code, status, details
        super().__init__(code)


class Request(BaseModel):
    model_config = ConfigDict(extra="forbid", strict=True)
    request_id: str = Field(pattern=r"^[A-Za-z0-9_.:-]{1,128}$")
    text: str = Field(min_length=1, max_length=16384)
    context: dict | None = None

    @field_validator("context")
    @classmethod
    def context_limit(cls, value):
        if value is not None and len(json.dumps(value).encode()) > 32768:
            raise ValueError("context exceeds 32 KiB")
        if value is not None:
            scopes = value.get("scopes", {})
            if not isinstance(scopes, dict) or len(scopes) > 16:
                raise ValueError("invalid scopes")
            for scope in scopes.values():
                if not isinstance(scope, dict) or not isinstance(
                    scope.get("source_ref"), dict
                ):
                    raise ValueError("scope requires source_ref")  # noqa: TRY004 -- Pydantic ingress validation
                if set(scope["source_ref"]) != {"source_id", "source_revision"} or any(
                    not isinstance(v, str) or not v
                    for v in scope["source_ref"].values()
                ):
                    raise ValueError("invalid source_ref")
                if (
                    not isinstance(scope.get("npm_run_id"), str)
                    or not scope["npm_run_id"]
                ):
                    raise ValueError("scope requires npm_run_id")
                validate_filters(scope.get("filters", []))
                ids = scope.get("dns_ids", [])
                if not isinstance(ids, list) or any(
                    type(v) is not int or not 0 <= v <= 65535 for v in ids
                ):
                    raise ValueError("invalid dns_ids")
        return value


def credential(name):
    value = os.environ.get(name, "")
    if not 32 <= len(value) <= 256 or any(ord(c) < 33 or ord(c) > 126 for c in value):
        raise Issue("CREDENTIAL_UNAVAILABLE", 503)
    return value


@dataclass(frozen=True)
class Binding:
    principal: str
    token_env: str
    upstream_token_env: str


@dataclass(frozen=True)
class Configuration:
    host: str
    port: int
    upstream_url: str
    models: Path
    state_path: Path
    bindings: tuple[Binding, ...]
    budget: dict
    limits: dict
    data_policy: str

    @classmethod
    def load(cls, path):
        path = Path(path).resolve()
        value = json.loads(path.read_text())
        expected = {
            "host",
            "port",
            "upstream_url",
            "models",
            "state_path",
            "bindings",
            "budget",
            "limits",
            "data_policy",
        }
        if not isinstance(value, dict) or set(value) != expected:
            raise ValueError("invalid agent configuration fields")
        url = urlsplit(value["upstream_url"])
        if (
            url.scheme not in ("http", "https")
            or not url.hostname
            or url.username
            or url.password
            or url.query
            or url.fragment
        ):
            raise ValueError("invalid upstream_url")
        if (
            type(value["port"]) is not int
            or not 1 <= value["port"] <= 65535
            or not isinstance(value["host"], str)
        ):
            raise ValueError("invalid listening endpoint")
        bindings = []
        tokens, principals = set(), set()
        if (
            not isinstance(value["bindings"], list)
            or not 1 <= len(value["bindings"]) <= 64
        ):
            raise ValueError("one to 64 bindings required")
        for item in value["bindings"]:
            if set(item) != {"principal", "token_env", "upstream_token_env"}:
                raise ValueError("invalid binding fields")
            if (
                not isinstance(item["principal"], str)
                or not 1 <= len(item["principal"]) <= 128
                or item["principal"] in principals
            ):
                raise ValueError("invalid principal")
            for field in ("token_env", "upstream_token_env"):
                if not isinstance(item[field], str) or not re.fullmatch(
                    "[A-Za-z_][A-Za-z0-9_]*", item[field]
                ):
                    raise ValueError("credential must reference environment")
                token = credential(item[field])
                if token in tokens:
                    raise ValueError("reused credential")
                tokens.add(token)
            principals.add(item["principal"])
            bindings.append(Binding(**item))
        budget = value["budget"]
        ranges = {
            "seconds": (1, 1800),
            "tool_calls": (1, 256),
            "model_calls": (1, 128),
            "output_tokens": (1, 32768),
            "context_bytes": (1024, 1000000),
            "estimated_usd": (0.001, 100),
        }
        if not isinstance(budget, dict) or set(budget) != set(ranges):
            raise ValueError("invalid budget")
        for name, (low, high) in ranges.items():
            number = budget[name]
            if (
                type(number) not in (int, float)
                or not math.isfinite(number)
                or not low <= number <= high
                or (name != "estimated_usd" and type(number) is not int)
            ):
                raise ValueError("invalid budget " + name)
        limits = value["limits"]
        bounds = {
            "sessions": (1, 10000),
            "messages": (1, 256),
            "events": (8, 10000),
            "disk_bytes": (1048576, 10737418240),
        }
        if (
            not isinstance(limits, dict)
            or set(limits) != set(bounds)
            or any(
                type(limits[k]) is not int or not a <= limits[k] <= b
                for k, (a, b) in bounds.items()
            )
        ):
            raise ValueError("invalid retention limits")
        if (
            not isinstance(value["data_policy"], str)
            or not value["data_policy"].strip()
        ):
            raise ValueError("explicit model data policy required")
        for key in ("models", "state_path"):
            if not isinstance(value[key], str) or not value[key]:
                raise ValueError("invalid path")
        return cls(
            value["host"],
            value["port"],
            value["upstream_url"].rstrip("/"),
            (path.parent / value["models"]).resolve(),
            (path.parent / value["state_path"]).resolve(),
            tuple(bindings),
            budget,
            limits,
            value["data_policy"],
        )
