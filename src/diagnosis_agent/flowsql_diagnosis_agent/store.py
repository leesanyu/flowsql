"""Single-instance SQLite ledger, distinct from the runtime's private checkpoints."""

from __future__ import annotations

import hashlib
import json
import sqlite3
import time
import uuid
from pathlib import Path

from .config import Issue

ACTIVE = {"queued", "running", "cancelling"}


def encode(value):
    return json.dumps(
        value,
        ensure_ascii=False,
        sort_keys=True,
        separators=(",", ":"),
        allow_nan=False,
    )


def fingerprint(value):
    return hashlib.sha256(encode(value).encode()).hexdigest()


class Store:
    def __init__(self, path, limits):
        self.path, self.limits = Path(path), limits
        self.path.parent.mkdir(parents=True, exist_ok=True)
        self.db = sqlite3.connect(self.path)
        self.db.row_factory = sqlite3.Row
        self.db.executescript("""
            PRAGMA journal_mode=WAL;
            CREATE TABLE IF NOT EXISTS sessions(id TEXT PRIMARY KEY, principal TEXT, document TEXT);
            CREATE TABLE IF NOT EXISTS requests(principal TEXT, scope TEXT, request_id TEXT, digest TEXT, sid TEXT, run_id TEXT, PRIMARY KEY(principal,scope,request_id));
            CREATE TABLE IF NOT EXISTS events(sid TEXT, sequence INTEGER, document TEXT, PRIMARY KEY(sid,sequence));
            CREATE TABLE IF NOT EXISTS operations(sid TEXT, run_id TEXT, call_id TEXT, alias TEXT, tool TEXT, arguments TEXT, state TEXT, result TEXT, PRIMARY KEY(sid,run_id,call_id));
        """)
        self.db.commit()

    def capacity(self):
        used = sum(
            p.stat().st_size
            for p in self.path.parent.glob(self.path.name + "*")
            if p.is_file()
        )
        if used >= self.limits["disk_bytes"]:
            raise Issue("STORAGE_LIMIT", 413)

    def get(self, principal, sid):
        row = self.db.execute(
            "SELECT document FROM sessions WHERE id=? AND principal=?", (sid, principal)
        ).fetchone()
        if row is None:
            raise Issue("NOT_FOUND", 404)
        return json.loads(row[0])

    def put(self, session):
        self.db.execute(
            "UPDATE sessions SET document=? WHERE id=?",
            (encode(session), session["session_id"]),
        )

    def event(self, session, kind, data):
        session["last_sequence"] += 1
        event = {
            "session_id": session["session_id"],
            "run_id": session["run_id"],
            "sequence": session["last_sequence"],
            "type": kind,
            "data": data,
        }
        self.db.execute(
            "INSERT INTO events VALUES(?,?,?)",
            (session["session_id"], event["sequence"], encode(event)),
        )
        self.db.execute(
            "DELETE FROM events WHERE sid=? AND sequence<=?",
            (session["session_id"], event["sequence"] - self.limits["events"]),
        )
        self.put(session)
        return event

    def lookup_request(self, principal, scope, request_id, digest):
        row = self.db.execute(
            "SELECT * FROM requests WHERE principal=? AND scope=? AND request_id=?",
            (principal, scope, request_id),
        ).fetchone()
        if row is not None and row["digest"] != digest:
            raise Issue("REQUEST_CONFLICT")
        return row

    def create(self, principal, request):
        digest = fingerprint(request.model_dump())
        previous = self.lookup_request(principal, "create", request.request_id, digest)
        if previous:
            return self.get(principal, previous["sid"]), True
        self.capacity()
        if (
            self.db.execute("SELECT count(*) FROM sessions").fetchone()[0]
            >= self.limits["sessions"]
        ):
            raise Issue("SESSION_LIMIT", 413)
        sid = uuid.uuid4().hex
        session = {
            "session_id": sid,
            "principal": principal,
            "state": "waiting_input",
            "run_id": None,
            "context": {},
            "context_revision": 0,
            "last_sequence": 0,
            "pending_input": None,
            "artifacts": [],
            "usage": {},
            "messages": [],
            "error": None,
            "created_at": time.time(),
        }
        with self.db:
            self.db.execute(
                "INSERT INTO sessions VALUES(?,?,?)", (sid, principal, encode(session))
            )
            self.db.execute(
                "INSERT INTO requests VALUES(?,?,?,?,?,?)",
                (principal, "create", request.request_id, digest, sid, None),
            )
            session, _ = self._start(session, request, "message")
        return session, False

    def start(self, principal, sid, request, action="message"):
        session = self.get(principal, sid)
        with self.db:
            return self._start(session, request, action)

    def _start(self, session, request, action):
        scope = session["session_id"] + ":" + action
        digest = fingerprint(request.model_dump())
        previous = self.lookup_request(
            session["principal"], scope, request.request_id, digest
        )
        if previous:
            return session, True
        if session["state"] in ACTIVE:
            raise Issue("SESSION_BUSY")
        if (
            session["state"] in {"interrupted", "authorization_required"}
            and action != "continue"
        ):
            raise Issue("EXPLICIT_CONTINUE_REQUIRED")
        if len(session["messages"]) >= self.limits["messages"]:
            raise Issue("MESSAGE_LIMIT", 413)
        self.capacity()
        run = uuid.uuid4().hex
        session.update(
            state="queued", run_id=run, pending_input=None, error=None, usage={}
        )
        if request.context is not None:
            session["context"] = request.context
            session["context_revision"] += 1
        session["messages"].append(
            {
                "request_id": request.request_id,
                "run_id": run,
                "text": request.text,
                "answer": None,
            }
        )
        self.db.execute(
            "INSERT INTO requests VALUES(?,?,?,?,?,?)",
            (
                session["principal"],
                scope,
                request.request_id,
                digest,
                session["session_id"],
                run,
            ),
        )
        self.event(
            session,
            "RUN_STARTED",
            {"state": "queued", "context_revision": session["context_revision"]},
        )
        return session, False

    def list(self, principal, after="", limit=20):
        rows = self.db.execute(
            "SELECT document FROM sessions WHERE principal=? AND id>? ORDER BY id LIMIT ?",
            (principal, after, limit + 1),
        ).fetchall()
        items = [json.loads(row[0]) for row in rows[:limit]]
        return {
            "items": items,
            "next_cursor": items[-1]["session_id"] if len(rows) > limit else None,
        }

    def events(self, principal, sid, after):
        session = self.get(principal, sid)
        minimum = max(0, session["last_sequence"] - self.limits["events"])
        if not minimum <= after <= session["last_sequence"]:
            raise Issue("RESYNC_REQUIRED")
        return [
            json.loads(r[0])
            for r in self.db.execute(
                "SELECT document FROM events WHERE sid=? AND sequence>? ORDER BY sequence",
                (sid, after),
            )
        ]

    def update(self, principal, sid, run, **values):
        session = self.get(principal, sid)
        if session["run_id"] != run:
            raise Issue("STALE_RUN")
        with self.db:
            session.update(values)
            self.event(
                session,
                "CUSTOM",
                {"name": "investigation_state", "state": session["state"]},
            )
        return session

    def recover(self):
        rows = self.db.execute("SELECT principal,id FROM sessions").fetchall()
        for row in rows:
            session = self.get(row["principal"], row["id"])
            if session["state"] in ACTIVE:
                self.update(
                    row["principal"],
                    row["id"],
                    session["run_id"],
                    state="interrupted",
                    error="PROCESS_INTERRUPTED",
                )

    def operations(self, sid, unfinished=False):
        rows = self.db.execute(
            "SELECT * FROM operations WHERE sid=? ORDER BY rowid", (sid,)
        ).fetchall()
        return [
            dict(row)
            for row in rows
            if not unfinished or row["state"] in {"prepared", "unknown", "running"}
        ]

    def close(self):
        self.db.close()
