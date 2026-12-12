# Copyright (C) 2026 LIHUO. All rights reserved.
# Licensed under the MIT License.
"""Real Worker -> SQL snapshots -> Task HTTP -> built Vue in Chromium."""
import json
import os
import secrets
from pathlib import Path
import socket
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

def main(*, prepare=None, browser_script=None, evidence_dir=None, activate=('fixture.analysis',), timeout=180,
         database=False, retention_ms=45000, after_browser=None):
    output, node = Path(sys.argv[1]).resolve(), sys.argv[2]
    evidence = evidence_dir or ROOT / 'evidence/sql-task-result-visualization/browser'
    evidence.mkdir(parents=True, exist_ok=True)
    connection = urllib.request.build_opener(urllib.request.ProxyHandler({}))
    def request(url, payload=None, expected=200):
        req = urllib.request.Request(url, None if payload is None else json.dumps(payload).encode(),
                                     {'Content-Type': 'application/json'})
        try:
            response = connection.open(req, timeout=15)
        except urllib.error.HTTPError as error:
            response = error
        raw = response.read()
        body = json.loads(raw) if response.headers.get_content_type() == "application/json" else raw.decode()
        assert response.status == expected, (url, response.status, body)
        return body
    with tempfile.TemporaryDirectory(prefix='flowsql-result-browser-') as temp:
        directory = Path(temp)
        (directory / 'operators').mkdir(); (directory / 'frames').mkdir()
        (directory / 'frames/input.csv').write_text('id,x,y\n' + ''.join(f'{9007199254740993+i},{i},{2*i}\n' for i in range(250)))
        (directory / 'frames/research_agg_stat.csv').write_text(
            'column_name,data_type,row_count,numeric_count,min,max,mean\n' + ''.join(
                f'{name},DOUBLE,648,648,{i + .1:.2f},{(i + 1) * 4.2:.2f},{i * 2 + .5:.2f}\n'
                for i, name in enumerate(['intervaltime', 'smalltimebins', 'leastpoints', 'scaled', 'xfields_l']
                                         + [f'metric_{i}' for i in range(11)])))
        (directory / 'frames/large.csv').write_text('x,y\n' + ''.join(f'{i},{2*i}\n' for i in range(5001)))
        (directory / 'frames/wide.csv').write_text(
            'id,x,' + ','.join(f'metric_{i}' for i in range(108)) + '\n' + ''.join(
                f'{9007199254740993+i},{i},' + ','.join(str(i * 108 + j) for j in range(108)) + '\n'
                for i in range(1905)))
        (directory / 'frames/wide_rows.csv').write_text(
            'id,x,payload\n' + ''.join(f'{9007199254740993+i},{i},' + 'w' * 18000 + '\n' for i in range(120)))
        geometry = dict(x=['A','B'], value=[3.,7.], lower=[0.,1.], upper=[1.,2.], q1=[.2,1.2], median=[.5,1.5], q3=[.8,1.8], count=[3,7], numeric_x=[.5,1.5])
        views = []
        mappings = dict(table={}, text={}, bar=dict(x='f0',y='f1'), line=dict(x='f8',y='f1'),
                        scatter=dict(x='f1',y='f2'), heatmap=dict(x='f0',y='f0',value='f1'),
                        histogram=dict(lower='f2',upper='f3',count='f7'),
                        box=dict(x='f0',lower='f2',upper='f3',q1='f4',median='f5',q3='f6'),
                        tree=dict(node='f0',parent='f1',label='f2',count='f3',summary='f4'))
        for kind, mapping in mappings.items():
            view = dict(view_id=kind, kind=kind, title=kind+' 图形 Chart', dataset_id='primary' if kind in ('table','text','scatter') else 'nodes' if kind=='tree' else 'geometry', mapping=mapping, description='计算方保存的测试数值')
            if kind == 'line': view['options'] = dict(x_type='value',reference_lines=[dict(axis='y',value=5,label='阈值 Threshold')])
            if kind == 'scatter': view['selection'] = dict(dataset_id='primary',source_field='f0',target_field='f0')
            views.append(view)
        source = ('import polars as pl\nfrom flowsql import OperatorBase,register_operator,publish_analysis\n'
                  '@register_operator(category="fixture",name="analysis")\nclass Fixture(OperatorBase):\n'
                  '    def work(self,df):\n'
                  f'        geometry=pl.DataFrame({geometry!r})\n'
                  '        nodes=pl.DataFrame({"node":["root","leaf"],"parent":[None,"root"],"label":["根 Root","叶 Leaf"],"count":[250,7],"summary":["x < 3","mean=2"]})\n'
                  f'        publish_analysis(auxiliary={{"geometry":geometry,"nodes":nodes}},basis={{"description":"受控三表测试","n":250}},views={views!r})\n'
                  '        return df\n')
        (directory / 'operators/fixture.py').write_text(source)
        if prepare:
            prepare(directory)
        worker_port, router_port, web_port, access_port, workspace_port = [port() for _ in range(5)]
        base = f'http://127.0.0.1:{web_port}'
        upstream = f'http://127.0.0.1:{router_port}'
        env = dict(os.environ, PYTHONPATH=str(ROOT/'src/python'), LD_LIBRARY_PATH=str(output), FLOWSQL_GATEWAY_ADDR='')
        tokens = {name: secrets.token_urlsafe(32) for name in ('alice','bob','reader')}
        logins = {name: secrets.token_urlsafe(32) for name in tokens}
        for name in tokens:
            env['RESULT_ACCESS_'+name.upper()] = tokens[name]
            env['RESULT_LOGIN_'+name.upper()] = logins[name]
        env['RESULT_BROWSER_LOGINS'] = json.dumps(logins)
        env['RESULT_PRIVATE_FILES'] = str(directory/'results')
        children = []; logs = []
        def launch(name, args):
            log = (evidence / (name+'.log')).open('w'); logs.append(log)
            process = subprocess.Popen(args,cwd=directory,env=env,stdout=log,stderr=log); children.append(process)
            return process
        def ready(url, process):
            deadline = time.monotonic()+25
            while True:
                try:
                    request(url); return
                except OSError:
                    pass
                assert process.poll() is None and time.monotonic()<deadline, f'startup failed: {url}'
                time.sleep(.05)
        try:
            worker = launch('worker',[sys.executable,'-m','flowsql.worker','--port',str(worker_port),'--operators-dir',str(directory/'operators')])
            env['RESULT_WORKER_PID'] = str(worker.pid)
            env['RESULT_WORKER_URL'] = f'http://127.0.0.1:{worker_port}'
            ready(f'http://127.0.0.1:{worker_port}/operators/python/health',worker)
            def plugin(name,options=''):
                return str(output/f'libflowsql_{name}.so')+(':'+options if options else '')
            plugins = [plugin('config_channel',f'db_path={directory}/semantics.db'),plugin('builtin'),
                       plugin('catalog',f'data_dir={directory}/frames;operator_db_path={directory}/catalog.db'),
                       plugin('bridge',f'worker_host=127.0.0.1;worker_port={worker_port}'),
                       *([plugin('database',f'type=sqlite;name=stats;path={directory}/source.db')] if database else []),
                       plugin('scheduler',f'result_dir={directory}/results;result_retention_ms={retention_ms}'),plugin('task',f'db_path={directory}/tasks.db'),
                       plugin('router',f'host=127.0.0.1;port={router_port}')]
            host = launch('host',[str(output/'flowsql'),'--plugins',','.join(plugins),'--role','scheduler'])
            deadline=time.monotonic()+25
            while True:
                try:
                    for identity in activate:
                        request(upstream+'/operators/activate',{'name':identity})
                    break
                except OSError:
                    pass
                assert host.poll() is None and time.monotonic()<deadline,'SQL host startup failed'
                time.sleep(.05)
            access_base = f'http://127.0.0.1:{access_port}'
            env['RESULT_ARTIFACT_BASE'] = access_base
            (directory/'policy.json').write_text(json.dumps({'subjects':[
                {'principal': name,'token_env':'RESULT_ACCESS_'+name.upper(),'sources':[]} for name in tokens]}))
            installed = sorted((Path.home()/'.cache/ms-playwright').glob('chromium_headless_shell-*/chrome-headless-shell-linux64/chrome-headless-shell'))
            chromium = os.environ.get('FLOWSQL_TEST_CHROMIUM') or str(installed[-1])
            (directory/'artifacts.json').write_text(json.dumps(dict(state_path=str(directory/'artifacts.db'),
                contract_file=str(ROOT/'config/diagnosis-artifacts/api.schema.json'),task_upstream=upstream,
                chromium_executable=chromium,
                subjects=[{'principal':name,'permissions':['read'] if name=='reader' else ['read','write']} for name in tokens])))
            (directory/'access-deploy.json').write_text(json.dumps({'services':[{'name':'artifacts','option':json.dumps(dict(
                host='127.0.0.1',port=access_port,policy_file=str(directory/'policy.json'),state_path=str(directory/'access.db'),
                contract_file=str(ROOT/'config/agent-data-access/api.schema.json'))),'plugins':[
                    {'name':str(output/'libflowsql_data_access.so')},
                    {'name':str(output/'libflowsql_diagnosis_artifacts.so'),'option':f'config_file={directory}/artifacts.json'}]}]}))
            access = launch('artifacts',[str(output/'flowsql'),'--config',str(directory/'access-deploy.json')])
            ready(access_base+'/artifacts/',access)
            (directory/'auth.json').write_text(json.dumps(dict(origins=[base,f'http://127.0.0.1:{workspace_port}'],secure_cookie=False,ttl_seconds=28800,bindings=[
                dict(principal=name,display_name=name,login_secret_env='RESULT_LOGIN_'+name.upper(),
                     data_token_env='RESULT_ACCESS_'+name.upper(),agent_token_env='RESULT_ACCESS_'+name.upper()) for name in tokens])))
            workspace_options = json.dumps(dict(host='127.0.0.1',port=workspace_port,static_dir=str(output/'diagnosis'),
                data_url=access_base,auth_file=str(directory/'auth.json')))
            workspace = launch('workspace',[str(output/'flowsql'),'--plugins',plugin('diagnosis_workspace'),
                '--option',workspace_options,'--role','workspace'])
            ready(f'http://127.0.0.1:{workspace_port}/workspace/bootstrap',workspace)
            web = launch('web',[str(output/'flowsql'),'--plugins',plugin('web',f'port={web_port};static_dir={output}/static;db_path={directory}/web.db;gateway=127.0.0.1:{router_port};workspace_upstream=http://127.0.0.1:{workspace_port}'),'--role','web'])
            ready(base+'/api/version',web)
            subprocess.run([node,str(browser_script or Path(__file__).with_name('task_result_browser.mjs')),base,str(evidence)],check=True,timeout=timeout,env=env)
            if after_browser:
                after_browser(dict(directory=directory, host=host, worker=worker, env=env, evidence=evidence,
                                   base=base, upstream=upstream, launch=launch, ready=ready, request=request,
                                   node=node))
        finally:
            for child in reversed(children):
                child.terminate()
                try: child.wait(timeout=10)
                except subprocess.TimeoutExpired: child.kill(); child.wait(); raise
            for log in logs: log.close()

if __name__ == '__main__': main()
