"""Single-instance SQLite ledger, distinct from the runtime's private checkpoints."""

from __future__ import annotations

import hashlib
import json
import sqlite3
import time
import uuid
from datetime import UTC, datetime
from pathlib import Path

from .config import Issue

ACTIVE = {"queued", "running", "pausing", "cancelling"}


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
            CREATE TABLE IF NOT EXISTS operations(sid TEXT, run_id TEXT, call_id TEXT, alias TEXT, tool TEXT, arguments TEXT, state TEXT, result TEXT, context_revision INTEGER, PRIMARY KEY(sid,run_id,call_id));
            CREATE TABLE IF NOT EXISTS activities(sid TEXT, activity_id TEXT, sequence INTEGER, activity_key TEXT, document TEXT, PRIMARY KEY(sid,activity_id), UNIQUE(sid,sequence));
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

    def activity(
        self,
        session,
        key,
        kind,
        status,
        title,
        purpose="",
        references=None,
        details=None,
        *,
        run_id=None,
        context_revision=None,
    ):
        assert kind in {
            "plan",
            "skill",
            "tool",
            "evidence",
            "finding",
            "question",
            "control",
        }
        assert status in {
            "queued",
            "running",
            "completed",
            "failed",
            "cancelled",
            "interrupted",
        }
        self.capacity()
        run = session["run_id"] if run_id is None else run_id
        identity = fingerprint({"run_id": run, "key": key})
        row = self.db.execute(
            "SELECT document FROM activities WHERE sid=? AND activity_id=?",
            (session["session_id"], identity),
        ).fetchone()
        now = datetime.now(UTC)
        if row:
            activity = json.loads(row[0])
        else:
            session["activity_sequence"] += 1
            activity = {
                "activity_id": identity,
                "run_id": run,
                "sequence": session["activity_sequence"],
                "occurred_at": now.isoformat(),
                "started_at": now.isoformat(),
                "context_revision": session["context_revision"]
                if context_revision is None
                else context_revision,
                "references": [],
                "details": {},
            }
        previous_status = activity.get("status")
        activity.update(
            kind=kind,
            status=status,
            title=title,
            purpose=purpose,
            updated_at=now.isoformat(),
        )
        for reference in references or []:
            if reference not in activity["references"]:
                activity["references"].append(reference)
        if details is not None:
            activity["details"].update(details)
        terminal = status in {"completed", "failed", "cancelled", "interrupted"}
        ended = (
            activity.get("ended_at") if previous_status == status and terminal else None
        )
        activity["ended_at"] = (ended or now.isoformat()) if terminal else None
        elapsed_until = (
            datetime.fromisoformat(activity["ended_at"]) if terminal else now
        )
        activity["duration_ms"] = (
            max(
                0,
                int(
                    (
                        elapsed_until - datetime.fromisoformat(activity["started_at"])
                    ).total_seconds()
                    * 1000
                ),
            )
            if terminal
            else None
        )
        document = encode(activity)
        if len(document.encode()) > 65536:
            raise Issue("ACTIVITY_LIMIT", 413)
        self.db.execute(
            "INSERT INTO activities VALUES(?,?,?,?,?) ON CONFLICT(sid,activity_id) DO UPDATE SET document=excluded.document",
            (session["session_id"], identity, activity["sequence"], key, document),
        )
        self.event(session, "ACTIVITY_UPDATED", {"activity": activity})
        return activity

    def question(self, session, key, text, reason, options=None, kind="clarification"):
        identity = fingerprint({"run_id": session["run_id"], "question_key": key})
        question = {
            "question_id": identity,
            "text": text,
            "reason": reason,
            "options": options or [],
            "kind": kind,
        }
        self.activity(
            session,
            "question:" + identity,
            "question",
            "completed",
            text,
            reason,
            details={"question": question, "answered": False},
        )
        return question

    def activities(self, principal, sid, after=0, limit=50):
        session = self.get(principal, sid)
        if not 0 <= after <= session["activity_sequence"]:
            raise Issue("INVALID_CURSOR", 400)
        rows = self.db.execute(
            "SELECT document FROM activities WHERE sid=? AND sequence>? ORDER BY sequence LIMIT ?",
            (sid, after, limit + 1),
        ).fetchall()
        items = [json.loads(row[0]) for row in rows[:limit]]
        return {
            "items": items,
            "next_cursor": items[-1]["sequence"] if len(rows) > limit else None,
            "last_sequence": session["last_sequence"],
        }

    def create(self, principal, request, context):
        digest = fingerprint(request.model_dump())
        previous = self.lookup_request(principal, "create", request.request_id, digest)
        if previous:
            return self.get(principal, previous["sid"]), True
        if request.reply_to_question_id is not None:
            raise Issue("QUESTION_NOT_PENDING", 409)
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
            "context": context,
            "context_revision": context["revision"],
            "last_sequence": 0,
            "activity_sequence": 0,
            "pending_input": None,
            "artifacts": [],
            "usage": {},
            "messages": [],
            "requested_skill_ids": request.requested_skill_ids or [],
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
            session, _ = self._start(session, request, "message", context)
        return session, False

    @staticmethod
    def pending_messages(session):
        return [
            item
            for item in session["messages"]
            if item["application_status"] == "accepted"
        ]

    def enqueue(self, principal, sid, request):
        session = self.get(principal, sid)
        scope = sid + ":message"
        digest = fingerprint(request.model_dump())
        identity = fingerprint(
            {"session_id": sid, "action": "message", "request_id": request.request_id}
        )
        if self.lookup_request(principal, scope, request.request_id, digest):
            return session, True, identity
        if request.expected_context_revision != session["context_revision"]:
            raise Issue("CONTEXT_CONFLICT")
        if session["state"] not in {"queued", "running", "pausing", "paused"}:
            raise Issue("SESSION_NOT_ACCEPTING")
        if request.reply_to_question_id is not None:
            raise Issue("QUESTION_NOT_PENDING")
        if len(session["messages"]) >= self.limits["messages"]:
            raise Issue("MESSAGE_LIMIT", 413)
        self.capacity()
        message = {
            "message_id": identity,
            "request_id": request.request_id,
            "action": "message",
            "run_id": session["run_id"],
            "text": request.text,
            "answer": None,
            "reply_to_question_id": None,
            "application_status": "accepted",
            "applied_context_revision": None,
            "input": request.model_dump(),
        }
        with self.db:
            session["messages"].append(message)
            self.db.execute(
                "INSERT INTO requests VALUES(?,?,?,?,?,?)",
                (principal, scope, request.request_id, digest, sid, session["run_id"]),
            )
            self.activity(
                session,
                "message:" + identity,
                "control",
                "queued",
                "补充已接收，待应用",
                "在当前步骤结束后的调度边界应用",
                details={
                    "message_id": identity,
                    "application_status": "accepted",
                    "text": request.text,
                },
            )
            self.event(session, "MESSAGE_ACCEPTED", {"message_id": identity})
        return session, False, identity

    def resolve_message(self, principal, sid, run, identity, context=None, error=None):
        session = self.get(principal, sid)
        if session["run_id"] != run:
            raise Issue("STALE_RUN")
        message = next(
            item for item in session["messages"] if item["message_id"] == identity
        )
        if message["application_status"] != "accepted":
            return message
        if self.pending_messages(session)[0]["message_id"] != identity:
            raise Issue("MESSAGE_ORDER_CONFLICT")
        if (
            context is not None
            and context["revision"] != session["context_revision"] + 1
        ):
            raise Issue("CONTEXT_CONFLICT")
        with self.db:
            message["application_status"] = "rejected" if error else "applied"
            message["application_run_id"] = run
            if error:
                message["error"] = error
            else:
                assert context is not None
                session["context"] = context
                session["context_revision"] = context["revision"]
                message["applied_context_revision"] = context["revision"]
                skills = message["input"]["requested_skill_ids"]
                if skills is not None:
                    session["requested_skill_ids"] = skills
            details = {
                "message_id": identity,
                "application_status": message["application_status"],
                "applied_context_revision": message["applied_context_revision"],
                "error": error,
            }
            self.activity(
                session,
                "message:" + identity,
                "control",
                "failed" if error else "completed",
                "补充未应用" if error else "补充已应用",
                "保持每次查询的关注范围可核对",
                details=details,
                run_id=message["run_id"],
            )
            self.event(
                session, "MESSAGE_REJECTED" if error else "MESSAGE_APPLIED", details
            )
        return message

    def apply_message(self, principal, sid, run, identity, context):
        return self.resolve_message(principal, sid, run, identity, context=context)

    def reject_message(self, principal, sid, run, identity, error):
        return self.resolve_message(principal, sid, run, identity, error=error)

    def cancel_messages(self, session):
        for message in self.pending_messages(session):
            message.update(application_status="cancelled", error="CANCELLED_BY_USER")
            self.activity(
                session,
                "message:" + message["message_id"],
                "control",
                "cancelled",
                "补充已取消",
                "本次运行已由用户取消，未改变关注范围",
                details={
                    "message_id": message["message_id"],
                    "application_status": "cancelled",
                },
                run_id=message["run_id"],
            )
            self.event(
                session, "MESSAGE_CANCELLED", {"message_id": message["message_id"]}
            )

    def control(self, principal, sid, action, request):
        assert action in {"pause", "cancel"}
        session = self.get(principal, sid)
        scope, digest = sid + ":" + action, fingerprint(request.model_dump())
        if self.lookup_request(principal, scope, request.request_id, digest):
            return session, True
        if request.expected_context_revision != session["context_revision"]:
            raise Issue("CONTEXT_CONFLICT")
        state = session["state"]
        if action == "pause":
            if state not in {"queued", "running", "pausing", "paused"}:
                raise Issue("INVALID_CONTROL_STATE")
            state = "paused" if state == "paused" else "pausing"
        elif state == "interrupted" or (
            state not in ACTIVE and self.operations(sid, unfinished=True)
        ):
            raise Issue("RECONCILIATION_REQUIRED")
        elif state in ACTIVE:
            state = "cancelling"
        elif state in {"paused", "waiting_input", "authorization_required"}:
            state = "cancelled"
        self.capacity()
        with self.db:
            self.db.execute(
                "INSERT INTO requests VALUES(?,?,?,?,?,?)",
                (principal, scope, request.request_id, digest, sid, session["run_id"]),
            )
            session["state"] = state
            if state == "cancelled":
                session["pending_input"] = None
            if action == "cancel":
                self.cancel_messages(session)
            self.activity(
                session,
                action + ":" + request.request_id,
                "control",
                "queued" if state in {"pausing", "cancelling"} else "completed",
                "已暂停"
                if state == "paused"
                else "已取消"
                if state == "cancelled"
                else "运行已结束"
                if state not in ACTIVE
                else "已请求暂停"
                if action == "pause"
                else "已请求取消",
                "先核对当前步骤及已发送操作",
                details={
                    "control_action": action,
                    "request_id": request.request_id,
                    "state": state,
                },
            )
            if state not in ACTIVE:
                self.finish_controls(session, state)
            self.event(
                session, "CUSTOM", {"name": "investigation_state", "state": state}
            )
        return session, False

    def finish_controls(self, session, state):
        for row in self.db.execute(
            "SELECT activity_key,document FROM activities WHERE sid=?",
            (session["session_id"],),
        ).fetchall():
            activity = json.loads(row["document"])
            action = activity["details"].get("control_action")
            if action is None or activity["run_id"] != session["run_id"]:
                continue
            if activity["status"] in {"queued", "running"}:
                completed = (action == "pause" and state == "paused") or (
                    action == "cancel" and state == "cancelled"
                )
                self.activity(
                    session,
                    row["activity_key"],
                    "control",
                    "completed"
                    if completed
                    else "cancelled"
                    if state == "cancelled"
                    else "interrupted",
                    "已暂停"
                    if completed and action == "pause"
                    else "已取消"
                    if completed
                    else "控制请求未按原意完成",
                    activity["purpose"],
                    details={"state": state},
                )

    def start(self, principal, sid, request, action="message", context=None):
        session = self.get(principal, sid)
        if self.lookup_request(
            principal,
            sid + ":" + action,
            request.request_id,
            fingerprint(request.model_dump()),
        ):
            return session, True
        if request.expected_context_revision != session["context_revision"]:
            raise Issue("CONTEXT_CONFLICT")
        with self.db:
            return self._start(
                session,
                request,
                action,
                context if context is not None else session["context"],
            )

    def _start(self, session, request, action, context):
        scope = session["session_id"] + ":" + action
        digest = fingerprint(request.model_dump())
        if session["state"] in ACTIVE:
            raise Issue("SESSION_BUSY")
        if (
            session["state"] in {"paused", "interrupted", "authorization_required"}
            and action != "continue"
        ):
            raise Issue("EXPLICIT_CONTINUE_REQUIRED")
        if len(session["messages"]) >= self.limits["messages"]:
            raise Issue("MESSAGE_LIMIT", 413)
        question = session["pending_input"]
        if (
            question is not None
            and request.reply_to_question_id != question["question_id"]
        ):
            raise Issue("QUESTION_REPLY_REQUIRED", 409)
        if question is None and request.reply_to_question_id is not None:
            raise Issue("QUESTION_NOT_PENDING", 409)
        if question is not None:
            self.activity(
                session,
                "question:" + question["question_id"],
                "question",
                "completed",
                question["text"],
                question["reason"],
                details={
                    "answered": True,
                    "answer_request_id": request.request_id,
                    "answer": request.text,
                },
            )
        self.capacity()
        deferred = bool(self.pending_messages(session))
        run = uuid.uuid4().hex
        session.update(
            state="queued", run_id=run, pending_input=None, error=None, usage={}
        )
        if not deferred:
            session["context"] = context
            session["context_revision"] = context["revision"]
        if not deferred and request.requested_skill_ids is not None:
            session["requested_skill_ids"] = request.requested_skill_ids
        session["messages"].append(
            {
                "message_id": fingerprint(
                    {
                        "session_id": session["session_id"],
                        "action": action,
                        "request_id": request.request_id,
                    }
                ),
                "request_id": request.request_id,
                "action": action,
                "run_id": run,
                "text": request.text,
                "answer": None,
                "reply_to_question_id": request.reply_to_question_id,
                "application_status": "accepted" if deferred else "applied",
                "applied_context_revision": None if deferred else context["revision"],
                **({"input": request.model_dump()} if deferred else {}),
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
        if deferred:
            identity = session["messages"][-1]["message_id"]
            self.activity(
                session,
                "message:" + identity,
                "control",
                "queued",
                "继续请求已接收，待应用",
                "先按接收顺序应用已保存的补充",
                details={"message_id": identity, "application_status": "accepted"},
            )
            self.event(session, "MESSAGE_ACCEPTED", {"message_id": identity})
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
                session = self.update(
                    row["principal"],
                    row["id"],
                    session["run_id"],
                    state="interrupted",
                    error="PROCESS_INTERRUPTED",
                )
                with self.db:
                    self.interrupt_activities(session, "PROCESS_INTERRUPTED")

    def interrupt_activities(self, session, reason):
        for saved in self.db.execute(
            "SELECT activity_key,document FROM activities WHERE sid=?",
            (session["session_id"],),
        ).fetchall():
            activity = json.loads(saved["document"])
            if activity["run_id"] == session["run_id"] and activity["status"] in {
                "queued",
                "running",
            }:
                self.activity(
                    session,
                    saved["activity_key"],
                    activity["kind"],
                    "interrupted",
                    activity["title"],
                    activity["purpose"],
                    details={"failure_code": reason, "result_unconfirmed": True},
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
