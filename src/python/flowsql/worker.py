"""FlowSQL Python Worker — FastAPI 应用（Gateway 架构版）"""

import sys

if '--version' in sys.argv[1:]:
    from .product_info import version_text
    print(version_text(), end='')
    raise SystemExit(0)

import asyncio
import os
import threading
import time

from fastapi import FastAPI, Request, Response, HTTPException
from fastapi.responses import JSONResponse
import httpx
import uvicorn

from .arrow_codec import decode_arrow_ipc, encode_arrow_ipc, decode_arrow_ipc_file, encode_arrow_ipc_file, _ensure_arrow_table
from .operator_base import execute_analysis
from .statistical_operator import StatisticalOperator
from .statistical_execution import execute_statistical
from starlette.concurrency import run_in_threadpool
from .config import WorkerConfig
from .operator_registry import OperatorRegistry, ComponentChanged

app = FastAPI(title="FlowSQL Python Worker")
registry = OperatorRegistry()


def _do_reload():
    """重载算子的共享逻辑"""
    config = WorkerConfig.from_args()
    old_keys = set(f"{op['category']}.{op['name']}" for op in registry.list_operators())
    registry.reload(config.operators_dir)
    new_keys = set(f"{op['category']}.{op['name']}" for op in registry.list_operators())
    added = new_keys - old_keys
    removed = old_keys - new_keys
    print(f"Worker _do_reload: added={len(added)}, removed={len(removed)}")
    return added, removed


@app.get("/operators/python/health")
async def health():
    return {"status": "ok"}


@app.get("/operators/python/list")
async def list_operators():
    return registry.list_operators()


@app.post("/operators/python/reload")
async def reload_operators():
    """重新扫描算子目录"""
    loop = asyncio.get_event_loop()
    try:
        added, removed = await loop.run_in_executor(None, _do_reload)
        return {"added": list(added), "removed": list(removed)}
    except ComponentChanged as error:
        return JSONResponse(status_code=409, content={'error': {'code': 'COMPONENT_CHANGED', 'message': str(error)}})
    except Exception as error:
        return JSONResponse(status_code=400, content={'error': {'code': 'CONTRACT_INVALID', 'message': str(error)}})


@app.post("/operators/python/source/stage")
async def stage_source(request: Request):
    body = await request.json()
    try:
        return registry.stage_source(body['filename'], body['source'], body.get('expected_component_revision', ''))
    except ComponentChanged as error:
        return JSONResponse(status_code=409, content={'error': {'code': 'COMPONENT_CHANGED', 'message': str(error)}})
    except Exception as error:
        return JSONResponse(status_code=400, content={'error': {'code': 'CONTRACT_INVALID', 'message': str(error)}})


@app.post("/operators/python/source/read")
async def read_source(request: Request):
    body = await request.json()
    try:
        return registry.read_source(body['category'], body['name'])
    except Exception as error:
        return JSONResponse(status_code=404, content={'error': {'code': 'NOT_FOUND', 'message': str(error)}})


@app.post("/operators/python/source/{action}")
async def source_transition(action: str, request: Request):
    body = await request.json()
    try:
        registry.transition(body['token'], action)
        return {'status': 'ok'}
    except ComponentChanged as error:
        return JSONResponse(status_code=409, content={'error': {'code': 'COMPONENT_CHANGED', 'message': str(error)}})
    except Exception as error:
        return JSONResponse(status_code=400, content={'error': {'code': 'CONTRACT_INVALID', 'message': str(error)}})


@app.post("/operators/python/work/{category}/{name}")
async def work(category: str, name: str, request: Request):
    body = await request.json()
    if 'invocation_token' in body:
        try:
            op = registry.take_invocation(category, name, body.get('component_revision', ''), body['invocation_token'])
        except ComponentChanged as error:
            return JSONResponse(status_code=409, content={'error': {'code': 'COMPONENT_CHANGED', 'message': str(error)}})
    else:
        op = registry.get(category, name)
    if not op:
        raise HTTPException(status_code=404, detail=f"Operator {category}.{name} not found")

    input_path = body.get("input")
    if not input_path:
        raise HTTPException(status_code=400, detail="Missing 'input' field in request body")

    if isinstance(op, StatisticalOperator):
        try:
            return JSONResponse(content=await execute_statistical(op, input_path, request))
        except Exception as error:
            raise HTTPException(status_code=500, detail=f"Statistical operator error: {error}") from error

    try:
        df_in = decode_arrow_ipc_file(input_path)
    except Exception as e:
        raise HTTPException(status_code=400, detail=f"Failed to decode Arrow IPC file: {e}")

    try:
        df_out, analysis = await run_in_threadpool(execute_analysis, op, df_in)
    except Exception as e:
        raise HTTPException(status_code=500, detail=f"Operator error: {e}")

    output_path = input_path.removesuffix('_in') + '_out'
    paths = []
    try:
        tables = [('primary', _ensure_arrow_table(df_out))] + [
            (identity, _ensure_arrow_table(frame)) for identity, frame in analysis.get('auxiliary', {}).items()]
        if sum(table.nbytes for _, table in tables) > 67108864:
            raise ValueError('analysis tables exceed 64 MiB')
        datasets = []
        for index, (identity, table) in enumerate(tables):
            if not os.path.isfile(input_path):
                raise ValueError('invocation input released or cancelled')
            path = output_path if index == 0 else output_path + '_' + str(index - 1)
            paths.append(path)
            encode_arrow_ipc_file(table, path)
            datasets.append(dict(dataset_id=identity, path=path))
    except Exception as e:
        for path in paths:
            if os.path.isfile(path):
                os.unlink(path)
        raise HTTPException(status_code=500, detail=f"Failed to encode Arrow IPC file: {e}")

    return JSONResponse(content={"datasets": datasets, "basis": analysis.get('basis', {}),
                                 "views": analysis.get('views', [])})


@app.post("/operators/python/invocations/prepare/{category}/{name}")
async def prepare_invocation(category: str, name: str, request: Request):
    body = await request.json()
    try:
        return registry.prepare(category, name, body.get('component_revision', ''),
                                body.get('parameters', {}), body.get('inputs', []),
                                body.get('execution_context', {}))
    except ComponentChanged as error:
        return JSONResponse(status_code=409, content={'error': {'code': 'COMPONENT_CHANGED', 'message': str(error)}})
    except Exception as error:
        return JSONResponse(status_code=400, content={'error': {'code': 'CONTRACT_INVALID', 'message': str(error)}})


@app.post("/operators/python/invocations/release")
async def release_invocation(request: Request):
    body = await request.json()
    registry.release_invocation(body.get('invocation_token', ''))
    return {'status': 'ok'}


@app.post("/operators/python/configure/{category}/{name}")
async def configure(category: str, name: str, request: Request):
    body = await request.json()
    key = body.get("key", "")
    value = body.get("value", "")

    if not registry.configure(category, name, key, value):
        raise HTTPException(status_code=404, detail=f"Operator {category}.{name} not found")

    return {"status": "ok"}


def _register_with_gateway(gateway_addr: str, service_name: str, local_addr: str, prefixes: list):
    """向 Gateway 注册路由"""
    for prefix in prefixes:
        try:
            resp = httpx.post(
                f"http://{gateway_addr}/gateway/register",
                json={"prefix": prefix, "address": local_addr, "service": service_name},
                timeout=3,
            )
            if resp.status_code == 200:
                print(f"Worker: registered route {prefix} -> {local_addr}")
            else:
                print(f"Worker: failed to register route {prefix}: {resp.text}")
        except Exception as e:
            print(f"Worker: failed to register route {prefix}: {e}")


def _heartbeat_loop(gateway_addr: str, service_name: str, local_addr: str,
                    prefixes: list, interval: int):
    """定期续注册路由，避免 Gateway 的 TTL 清理移除 Worker。"""
    while True:
        time.sleep(interval)
        _register_with_gateway(gateway_addr, service_name, local_addr, prefixes)


def main():
    config = WorkerConfig.from_args()

    # 1. 发现并注册算子
    registry.discover(config.operators_dir)
    operators = registry.list_operators()

    print(f"FlowSQL Worker starting on {config.host}:{config.port}")
    print(f"Operators directory: {config.operators_dir}")
    print(f"Registered operators: {len(operators)}")

    # 2. 向 Gateway 注册路由（如果有 Gateway 地址）
    gateway_addr = os.environ.get("FLOWSQL_GATEWAY_ADDR")
    if gateway_addr:
        local_addr = f"{config.host}:{config.port}"
        prefixes = ["/operators/python/health", "/operators/python/list",
                    "/operators/python/reload", "/operators/python/work",
                    "/operators/python/configure", "/operators/python/source", "/operators/python/invocations"]
        _register_with_gateway(gateway_addr, "pyworker", local_addr, prefixes)

        # Gateway 通过重复注册刷新每条路由的 TTL。
        t = threading.Thread(target=_heartbeat_loop,
                             args=(gateway_addr, "pyworker", local_addr, prefixes, 5),
                             daemon=True)
        t.start()

    # 3. 启动 HTTP 服务
    try:
        uvicorn.run(app, host=config.host, port=config.port, log_level="warning")
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
