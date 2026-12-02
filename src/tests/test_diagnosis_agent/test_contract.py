"""Behavior anchors for ownership, serial execution, durable replay and limits."""

import json
import tempfile
import unittest
from pathlib import Path

from flowsql_diagnosis_agent.config import Issue, Request
from flowsql_diagnosis_agent.store import Store


class ContractTest(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.path = Path(self.directory.name) / "state.sqlite"
        self.limits = {
            "sessions": 3,
            "messages": 3,
            "events": 8,
            "disk_bytes": 10485760,
        }
        self.store = Store(self.path, self.limits)
        self.request = Request(request_id="create", text="调查DNS")

    def tearDown(self):
        self.store.close()
        self.directory.cleanup()

    def test_owner_idempotency_and_conflict(self):
        session, replay = self.store.create("alice", self.request)
        self.assertFalse(replay)
        repeated, replay = self.store.create("alice", self.request)
        self.assertTrue(replay)
        self.assertEqual(session, repeated)
        with self.assertRaisesRegex(Issue, "REQUEST_CONFLICT"):
            self.store.create("alice", Request(request_id="create", text="different"))
        with self.assertRaisesRegex(Issue, "NOT_FOUND"):
            self.store.get("bob", session["session_id"])
        self.assertEqual(self.store.list("bob")["items"], [])

    def test_serial_replay_and_restart(self):
        session, _ = self.store.create("alice", self.request)
        sid, run = session["session_id"], session["run_id"]
        with self.assertRaisesRegex(Issue, "SESSION_BUSY"):
            self.store.start("alice", sid, Request(request_id="next", text="followup"))
        self.store.close()
        self.store = Store(self.path, self.limits)
        self.store.recover()
        self.assertEqual(self.store.get("alice", sid)["state"], "interrupted")
        with self.assertRaisesRegex(Issue, "EXPLICIT_CONTINUE_REQUIRED"):
            self.store.start("alice", sid, Request(request_id="next", text="followup"))
        continued, replay = self.store.start(
            "alice", sid, Request(request_id="resume", text="继续"), "continue"
        )
        self.assertFalse(replay)
        self.assertNotEqual(run, continued["run_id"])
        self.assertEqual(
            self.store.start(
                "alice", sid, Request(request_id="resume", text="继续"), "continue"
            )[1],
            True,
        )
        with self.assertRaisesRegex(Issue, "STALE_RUN"):
            self.store.update("alice", sid, run, state="completed")

    def test_retention_cursor_and_capacity(self):
        session, _ = self.store.create("alice", self.request)
        for _ in range(10):
            self.store.update(
                "alice", session["session_id"], session["run_id"], state="running"
            )
        with self.assertRaisesRegex(Issue, "RESYNC_REQUIRED"):
            self.store.events("alice", session["session_id"], 0)
        events = self.store.events("alice", session["session_id"], 3)
        self.assertEqual([e["sequence"] for e in events], list(range(4, 12)))
        self.assertNotIn("token", json.dumps(events))
        self.limits["disk_bytes"] = 1
        with self.assertRaisesRegex(Issue, "STORAGE_LIMIT"):
            self.store.create("bob", Request(request_id="new", text="q"))

    def test_unbound_source_projection_preserves_optional_context(self):
        from flowsql_diagnosis_agent.runtime import model_result

        source = {
            "description": {
                "fields": [],
                "semantics": {
                    "context": {"editor_fields": {}},
                    "structure": {},
                    "description": {"state": "missing"},
                },
            }
        }
        projected = model_result("describe_source", source)
        self.assertNotIn(
            "reference_context", projected["description"]["semantics"]["context"]
        )
        self.assertEqual(
            source["description"]["semantics"]["context"], {"editor_fields": {}}
        )

    def test_ingress(self):
        for value in [
            {"request_id": "x", "text": ""},
            {"request_id": "x", "text": "q", "principal": "bob"},
            {"request_id": "x", "text": "q", "context": {"scopes": {"a": {}}}},
            {
                "request_id": "x",
                "text": "q",
                "context": {
                    "scopes": {
                        "a": {
                            "source_ref": {"source_id": "a", "source_revision": "r"},
                            "npm_run_id": "run",
                            "filters": [
                                {
                                    "fid": "f",
                                    "rule": {"type": "expression", "value": "1=1"},
                                }
                            ],
                        }
                    }
                },
            },
        ]:
            with self.assertRaises(ValueError):
                Request(**value)


if __name__ == "__main__":
    unittest.main()
