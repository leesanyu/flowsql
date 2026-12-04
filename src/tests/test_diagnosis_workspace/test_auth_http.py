"""Real framework/F1/F2/Agent and host proxy cookie delegation; no paid model."""

import http.cookiejar
import json
import os
import sys
import urllib.error
import urllib.request
from pathlib import Path

from fixture import ROOT, Fixture


class Browser:
    def __init__(self, fixture):
        self.fixture = fixture
        self.cookies = http.cookiejar.CookieJar()
        self.opener = urllib.request.build_opener(
            urllib.request.ProxyHandler({}),
            urllib.request.HTTPCookieProcessor(self.cookies),
        )

    def request(self, path, body=None, *, base="web", origin=True, headers=None):
        endpoint = self.fixture.url(base)
        values = {"Content-Type": "application/json"}
        if body is not None and origin:
            values["Origin"] = endpoint if origin is True else origin
        values.update(headers or {})
        request = urllib.request.Request(
            endpoint + path, None if body is None else json.dumps(body).encode(), values
        )
        try:
            response = self.opener.open(request, timeout=45)
        except urllib.error.HTTPError as error:
            response = error
        with response:
            payload = response.read()
            for secret in [
                *self.fixture.tokens.values(),
                *self.fixture.login_secrets.values(),
            ]:
                assert secret.encode() not in payload, (
                    "upstream/login secret appeared in public response"
                )
            return response.status, json.loads(payload), response.headers

    def login(self, name="alice", **kwargs):
        return self.request(
            "/workspace/login",
            {"principal": name, "secret": self.fixture.login_secrets[name]},
            **kwargs,
        )


def main():
    output = Path(sys.argv[1]).resolve()
    evidence = (
        ROOT
        / "evidence/diagnosis-agent-experience/auth-http"
        / os.environ.get("FLOWSQL_TEST_RUN_ID", "local")
    )
    with Fixture(output, evidence) as fixture:
        alice, bob, anonymous = Browser(fixture), Browser(fixture), Browser(fixture)
        for base in ("workspace", "web"):
            status, bootstrap, _ = alice.request("/workspace/bootstrap", base=base)
            assert status == 200 and bootstrap["auth_state"] == "login_required"
            assert bootstrap["domains"] == [] and bootstrap["capabilities"] == []
            assert alice.request("/agent/sessions", base=base)[0] == 401
            assert alice.request("/workspace/sources", {}, base=base)[0] == 401
            assert (
                alice.request(
                    "/workspace/sources",
                    {},
                    base=base,
                    headers={"Authorization": "Bearer " + fixture.tokens["alice"]},
                )[0]
                == 401
            )
        assert alice.login(origin=False)[0] == 403
        assert alice.login(origin="https://evil.example")[0] == 403
        assert (
            alice.request("/workspace/login", {"principal": "alice", "secret": "bad"})[
                0
            ]
            == 401
        )
        status, body, headers = alice.login()
        assert status == 200 and body["principal"]["display_name"] == "Alice"
        assert body["principal"]["id"] == "alice"
        assert (
            "HttpOnly" in headers["Set-Cookie"]
            and "SameSite=Lax" in headers["Set-Cookie"]
        )
        assert len(alice.cookies) == 1
        for base in ("workspace", "web"):
            status, bootstrap, _ = alice.request("/workspace/bootstrap", base=base)
            assert status == 200 and bootstrap["auth_state"] == "authenticated"
            assert (
                len(bootstrap["domains"]) == 1
                and bootstrap["services"]["data"]["source_count"] == 1
            )
            assert bootstrap["services"]["agent"]["state"] == "unavailable"
            assert (
                "read_reports" in bootstrap["capabilities"]
                and "investigate" not in bootstrap["capabilities"]
            )
        assert alice.request("/workspace/sources", {}, origin=False)[0] == 403
        assert (
            alice.request("/workspace/sources", {}, origin="http://evil.example")[0]
            == 403
        )
        assert (
            alice.request(
                "/workspace/sources", {}, base="workspace", origin=fixture.url("web")
            )[0]
            == 403
        )
        status, sources, _ = alice.request(
            "/workspace/sources",
            {},
            headers={"Authorization": "Bearer " + fixture.tokens["bob"]},
        )
        assert status == 200 and len(sources["sources"]) == 1
        assert bob.login("bob")[0] == 200
        assert bob.request("/workspace/sources", {})[1]["sources"] == []
        assert (
            bob.request(
                "/workspace/describe",
                {"source_ref": sources["sources"][0]["source_ref"]},
            )[0]
            == 403
        )
        assert (
            bob.request("/workspace/bootstrap")[1]["services"]["data"]["source_count"]
            == 0
        )
        assert (
            alice.request(
                "/data-access/call",
                {"name": "list_artifacts", "arguments": {"kind": "report"}},
            )[0]
            == 200
        )
        assert (
            alice.request("/data-access/call", {"name": "query", "arguments": {}})[0]
            == 403
        )
        fixture.start_agent()
        status, bootstrap, _ = alice.request("/workspace/bootstrap")
        assert status == 200 and bootstrap["services"]["agent"]["state"] == "ready"
        assert (
            "investigate" in bootstrap["capabilities"]
            and "skills" in bootstrap["capabilities"]
        )
        assert alice.request("/agent/skills")[0] == 200
        # A completed session inserted through the real store is enough to verify
        # principal isolation without running even the deterministic model.
        import sqlite3

        with sqlite3.connect(fixture.root / "agent.sqlite") as db:
            document = {
                "session_id": "owned",
                "principal": "alice",
                "created_at": "2026-12-04",
                "updated_at": "2026-12-04",
                "messages": [],
                "state": "completed",
            }
            db.execute(
                "INSERT INTO sessions VALUES(?,?,?)",
                ("owned", "alice", json.dumps(document)),
            )
        assert any(
            s["session_id"] == "owned"
            for s in alice.request("/agent/sessions")[1]["items"]
        )
        assert not bob.request("/agent/sessions")[1]["items"]
        assert bob.request("/agent/sessions/owned")[0] == 404
        assert (
            anonymous.request(
                "/agent/sessions",
                headers={"Authorization": "Bearer " + fixture.tokens["agent"]},
            )[0]
            == 401
        )
        saved_cookie = next(iter(alice.cookies)).value
        assert alice.request("/workspace/logout", {})[0] == 200
        assert (
            alice.request("/workspace/bootstrap")[1]["auth_state"] == "login_required"
        )
        assert (
            anonymous.request(
                "/agent/sessions",
                headers={"Cookie": "flowsql_diagnosis_session=" + saved_cookie},
            )[0]
            == 401
        )
        assert bob.request("/workspace/bootstrap")[1]["auth_state"] == "authenticated"
    with Fixture(output, evidence / "unconfigured", workspace_auth=False) as fixture:
        browser = Browser(fixture)
        assert (
            browser.request("/workspace/bootstrap")[1]["auth_state"] == "setup_required"
        )
        assert browser.login()[0] == 503
    print(
        "PASS real workspace/host login, delegation, capabilities, cookie restoration/logout and isolation"
    )


if __name__ == "__main__":
    main()
