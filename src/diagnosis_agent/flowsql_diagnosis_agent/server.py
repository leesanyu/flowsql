"""Framework-external, single-instance HTTP investigation service."""

from __future__ import annotations

import argparse
import asyncio
import fcntl
import hmac
import json
import logging
import os
import traceback
from contextlib import asynccontextmanager
from pathlib import Path

import uvicorn
from diagnosis_models import ModelConfiguration
from fastapi import Depends, FastAPI, Query
from fastapi import Request as HttpRequest
from fastapi.exceptions import RequestValidationError
from fastapi.responses import JSONResponse, StreamingResponse
from langgraph.checkpoint.sqlite.aio import AsyncSqliteSaver

from .config import Configuration, Control, Issue, Message, Request
from .context import prepare_context
from .runtime import Investigation
from .skills import SkillRegistry
from .store import ACTIVE, Store, encode, fingerprint
from .tools import Backend, Tools

RESOURCE_ROOT = Path(__file__).parent / "resources"


def resources():
    root = (
        RESOURCE_ROOT if RESOURCE_ROOT.exists() else Path(__file__).resolve().parents[3]
    )
    skills = SkillRegistry(root)
    contracts = []
    for name in ("agent-data-access", "diagnosis-artifacts"):
        contracts.extend(
            json.loads((root / "config" / name / "api.schema.json").read_text())[
                "tools"
            ]
        )
    return (
        skills,
        fingerprint(
            {
                identity: value["content_hash"]
                for identity, value in skills.contents.items()
            }
        ),
        {tool["name"] for tool in contracts},
    )


class Service:
    def __init__(
        self, config, store, models, saver, model=None, backend_factory=Backend
    ):
        self.config, self.store, self.models, self.saver = config, store, models, saver
        self.model, self.backend_factory = model, backend_factory
        self.skills, self.skill_id, self.approved = resources()
        self.tasks = {}
        self.started = {}
        self.semaphore = asyncio.Semaphore(4)

    def binding(self, principal):
        return next(b for b in self.config.bindings if b.principal == principal)

    async def prepare(self, principal, request, previous=None):
        from .config import credential

        for identity in request.requested_skill_ids or []:
            if identity not in self.skills.definitions:
                raise Issue("SKILL_NOT_FOUND", 404)
        backend = self.backend_factory(
            self.config.upstream_url,
            credential(self.binding(principal).upstream_token_env),
        )
        try:
            return await prepare_context(
                request.context, request.text, backend, previous
            )
        finally:
            await backend.close()

    def launch(self, principal, sid, run):
        task = asyncio.create_task(self.drive(principal, sid, run))
        self.tasks[sid] = task
        task.add_done_callback(
            lambda finished: (
                self.tasks.pop(sid, None) if self.tasks.get(sid) is finished else None
            )
        )

    def finish(
        self,
        principal,
        sid,
        run,
        state,
        error=None,
        usage=None,
        answer=None,
        waiting=None,
    ):
        session = self.store.get(principal, sid)
        if session["run_id"] != run:
            return
        if usage and usage.get("model_request_pending"):
            usage = {**usage, "estimated_usd": None}
        with self.store.db:
            if (
                waiting is None
                and state == "waiting_input"
                and error == "BUDGET_EXHAUSTED"
            ):
                waiting = self.store.question(
                    session,
                    "budget",
                    "预算已耗尽，是否继续调查？",
                    "本次运行已达到配置的执行预算",
                    ["继续调查", "暂不继续"],
                    "budget",
                )
            session.update(
                state=state,
                error=error,
                usage=usage or session["usage"],
                pending_input=waiting,
            )
            if answer is not None:
                message = next(
                    item
                    for item in reversed(session["messages"])
                    if item["application_status"] == "applied"
                )
                message["answer"] = answer
            self.store.finish_controls(session, state)
            if state in {"failed", "interrupted", "authorization_required"}:
                self.store.interrupt_activities(session, error or state)
            self.store.event(
                session,
                "RUN_ERROR"
                if state in {"failed", "interrupted", "authorization_required"}
                else "RUN_FINISHED",
                {"state": state, "error": error, "pending_input": waiting},
            )

    async def drive(self, principal, sid, run):
        backend = None
        investigation = None
        tools = None
        try:
            self.started[sid] = run
            session = self.store.get(principal, sid)
            if session["state"] in {"pausing", "cancelling"}:
                await self.finish_control(
                    principal,
                    sid,
                    run,
                    None,
                    None,
                    "pause" if session["state"] == "pausing" else "cancel",
                )
                return
            async with self.semaphore:
                self.store.update(principal, sid, run, state="running")
                binding = self.binding(principal)
                # Resolve the current environment again on every run, including explicit continuation.
                from .config import credential

                backend = self.backend_factory(
                    self.config.upstream_url, credential(binding.upstream_token_env)
                )
                published = await backend.request()
                catalog = [t for t in published["tools"] if t["name"] in self.approved]
                tools = Tools(self.store, principal, sid, run, backend, catalog)
                await tools.reconcile_all()
                investigation = Investigation(
                    self.store,
                    self.config,
                    principal,
                    sid,
                    run,
                    tools,
                    self.models,
                    self.skills,
                    self.saver,
                    self.model,
                )
                answer = await investigation.execute()
                self.finish(
                    principal,
                    sid,
                    run,
                    "waiting_input" if investigation.waiting else "completed",
                    usage=investigation.usage,
                    answer=answer,
                    waiting=investigation.waiting,
                )
        except asyncio.CancelledError:
            session = self.store.get(principal, sid)
            if session["state"] in {"pausing", "cancelling"}:
                await self.finish_control(
                    principal,
                    sid,
                    run,
                    tools,
                    investigation,
                    "pause" if session["state"] == "pausing" else "cancel",
                )
            else:
                self.finish(
                    principal,
                    sid,
                    run,
                    "interrupted",
                    "PROCESS_INTERRUPTED",
                    investigation.usage if investigation else None,
                )
        except Issue as error:
            if error.code == "PAUSE_REQUESTED" or (
                investigation is not None
                and error.code in {"BUDGET_EXHAUSTED", "OPERATION_STILL_RUNNING"}
                and self.store.get(principal, sid)["state"] == "pausing"
            ):
                await self.finish_control(
                    principal, sid, run, tools, investigation, "pause"
                )
                return
            state = (
                "authorization_required"
                if error.code in {"AUTHORIZATION_REQUIRED", "CREDENTIAL_UNAVAILABLE"}
                else "interrupted"
                if error.code
                in {"OPERATION_RECONCILIATION_REQUIRED", "OPERATION_STILL_RUNNING"}
                else "waiting_input"
                if error.code in {"BUDGET_EXHAUSTED", "STEERING_REJECTED"}
                else "failed"
            )
            self.finish(
                principal,
                sid,
                run,
                state,
                error.code,
                investigation.usage if investigation else None,
                waiting=investigation.waiting if investigation else None,
            )
        except TimeoutError:
            self.finish(
                principal,
                sid,
                run,
                "interrupted",
                "TIME_BUDGET_EXHAUSTED",
                investigation.usage if investigation else None,
            )
        except Exception as error:  # noqa: BLE001 -- service boundary persists a failed run without exposing provider secrets
            # Service boundary owns the failed run. Never expose provider bodies, URLs or credentials.
            frames = [
                (Path(frame.filename).name, frame.lineno, frame.name)
                for frame in traceback.extract_tb(error.__traceback__)
            ]
            logging.getLogger(__name__).error(
                "Investigation failed: %s; frames=%s", type(error).__name__, frames
            )
            self.finish(
                principal,
                sid,
                run,
                "failed",
                "MODEL_OR_RUNTIME_ERROR_" + type(error).__name__,
                investigation.usage if investigation else None,
            )
        finally:
            if backend is not None:
                await backend.close()
            if self.store.get(principal, sid)["state"] not in {
                "interrupted",
                "authorization_required",
            }:
                await self.saver.adelete_thread(run)
            if self.started.get(sid) == run:
                self.started.pop(sid)

    async def finish_control(self, principal, sid, run, tools, investigation, action):
        usage = investigation.usage if investigation else None
        try:
            if tools is None:
                if self.store.operations(sid, unfinished=True):
                    raise Issue("OPERATION_RECONCILIATION_REQUIRED")
            else:
                await self.settle(tools, cancelling=action == "cancel")
            self.finish(
                principal,
                sid,
                run,
                "paused" if action == "pause" else "cancelled",
                usage=usage,
                waiting=investigation.waiting
                if investigation and action == "pause"
                else None,
            )
        except asyncio.CancelledError:
            if (
                action == "pause"
                and self.store.get(principal, sid)["state"] == "cancelling"
            ):
                await self.finish_control(
                    principal, sid, run, tools, investigation, "cancel"
                )
            else:
                self.finish(
                    principal, sid, run, "interrupted", "PROCESS_INTERRUPTED", usage
                )
        except (Issue, TimeoutError):
            self.finish(
                principal,
                sid,
                run,
                "interrupted",
                "PAUSE_RECONCILIATION_REQUIRED"
                if action == "pause"
                else "CANCELLATION_RECONCILIATION_REQUIRED",
                usage,
            )

    async def settle(self, tools, cancelling=False):
        async with asyncio.timeout(35):
            while True:
                try:
                    await tools.reconcile_all(cancelling=cancelling)
                    return
                except Issue as error:
                    if error.code != "OPERATION_STILL_RUNNING":
                        raise
                    await asyncio.sleep(0.1)

    async def shutdown(self):
        for task in list(self.tasks.values()):
            task.cancel()
        await asyncio.gather(*list(self.tasks.values()), return_exceptions=True)


def create_app(config, model=None, backend_factory=Backend):
    @asynccontextmanager
    async def lifespan(app):
        config.state_path.parent.mkdir(parents=True, exist_ok=True)
        lock = (config.state_path.parent / (config.state_path.name + ".lock")).open("a")
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            lock.close()
            raise RuntimeError(
                "agent state is already owned by another instance"
            ) from None
        store = Store(config.state_path, config.limits)
        models = ModelConfiguration(config.models)
        models.secret()
        store.recover()
        async with AsyncSqliteSaver.from_conn_string(
            str(config.state_path) + ".graph"
        ) as saver:
            await saver.setup()
            service = Service(config, store, models, saver, model, backend_factory)
            app.state.service = service
            try:
                yield
            finally:
                await service.shutdown()
                store.close()
                lock.close()

    app = FastAPI(
        title="FlowSQL diagnosis agent",
        lifespan=lifespan,
        docs_url=None,
        redoc_url=None,
    )

    async def identity(request: HttpRequest):
        authorization = request.headers.get("Authorization", "")
        if not authorization.startswith("Bearer "):
            raise Issue("AUTHENTICATION_REQUIRED", 401)
        token = authorization[7:]
        if not token.isascii() or len(token) > 256:
            raise Issue("AUTHENTICATION_REQUIRED", 401)
        for binding in config.bindings:
            current = os.environ.get(binding.token_env)
            if current is not None and hmac.compare_digest(token, current):
                return binding.principal
        raise Issue("AUTHENTICATION_REQUIRED", 401)

    @app.middleware("http")
    async def ingress(request, call_next):
        size = request.headers.get("content-length")
        if size is not None and (not size.isdecimal() or int(size) > 65536):
            return JSONResponse(
                {"error": {"code": "REQUEST_TOO_LARGE"}}, status_code=413
            )
        # Bound chunked requests before JSON parsing too.
        body = bytearray()
        async for chunk in request.stream():
            body.extend(chunk)
            if len(body) > 65536:
                return JSONResponse(
                    {"error": {"code": "REQUEST_TOO_LARGE"}}, status_code=413
                )
        request._body = bytes(body)
        return await call_next(request)

    @app.exception_handler(Issue)
    async def issue(request, error):
        payload = {"error": {"code": error.code}}
        if error.code == "RESYNC_REQUIRED":
            principal = await identity(request)
            payload["snapshot"] = app.state.service.store.get(
                principal, request.path_params["sid"]
            )
        return JSONResponse(payload, status_code=error.status)

    @app.exception_handler(RequestValidationError)
    async def invalid(_request, _error):
        return JSONResponse({"error": {"code": "INVALID_REQUEST"}}, status_code=422)

    @app.get("/health")
    async def health():
        service = app.state.service
        return {
            "status": "ready",
            "runtime": "langgraph",
            "skill_catalog_sha256": service.skill_id,
            "model": service.models.data["codex"]["model"],
            "deployment": "single_instance",
        }

    identity_dependency = Depends(identity)

    async def skill_info(principal, session_id, skill_id=None):
        service = app.state.service
        session = service.store.get(principal, session_id) if session_id else None
        from .config import credential

        backend = service.backend_factory(
            service.config.upstream_url,
            credential(service.binding(principal).upstream_token_env),
        )
        try:
            published = await backend.request()
            capabilities = {
                tool["name"] for tool in published["tools"]
            } & service.approved
        finally:
            await backend.close()
        if skill_id is not None:
            return service.skills.detail(skill_id, capabilities, session)
        return {"items": service.skills.list(capabilities, session)}

    @app.get("/skills")
    async def skill_list(session_id: str | None = None, principal=identity_dependency):
        return await skill_info(principal, session_id)

    @app.get("/skills/{skill_id}")
    async def skill_detail(
        skill_id: str, session_id: str | None = None, principal=identity_dependency
    ):
        return await skill_info(principal, session_id, skill_id)

    @app.post("/sessions")
    async def create(request: Request, principal=identity_dependency):
        service = app.state.service
        previous = service.store.lookup_request(
            principal, "create", request.request_id, fingerprint(request.model_dump())
        )
        if previous:
            return {
                "session": service.store.get(principal, previous["sid"]),
                "replayed": True,
            }
        context = await service.prepare(principal, request)
        session, replay = service.store.create(principal, request, context)
        if not replay:
            service.launch(principal, session["session_id"], session["run_id"])
        return {"session": session, "replayed": replay}

    @app.get("/sessions")
    async def sessions(
        after: str = "",
        limit: int = Query(20, ge=1, le=100),
        principal=identity_dependency,
    ):
        return app.state.service.store.list(principal, after, limit)

    @app.get("/sessions/{sid}")
    async def snapshot(sid: str, principal=identity_dependency):
        return app.state.service.store.get(principal, sid)

    @app.get("/sessions/{sid}/activities")
    async def activities(
        sid: str,
        after: int = Query(0, ge=0),
        limit: int = Query(50, ge=1, le=100),
        principal=identity_dependency,
    ):
        return app.state.service.store.activities(principal, sid, after, limit)

    async def submit(sid, request, principal, action):
        service = app.state.service
        session = service.store.get(principal, sid)
        previous = service.store.lookup_request(
            principal,
            sid + ":" + action,
            request.request_id,
            fingerprint(request.model_dump()),
        )
        if previous:
            return message_receipt(session, action, request.request_id, True)
        if request.expected_context_revision != session["context_revision"]:
            raise Issue("CONTEXT_CONFLICT")
        if session["state"] in ACTIVE and (
            action != "message" or session["state"] == "cancelling"
        ):
            raise Issue("SESSION_BUSY")
        context = await service.prepare(principal, request, session["context"])
        if (
            service.store.get(principal, sid)["context_revision"]
            != session["context_revision"]
        ):
            raise Issue("CONTEXT_CONFLICT")
        current = service.store.get(principal, sid)
        if action == "message" and current["state"] in {
            "queued",
            "running",
            "pausing",
            "paused",
        }:
            session, replay, _ = service.store.enqueue(principal, sid, request)
            return JSONResponse(
                message_receipt(session, action, request.request_id, replay),
                status_code=202,
            )
        context["revision"] = current["context_revision"] + 1
        session, replay = service.store.start(principal, sid, request, action, context)
        if not replay:
            service.launch(principal, sid, session["run_id"])
        return message_receipt(session, action, request.request_id, replay)

    def message_receipt(session, action, request_id, replay):
        message = next(
            item
            for item in session["messages"]
            if item["action"] == action and item["request_id"] == request_id
        )
        return {
            "session": session,
            "replayed": replay,
            "message_id": message["message_id"],
            "status": message["application_status"],
        }

    @app.post("/sessions/{sid}/messages")
    async def message(sid: str, request: Message, principal=identity_dependency):
        return await submit(sid, request, principal, "message")

    @app.post("/sessions/{sid}/continue")
    async def resume(sid: str, request: Message, principal=identity_dependency):
        return await submit(sid, request, principal, "continue")

    @app.post("/sessions/{sid}/pause")
    async def pause(sid: str, request: Control, principal=identity_dependency):
        service = app.state.service
        queued = service.store.get(principal, sid)["state"] == "queued"
        session, replay = service.store.control(principal, sid, "pause", request)
        if not replay and queued and sid in service.started:
            service.tasks[sid].cancel()
        return session

    @app.post("/sessions/{sid}/cancel")
    async def cancel(sid: str, request: Control, principal=identity_dependency):
        service = app.state.service
        already_cancelling = service.store.get(principal, sid)["state"] == "cancelling"
        session, replay = service.store.control(principal, sid, "cancel", request)
        if (
            not replay
            and not already_cancelling
            and session["state"] == "cancelling"
            and sid in service.started
        ):
            service.tasks[sid].cancel()
        return session

    @app.get("/sessions/{sid}/events")
    async def events(
        sid: str,
        request: HttpRequest,
        after: int = Query(0, ge=0),
        principal=identity_dependency,
    ):
        service = app.state.service
        header = request.headers.get("last-event-id")
        if header is not None:
            if not header.isdecimal():
                raise Issue("INVALID_CURSOR", 400)
            after = int(header)
        initial = service.store.events(principal, sid, after)
        if "text/event-stream" not in request.headers.get("accept", ""):
            return {"events": initial, "snapshot": service.store.get(principal, sid)}

        async def stream():
            cursor = after
            while True:
                try:
                    page = service.store.events(principal, sid, cursor)
                except Issue as error:
                    if error.code != "RESYNC_REQUIRED":
                        raise
                    yield (
                        "event: resync\ndata: "
                        + encode(
                            {
                                "error": {"code": error.code},
                                "snapshot": service.store.get(principal, sid),
                            }
                        )
                        + "\n\n"
                    )
                    return
                for event in page:
                    cursor = event["sequence"]
                    yield f"id: {cursor}\ndata: {encode(event)}\n\n"
                if service.store.get(principal, sid)["state"] not in ACTIVE:
                    return
                if await request.is_disconnected():
                    return
                yield ": keepalive\n\n"
                await asyncio.sleep(0.2)

        return StreamingResponse(
            stream(),
            media_type="text/event-stream",
            headers={"Cache-Control": "no-cache", "X-Accel-Buffering": "no"},
        )

    return app


def main():
    parser = argparse.ArgumentParser(description="Independent FlowSQL diagnosis Agent")
    parser.add_argument("--config", required=True)
    parser.add_argument("--check", action="store_true")
    args = parser.parse_args()
    try:
        config = Configuration.load(args.config)
        models = ModelConfiguration(config.models)
        models.secret()
        if args.check:
            print(
                json.dumps(
                    {
                        "status": "valid",
                        "model": models.data["codex"]["model"],
                        "skill_catalog_sha256": resources()[1],
                    }
                )
            )
            return
        os.umask(0o077)
        uvicorn.run(
            create_app(config),
            host=config.host,
            port=config.port,
            access_log=False,
            timeout_graceful_shutdown=45,
        )
    except (ValueError, Issue, OSError):
        parser.exit(2, "Agent configuration or credential is invalid/unavailable.\n")
