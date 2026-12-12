# Copyright (C) 2026 LIHUO. All rights reserved.
# Licensed under the MIT License.
"""Bounded POSIX child lifetime for statistical computations; IPC carries tables."""
import asyncio
import os
from pathlib import Path
import signal
import time


async def run_process(command, input_path, cancelled, *, timeout=20.0) -> bytes:
    """Execute one task-private command, reap it on every exit, publish only success.

    command and input_path are internal invocation values, never a shell command.
    cancelled is an async predicate supplied by the owning HTTP invocation.
    """
    started = time.monotonic()
    environment = dict(os.environ)
    for key in ['OMP_NUM_THREADS', 'OPENBLAS_NUM_THREADS', 'MKL_NUM_THREADS', 'NUMEXPR_NUM_THREADS']:
        environment[key] = '1'
    launch = asyncio.create_task(asyncio.create_subprocess_exec(
        *command, env=environment, start_new_session=True,
        stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.PIPE))
    process, communication = None, None
    try:
        process = await asyncio.shield(launch)
        communication = asyncio.create_task(process.communicate())
        while True:
            if not Path(input_path).is_file():
                raise RuntimeError('statistical invocation input released')
            if await cancelled():
                raise RuntimeError('statistical invocation cancelled')
            remaining = timeout - (time.monotonic() - started)
            if remaining <= 0:
                raise TimeoutError('statistical invocation exceeded execution budget')
            try:
                stdout, stderr = await asyncio.wait_for(asyncio.shield(communication), min(.05, remaining))
                break
            except asyncio.TimeoutError:
                continue
        if not Path(input_path).is_file() or await cancelled():
            raise RuntimeError('statistical invocation cancelled or released')
        if process.returncode:
            raise RuntimeError('statistical child failed: ' + stderr[-8192:].decode('utf-8', errors='replace'))
        if len(stdout) > 1048576:
            raise RuntimeError('statistical manifest exceeds 1 MiB')
        return stdout
    finally:
        if process is None:
            process = await launch
        if communication is None:
            communication = asyncio.create_task(process.communicate())
        if process.returncode is None:
            try:
                os.killpg(process.pid, signal.SIGTERM)
            except ProcessLookupError:
                pass  # The process may have exited between returncode and the signal.
            try:
                await asyncio.wait_for(process.wait(), .5)
            except asyncio.TimeoutError:
                try:
                    os.killpg(process.pid, signal.SIGKILL)
                except ProcessLookupError:
                    pass
                await process.wait()
        await communication
