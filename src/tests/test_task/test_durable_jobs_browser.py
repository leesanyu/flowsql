# Copyright (C) 2026 LIHUO. All rights reserved.
# Licensed under the MIT License.
"""Isolated real Scheduler/Task/Web, Chromium lifecycle and process restart."""
import json
import os
from pathlib import Path
import socket
import sqlite3
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request

ROOT = Path(__file__).resolve().parents[3]


def port():
    with socket.socket() as listener:
        listener.bind(('127.0.0.1', 0))
        return listener.getsockname()[1]


def main():
    output, node = Path(sys.argv[1]).resolve(), sys.argv[2]
    evidence = ROOT / 'evidence/durable-task-recovery/browser'
    evidence.mkdir(parents=True, exist_ok=True)
    client = urllib.request.build_opener(urllib.request.ProxyHandler({}))

    def request(url, payload=None, expected=200):
        req = urllib.request.Request(url, None if payload is None else json.dumps(payload).encode(),
                                     {'Content-Type': 'application/json'})
        try:
            response = client.open(req, timeout=15)
        except urllib.error.HTTPError as error:
            response = error
        data = json.loads(response.read())
        assert response.status == expected, (url, response.status, data)
        return data

    with tempfile.TemporaryDirectory(prefix='flowsql-durable-browser-') as temp:
        directory = Path(temp)
        (directory / 'frames').mkdir()
        (directory / 'frames/input.csv').write_text('x\n1\n2\n')
        router_port, web_port = port(), port()
        base, upstream = f'http://127.0.0.1:{web_port}', f'http://127.0.0.1:{router_port}'
        env = dict(os.environ, LD_LIBRARY_PATH=str(output), FLOWSQL_GATEWAY_ADDR='')
        logs, children = [], []

        def launch(name, args):
            log = (evidence / (name + '.log')).open('w')
            logs.append(log)
            child = subprocess.Popen(args, cwd=directory, env=env, stdout=log, stderr=log)
            children.append(child)
            return child

        def ready(url, child, body=None):
            deadline = time.monotonic() + 25
            while True:
                try:
                    return request(url, body)
                except OSError:
                    assert child.poll() is None and time.monotonic() < deadline, url
                    time.sleep(.1)

        def plugin(name, options=''):
            return str(output / f'libflowsql_{name}.so') + (':' + options if options else '')

        plugins = [plugin('config_channel', f'db_path={directory}/config.db'), plugin('builtin'),
                   plugin('catalog', f'data_dir={directory}/frames;operator_db_path={directory}/catalog.db'),
                   plugin('stream', f'db_path={directory}/streams.db'),
                   plugin('scheduler', f'result_dir={directory}/results'),
                   plugin('task', f'db_path={directory}/tasks.db'),
                   plugin('router', f'host=127.0.0.1;port={router_port}')]
        host_args = [str(output / 'flowsql'), '--plugins', ','.join(plugins), '--role', 'scheduler']
        try:
            host = launch('host', host_args)
            ready(upstream + '/tasks/jobs/list', host, {})
            request(upstream + '/operators/activate', {'name': 'builtin.count_window_stream'})
            request(upstream + '/channels/stream/add', dict(type='ring', name='durable_input',
                    options=dict(ring_mode='spsc', ring_size=256, overflow='drop', finite=False)))
            web = launch('web', [str(output / 'flowsql'), '--plugins', plugin('web',
                f'port={web_port};static_dir={output}/static;db_path={directory}/web.db;gateway=127.0.0.1:{router_port}'),
                '--role', 'web'])
            ready(base + '/api/version', web)
            subprocess.run([node, str(Path(__file__).with_name('durable_jobs_browser.mjs')), base, str(evidence),
                            str(directory / 'tasks.db')],
                           check=True, timeout=180, env=env)
            # A real process exit/restart must preserve definitions and mark the missing runtime interrupted.
            request(upstream + '/channels/stream/add', dict(type='ring', name='restart_input',
                    options=dict(ring_mode='spsc', ring_size=256, overflow='drop', finite=False)))
            saved = request(upstream + '/tasks/jobs/create', dict(name='重启验证', sql_text=
                'SELECT * FROM ring.restart_input USING builtin.count_window_stream WITH flush_interval_ms=15000 INTO dataframe.restart_output'))
            run = request(upstream + '/tasks/jobs/start', dict(job_id=saved['job_id'], revision=1))
            deadline = time.monotonic() + 8
            while request(upstream + '/tasks/jobs/detail', dict(job_id=saved['job_id']))['state'] != 'running':
                assert time.monotonic() < deadline, 'restart fixture must be running before process exit'
                time.sleep(.1)
            # Restore a real interrupted Stream plus a separate, controlled source-open failure.
            waiting = request(upstream + '/tasks/jobs/create', dict(name='撤销测试', auto_start=True,
                max_retries=2, retry_interval_s=300, sql_text=saved['sql_text']))
            host.terminate()
            host.wait(timeout=15)
            # Only this isolated task store is used. Seed the same terminal event as the capture fault fixture.
            with sqlite3.connect(directory / 'tasks.db') as db:
                db.execute("UPDATE durable_jobs SET desired_state='running',anchor_id=?,recovery_state='evaluating',"
                           "reason='SOURCE_TEMPORARY_UNAVAILABLE',evidence=? WHERE job_id=?",
                           ('controlled-open-error', json.dumps(dict(failure='source_unavailable', input='not_started', output='none')), waiting['job_id']))
            host = launch('host-restarted', host_args)
            ready(upstream + '/tasks/jobs/list', host, {})
            deadline = time.monotonic() + 8
            while True:
                reread = request(upstream + '/tasks/jobs/detail', dict(job_id=saved['job_id']))
                if reread['state'] == 'interrupted':
                    break
                assert time.monotonic() < deadline, reread
                time.sleep(.1)
            assert reread['can_start'] and reread['revision'] == 1
            runs = request(upstream + '/tasks/jobs/runs', dict(job_id=saved['job_id']))
            assert runs['total'] == 1 and runs['items'][0]['task_id'] == run['task_id']
            assert runs['items'][0]['task']['error_code'] == 'PROCESS_RESTART'
            time.sleep(.5)
            assert request(upstream + '/tasks/jobs/runs', dict(job_id=saved['job_id']))['total'] == 1
            with sqlite3.connect(directory / 'tasks.db') as db:
                assert db.execute("SELECT count(*) FROM tasks WHERE status IN ('pending','running')").fetchone()[0] == 0
            assert reread['recovery']['needs_ack'] and reread['recovery']['task_id'] == run['task_id']
            assert request(upstream + '/tasks/jobs/detail', dict(job_id=waiting['job_id']))['state'] == 'waiting_retry'
            subprocess.run([node, str(Path(__file__).with_name('durable_jobs_browser.mjs')), base, str(evidence),
                            str(directory / 'tasks.db'), 'restart'], check=True, timeout=60, env=env)
            print('PASS real process restart, interrupted run, zero automatic dispatch, revoke and acknowledged rerun')
        finally:
            for child in reversed(children):
                if child.poll() is None:
                    child.terminate()
                    try:
                        child.wait(timeout=15)
                    except subprocess.TimeoutExpired:
                        child.kill()
                        child.wait()
                        raise
            for log in logs:
                log.close()


if __name__ == '__main__':
    main()
