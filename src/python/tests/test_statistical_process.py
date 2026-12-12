# Copyright (C) 2026 LIHUO. All rights reserved.
# Licensed under the MIT License.
import asyncio
import os
from pathlib import Path
import sys
import tempfile
import time
import unittest
from unittest.mock import patch

from flowsql.statistical_process import run_process


class StatisticalProcessTest(unittest.IsolatedAsyncioTestCase):
    async def asyncSetUp(self):
        self.directory = tempfile.TemporaryDirectory(prefix='flowsql-statistical-process-')
        self.addCleanup(self.directory.cleanup)
        self.input = Path(self.directory.name) / 'input'
        self.input.write_bytes(b'invocation')
        self.cancel = asyncio.Event()

    async def cancelled(self):
        return self.cancel.is_set()

    async def run_child(self, source, **kwargs):
        return await run_process([sys.executable, '-c', source], self.input, self.cancelled, **kwargs)

    async def test_success_and_thread_budget(self):
        result = await self.run_child('import os;print(os.environ["OMP_NUM_THREADS"]);print("complete")')
        self.assertEqual(result, b'1\ncomplete\n')

    async def test_nonzero_exit_is_failure(self):
        with self.assertRaisesRegex(RuntimeError, 'intentional failure'):
            await self.run_child('import sys;print("intentional failure",file=sys.stderr);sys.exit(7)')

    async def test_timeout_reaps_process(self):
        pid_file = Path(self.directory.name) / 'pid'
        source = f'import os,time;open({str(pid_file)!r},"w").write(str(os.getpid()));time.sleep(60)'
        started = time.monotonic()
        with self.assertRaisesRegex(TimeoutError, 'budget'):
            await self.run_child(source, timeout=.25)
        self.assertLess(time.monotonic() - started, 1.5)
        with self.assertRaises(ProcessLookupError):
            os.kill(int(pid_file.read_text()), 0)

    async def test_cancel_does_not_block_other_invocations(self):
        pid_file = Path(self.directory.name) / 'pid'
        slow = asyncio.create_task(self.run_child(
            f'import os,time;open({str(pid_file)!r},"w").write(str(os.getpid()));time.sleep(60)'))
        try:
            for _ in range(100):
                if pid_file.exists():
                    break
                await asyncio.sleep(.01)
            self.assertTrue(pid_file.exists())
            started = time.monotonic()
            self.assertEqual(await self.run_child('print("fast")'), b'fast\n')
            self.assertLess(time.monotonic() - started, 1)
            self.cancel.set()
            with self.assertRaisesRegex(RuntimeError, 'cancelled'):
                await slow
            with self.assertRaises(ProcessLookupError):
                os.kill(int(pid_file.read_text()), 0)
        finally:
            if not slow.done():
                slow.cancel()
                with self.assertRaises(asyncio.CancelledError):
                    await slow

    async def test_released_input_rejects_partial_output(self):
        task = asyncio.create_task(self.run_child('import time;print("partial",flush=True);time.sleep(60)'))
        await asyncio.sleep(.1)
        self.input.unlink()
        with self.assertRaisesRegex(RuntimeError, 'released'):
            await task

    async def test_task_cancel_kills_term_resistant_child(self):
        pid_file = Path(self.directory.name) / 'pid'
        source = ('import signal,os,time;signal.signal(signal.SIGTERM,signal.SIG_IGN);'
                  f'open({str(pid_file)!r},"w").write(str(os.getpid()));time.sleep(60)')
        task = asyncio.create_task(self.run_child(source))
        for _ in range(100):
            if pid_file.exists():
                break
            await asyncio.sleep(.01)
        self.assertTrue(pid_file.exists())
        started = time.monotonic()
        task.cancel()
        with self.assertRaises(asyncio.CancelledError):
            await task
        self.assertLess(time.monotonic() - started, 1.5)
        with self.assertRaises(ProcessLookupError):
            os.kill(int(pid_file.read_text()), 0)

    async def test_cancel_during_launch_reaps_child(self):
        launch = asyncio.create_subprocess_exec
        pid_file = Path(self.directory.name) / 'pid'

        async def delayed_launch(*args, **kwargs):
            process = await launch(*args, **kwargs)
            await asyncio.sleep(.15)
            return process

        with patch('flowsql.statistical_process.asyncio.create_subprocess_exec', delayed_launch):
            task = asyncio.create_task(self.run_child(
                f'import os,time;open({str(pid_file)!r},"w").write(str(os.getpid()));time.sleep(60)'))
            for _ in range(100):
                if pid_file.exists():
                    break
                await asyncio.sleep(.01)
            self.assertTrue(pid_file.exists())
            task.cancel()
            with self.assertRaises(asyncio.CancelledError):
                await task
            with self.assertRaises(ProcessLookupError):
                os.kill(int(pid_file.read_text()), 0)


if __name__ == '__main__':
    unittest.main()
