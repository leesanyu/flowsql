# Copyright (C) 2026 LIHUO. All rights reserved.
# Licensed under the MIT License.
"""Installed production statistical components, real SQL, Vue and reports."""
from pathlib import Path
import sqlite3
import json
import subprocess
import sys
import time

from test_task_result_browser import main, ROOT

sys.path.insert(0, str(ROOT / 'src/python'))
from flowsql.statistical_operator import IMPLEMENTED


def prepare(directory):
    with (directory / 'operators/fixture.py').open('a') as source:
        source.write('\n@register_operator(category="fixture",name="clock")\nclass Clock(OperatorBase):\n'
                     '    def work(self,df):\n'
                     '        return df.with_columns(pl.Series("clock",[1797033600000000+i//2 for i in range(len(df))],dtype=pl.Int64).cast(pl.Datetime("us",time_zone="Asia/Shanghai"))).to_arrow()\n')
        source.write('\n@register_operator(category="fixture",name="empty")\nclass Empty(OperatorBase):\n'
                     '    def work(self,df):\n        return df.head(0).to_arrow()\n')
    frames = directory / 'frames'
    (frames / 'basic.csv').write_text('x,y,id\n1,2,dup\n2,4,dup\n3,6,a\n4,8,b\n100,200,c\n,12,d\n')
    (frames / 'hist.csv').write_text('x\n0\n0.5\n1\n2\n3\n')
    (frames / 'anova.csv').write_text('x,g\n1,A\n2,A\n3,A\n4,B\n5,B\n6,B\n')
    cells = [('A','U',10), ('A','V',20), ('B','U',20), ('B','V',10)]
    (frames / 'chi.csv').write_text('a,b\n' + ''.join(f'{a},{b}\n' * n for a,b,n in cells))
    with sqlite3.connect(directory / 'source.db') as database:
        database.execute('CREATE TABLE basic(x REAL, y REAL, id TEXT)')
        database.executemany('INSERT INTO basic VALUES(?,?,?)',
                             [(1.,2.,'dup'),(2.,4.,'dup'),(3.,6.,'a'),(4.,8.,'b'),(100.,200.,'c'),(None,12.,'d')])
        database.execute('CREATE TABLE hist(x REAL)')
        database.executemany('INSERT INTO hist VALUES(?)', [(x,) for x in [0.,.5,1.,2.,3.]])
        database.execute('CREATE TABLE anova(x REAL,g TEXT)')
        database.executemany('INSERT INTO anova VALUES(?,?)', [(i,'A' if i<=3 else 'B') for i in range(1,7)])
        database.execute('CREATE TABLE chi(a TEXT,b TEXT)')
        database.executemany('INSERT INTO chi VALUES(?,?)', [(a,b) for a,b,n in cells for _ in range(n)])
        database.execute('CREATE TABLE pca(x REAL,y REAL,z REAL)')
        database.executemany('INSERT INTO pca VALUES(?,?,?)', [(-2.,-4.,1.),(-1.,-2.,-1.),(1.,2.,-1.),(2.,4.,1.)])
        database.execute('CREATE TABLE clusters(x REAL,y REAL,z REAL)')
        database.executemany('INSERT INTO clusters VALUES(?,?,?)', [(-3.,-6.,-2.),(-2.,-4.,-3.),(-1.,-2.,-1.),(1.,2.,1.),(2.,4.,3.),(3.,6.,2.)])
        database.execute('CREATE TABLE forest(x REAL)')
        database.executemany('INSERT INTO forest VALUES(?)', [(v,) for v in [0.,.1,.2,.3,8.]])
        database.execute('CREATE TABLE regression(x REAL,y REAL)')
        database.executemany('INSERT INTO regression VALUES(?,?)', [(float(i),2.*i+1) for i in range(20)])
        database.execute('CREATE TABLE classification(x REAL,y TEXT)')
        database.executemany('INSERT INTO classification VALUES(?,?)', [(float(i),'a' if i<10 else 'b') for i in range(20)])
        database.execute('CREATE TABLE large(x REAL,y REAL)')
        database.executemany('INSERT INTO large VALUES(?,?)', ((float(i),2.*i) for i in range(65537)))
        database.execute('CREATE TABLE members(x REAL,y REAL)')
        database.executemany('INSERT INTO members VALUES(?,?)', ((float(i),2.*i) for i in range(5001)))
        database.execute('CREATE TABLE constant(x REAL,y REAL)')
        database.executemany('INSERT INTO constant VALUES(?,?)', [(5.,1.),(5.,2.),(5.,3.)])


def restart(context):
    # Only terminate processes owned by this isolated fixture; retain their files.
    for name in ('host', 'worker'):
        context[name].terminate()
        context[name].wait(timeout=10)
    with sqlite3.connect(context['directory'] / 'source.db') as database:
        database.execute('UPDATE basic SET x=7 WHERE x IS NOT NULL')
    worker = context['launch']('worker-restarted', context['worker'].args)
    context['env']['RESULT_WORKER_PID'] = str(worker.pid)
    context['ready'](context['env']['RESULT_WORKER_URL']+'/operators/python/health', worker)
    host = context['launch']('host-restarted', context['host'].args)
    deadline = time.monotonic()+25
    while True:
        try:
            response = context['request'](context['upstream']+'/operators/list', {'type': 'python'})
            by_name = {item['category']+'.'+item['name']: item for item in response['operators']}
            for identity in IMPLEMENTED:
                item = by_name[identity]
                assert item['source'] == 'builtin' and item['editable'] == 0
                assert item['active'] == (0 if identity == 'explore.pca' else 1), item
            break
        except OSError:
            assert host.poll() is None and time.monotonic()<deadline, 'statistical restart failed'
            time.sleep(.05)
    (context['evidence']/'automatic-restart.json').write_text(json.dumps(by_name,indent=2))
    subprocess.run([context['node'],str(Path(__file__).with_name('statistical_lifecycle.mjs')),
                    context['base'],str(context['evidence']),'restart'], check=True, timeout=90,
                   env=context['env'])


if __name__ == '__main__':
    main(prepare=prepare, browser_script=Path(__file__).with_name('statistical_browser.mjs'),
         evidence_dir=ROOT / 'evidence/builtin-python-operators/browser',
         activate=('fixture.clock','fixture.empty'),
         timeout=480, database=True, retention_ms=300000, after_browser=restart)
