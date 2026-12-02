"""Framework-external, single-instance HTTP investigation service."""

from __future__ import annotations

import argparse
import asyncio
import fcntl
import hashlib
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

from .config import Configuration, Issue, Request
from .runtime import Investigation
from .store import ACTIVE, Store, encode
from .tools import Backend, Tools

RESOURCE_ROOT = Path(__file__).parent / "resources"


def resources():
    root = (
        RESOURCE_ROOT if RESOURCE_ROOT.exists() else Path(__file__).resolve().parents[3]
    )
    skill = root / "skills/flowsql-dns-diagnosis"
    documents = sorted(skill.rglob("*.md"))
    content = "\n\n".join(path.read_text() for path in documents)
    contracts = []
    for name in ("agent-data-access", "diagnosis-artifacts"):
        contracts.extend(
            json.loads((root / "config" / name / "api.schema.json").read_text())[
                "tools"
            ]
        )
    return (
        content,
        hashlib.sha256(content.encode()).hexdigest(),
        {tool["name"] for tool in contracts},
    )


class Service:
    def __init__(
        self, config, store, models, saver, model=None, backend_factory=Backend
    ):
        self.config, self.store, self.models, self.saver = config, store, models, saver
        self.model, self.backend_factory = model, backend_factory
        self.skill, self.skill_id, self.approved = resources()
        self.tasks = {}
        self.semaphore = asyncio.Semaphore(4)

    def binding(self, principal):
        return next(b for b in self.config.bindings if b.principal == principal)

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
            session.update(
                state=state,
                error=error,
                usage=usage or session["usage"],
                pending_input=waiting,
            )
            if answer is not None:
                session["messages"][-1]["answer"] = answer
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
                    self.skill,
                    self.saver,
                    self.model,
                )
                answer = await investigation.execute()
                await tools.reconcile_all()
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
            if session["state"] == "cancelling" and tools is not None:
                try:
                    async with asyncio.timeout(35):
                        while True:
                            try:
                                await tools.reconcile_all(cancelling=True)
                                break
                            except Issue as error:
                                if error.code != "OPERATION_STILL_RUNNING":
                                    raise
                                await asyncio.sleep(0.1)
                    self.finish(
                        principal,
                        sid,
                        run,
                        "cancelled",
                        usage=investigation.usage if investigation else None,
                    )
                except (Issue, TimeoutError):
                    self.finish(
                        principal,
                        sid,
                        run,
                        "interrupted",
                        "CANCELLATION_RECONCILIATION_REQUIRED",
                        investigation.usage if investigation else None,
                    )
            elif session["state"] == "cancelling":
                self.finish(principal, sid, run, "cancelled")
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
            state = (
                "authorization_required"
                if error.code in {"AUTHORIZATION_REQUIRED", "CREDENTIAL_UNAVAILABLE"}
                else "interrupted"
                if error.code
                in {"OPERATION_RECONCILIATION_REQUIRED", "OPERATION_STILL_RUNNING"}
                else "waiting_input"
                if error.code == "BUDGET_EXHAUSTED"
                else "failed"
            )
            self.finish(
                principal,
                sid,
                run,
                state,
                error.code,
                investigation.usage if investigation else None,
                waiting="预算已耗尽；请明确是否继续。"
                if state == "waiting_input"
                else None,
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
            "skill_sha256": service.skill_id,
            "model": service.models.data["codex"]["model"],
            "deployment": "single_instance",
        }

    identity_dependency = Depends(identity)

    @app.post("/sessions")
    async def create(request: Request, principal=identity_dependency):
        service = app.state.service
        session, replay = service.store.create(principal, request)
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

    async def submit(sid, request, principal, action):
        service = app.state.service
        session, replay = service.store.start(principal, sid, request, action)
        if not replay:
            service.launch(principal, sid, session["run_id"])
        return {"session": session, "replayed": replay}

    @app.post("/sessions/{sid}/messages")
    async def message(sid: str, request: Request, principal=identity_dependency):
        return await submit(sid, request, principal, "message")

    @app.post("/sessions/{sid}/continue")
    async def resume(sid: str, request: Request, principal=identity_dependency):
        return await submit(sid, request, principal, "continue")

    @app.post("/sessions/{sid}/cancel")
    async def cancel(sid: str, principal=identity_dependency):
        service = app.state.service
        session = service.store.get(principal, sid)
        if session["state"] == "queued" and sid not in service.tasks:
            return service.store.update(
                principal, sid, session["run_id"], state="cancelled"
            )
        if session["state"] in ACTIVE:
            session = service.store.update(
                principal, sid, session["run_id"], state="cancelling"
            )
            service.tasks[sid].cancel()
        elif session["state"] == "interrupted":
            raise Issue("RECONCILIATION_REQUIRED")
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
                        "skill_sha256": resources()[1],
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
