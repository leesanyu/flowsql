# Copyright (C) 2026 LIHUO. All rights reserved.
# Licensed under the MIT License.
"""Four actual database drivers: result identity, operations and immutable explanations."""
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile
import uuid
from test_metadata_description_api import call, describe, request, validate, ROOT
from test_operator_contract_api import running_contract_host
sys.path.insert(0, str(ROOT / 'tools'))
from test_environment.config import Config


def check_aggregations(base, execute, table, backends):
    def query(sql, location, types=None):
        result = execute(sql)
        identity = dict(task_id=result['task_id'], result_id=result['results'][0]['result_id'])
        status, manifest = request(base + '/api/tasks/results/describe', identity)
        assert status == 200, manifest
        basis = manifest['basis']
        assert basis['execution_location'] == location, basis
        fields = manifest['datasets'][0]['fields']
        assert basis['query_mode'] == ('native_sql' if location == 'source' else 'finite_aggregation'), basis
        if location == 'source':
            assert 'source_sql' in basis and ' INTO ' not in basis['source_sql'], basis
            assert 'completion' not in basis and 'window' not in basis, basis
        if types:
            assert [f['arrow_type'] for f in fields] == types, fields
        status, page = request(base + '/api/tasks/results/read', dict(identity, dataset_id='primary'))
        assert status == 200, page
        rows = [[cell['value'] if cell is not None else None for cell in row] for row in page['rows']]
        return rows, basis

    def failure(sql, stage, reason=''):
        status, result = request(base + '/api/tasks/batch/execute', dict(sql_text=sql, mode='sync'))
        assert status == 200 and result['status'] == 'failed' and result['error_stage'] == stage, (sql, result)
        assert reason in result['error'], result
        assert not result.get('results'), result

    expected = [['a', '0', '300000', 'input_end', '3', '2', '30', '15'],
                ['b', '0', '300000', 'input_end', '1', '0', None, None],
                ['a', '300000', '600000', 'input_end', '2', '2', '12', '6']]
    execute(f'SELECT ts,app,ms,wide FROM sqlite.example.{table} INTO dataframe.facts')
    for channel in ['dataframe', 'sqlite.example', *(f'{b}.{b}' for b in backends)]:
        source = 'dataframe.facts' if channel == 'dataframe' else f'{channel}.{table}'
        if channel != 'dataframe':
            count_type = 'uint64' if channel.startswith('clickhouse.') else 'int64'
            rows, basis = query(f'SELECT COUNT(*) AS n FROM {source}', 'source', [count_type])
            assert rows == [['6']] and basis['source_sql'] == f'SELECT COUNT(*) AS n FROM {table}', (source, rows, basis)
            assert query(f'SELECT SUM(amount) AS money FROM {source}', 'source')[0] == [['1.25']]
            failure(f'SELECT window_start, window_end, window_status, SUM(amount) FROM {source} '
                    'WINDOW TUMBLING (ts UNIT unix_ms, INTERVAL 5 MINUTE)', 'aggregate_bind', 'Decimal')
        rows, basis = query('SELECT app, window_start, window_end, window_status, COUNT(*) AS n, '
                            f'COUNT(ms) AS valid_n, SUM(ms) AS total_ms, AVG(ms) AS avg_ms FROM {source} '
                            'WHERE ms IS NULL OR ms >= 0 GROUP BY app '
                            'WINDOW TUMBLING (ts UNIT unix_ms, INTERVAL 5 MINUTE)', 'local',
                            ['string', 'int64', 'int64', 'string', 'int64', 'int64', 'int64', 'double'])
        assert sorted(rows) == sorted(expected), (source, rows)
        assert basis['query_mode'] == 'finite_aggregation' and basis['source'] == source, basis
        assert basis['filter'] == 'ms IS NULL OR ms >= 0' and basis['group_by'] == ['app'], basis
        assert basis['completion'] == 'input_end' and basis['window'] == dict(time_field='ts', unit='unix_ms',
            width_ms=300000, alignment='utc_epoch', bounds='[start,end)'), basis
        if channel != 'dataframe':
            assert all(word not in basis['source_sql'] for word in ['wide', 'amount', 'WHERE', 'LIMIT', '*']), basis
        location = 'local' if channel == 'dataframe' else 'source'
        rows, _ = query(f'SELECT COUNT(*) AS n, SUM(ms) AS total FROM {source} WHERE ts < 0', location)
        assert rows == [['0', None]], (source, rows)
        wide = f'SELECT SUM(wide) AS exact_sum FROM {source}'
        if channel.startswith(('mysql.', 'postgres.')):
            failure(wide, 'execute', 'Decimal')
            failure(f'SELECT AVG(ms) AS mean FROM {source} WHERE ms != 5', 'execute', 'Decimal')
        else:
            assert query(wide, location)[0] == [['9007199254740995']]
        print('PASS', channel, 'local windows, NULL, empty and exact numeric delivery', flush=True)
    rows, basis = query('SELECT SUM(value) FROM sqlite.example.samples WHERE value >= 2 INTO dataframe.sqlite_total', 'source')
    assert rows == [['5']] and 'SUM(' in basis['source_sql'] and 'WHERE' in basis['source_sql'], (rows, basis)
    native, basis = query('SELECT COUNT(*) AS n FROM sqlite.example.samples HAVING COUNT(*) > 1', 'source')
    assert basis['query_mode'] == 'native_sql' and native == [['3']], (native, basis)
    failure('SELECT SUM(value) FROM sqlite.example.overflowing WHERE value >= 1', 'execute', 'integer overflow')
    failure(f'SELECT COUNT(*) FROM sqlite.example.{table}_missing', 'execute', 'no such table')
    assert query('SELECT SUM(value) FROM sqlite.example.mixed', 'source', ['double'])[0] == [['0']]
    failure('SELECT window_start, window_end, window_status, SUM(value) FROM sqlite.example.mixed '
            'WINDOW TUMBLING (ts UNIT unix_ms, INTERVAL 5 MINUTE)', 'aggregate_bind')
    assert query('SELECT SUM(value) FROM sqlite.example.samples WHERE value >= 7', 'source')[0] == [[None]]
    assert query('SELECT COUNT(*) AS n, SUM(value) AS total FROM sqlite.example.batches', 'source')[0] == [
        ['2050', '2102275']]


def main():
    host = Path(sys.argv[1]).resolve()
    fixture = host.parent / 'test_visualization_connectors_fixture'
    table = 'vis_e2e_' + uuid.uuid4().hex[:12]
    backends = ['mysql', 'postgres', 'clickhouse']
    aggregation = 'vis_e2e_' + uuid.uuid4().hex[:12]
    prepared = []
    def prepare(mode, backend, table=table):
        subprocess.run([str(fixture), mode, backend, table], check=True, capture_output=True, timeout=30)
    try:
        for backend in backends:
            prepare('seed', backend)
            prepared.append(backend)
            prepare('seed_aggregation', backend, aggregation)
        with tempfile.TemporaryDirectory(prefix='flowsql-semantic-queries-') as temporary:
            directory = Path(temporary)
            channels = [dict(type=backend, name=backend, dataset_instance_id=uuid.uuid4().hex,
                **Config().database(backend, 'driver', os.environ.get('FLOWSQL_TEST_LOCATION', 'native')))
                for backend in backends]
            config = directory / 'database.yml'
            config.write_text(json.dumps(dict(channels=dict(database_channels=channels))))
            config.chmod(0o600)
            with running_contract_host(host, directory) as (base, _, log):
                def execute(sql):
                    status, result = request(base + '/api/tasks/batch/execute', dict(sql_text=sql, mode='sync'))
                    assert status == 200 and result['status'] == 'completed', (sql, result)
                    validate('semanticContext', result['semantic_context'])
                    return result
                with sqlite3.connect(directory / 'input.db') as db:
                    db.execute(f'CREATE TABLE {aggregation}(ts INTEGER,app TEXT,ms INTEGER,wide INTEGER,amount DECIMAL(18,2))')
                    db.execute(f"INSERT INTO {aggregation} VALUES(0,'a',10,9007199254740993,1.25),(1000,'a',20,2,0),"
                               "(2000,'b',NULL,0,0),(299999,'a',NULL,0,0),(300000,'a',7,0,0),(300000,'a',5,0,0)")
                    db.execute('CREATE TABLE samples(value INTEGER)')
                    db.execute('INSERT INTO samples VALUES(1),(2),(3)')
                    db.execute('CREATE TABLE mixed(ts INTEGER, value INTEGER)')
                    db.execute("INSERT INTO mixed VALUES(0,'untyped')")
                    db.execute('CREATE TABLE batches(value INTEGER)')
                    db.executemany('INSERT INTO batches VALUES(?)', ((i,) for i in range(1, 2051)))
                    db.execute('CREATE TABLE overflowing(value INTEGER)')
                    db.execute('INSERT INTO overflowing VALUES(9223372036854775807),(1)')
                check_aggregations(base, execute, aggregation, backends)
                for backend in ['sqlite', *backends]:
                    name, relation = ('example', 'one') if backend == 'sqlite' else (backend, table)
                    locator = dict(kind='database_table', type=backend, name=name, table=relation)
                    source = f'{backend}.{name}.{relation}'
                    observed = call(base, 'describe-sql', dict(sql=f'DESC CHANNEL {backend}.{name} TABLE {relation}'))
                    saved = call(base, 'channels/save-description', dict(locator=locator, basis=observed['basis'],
                        editor_changes=dict(fields=dict(value=dict(definition='Captured delay', unit='ms'))),
                        confirmations=observed['checks'].get('required_confirmations', [])))
                    originals = []
                    for projection, condition, operation in [('*', ' WHERE 1=0', 'identity'),
                            ('value AS renamed', '', 'alias'), ('count(value) AS n', '', 'aggregate'),
                            ('sum(value) AS total', '', 'aggregate'), ('value+1 AS value', '', 'unknown')]:
                        result = execute(f'SELECT {projection} FROM {source}{condition}')
                        context = result['semantic_context']
                        assert context['fields'] and context['fields'][0]['operation']['kind'] == operation, result
                        if condition:
                            status, page = request(base + '/api/tasks/results/read', dict(task_id=result['task_id'],
                                result_id=result['results'][0]['result_id'], dataset_id='primary'))
                            assert status == 200 and page['rows'] == [] and page['total_rows'] == 0, page
                            assert len(result['result_columns']) > 1 and len(context['fields']) == len(result['result_columns'])
                        if projection.startswith('count'): assert context['fields'][0]['result_unit'] == '个'
                        if projection.startswith('sum'): assert context['fields'][0]['result_unit'] == 'ms', context
                        if operation == 'alias':
                            assert context['fields'][0]['state'] == 'known', context
                            assert context['sources'][0]['basis']['dictionary_ref'] == saved['dictionary_ref']
                        if operation == 'unknown': assert context['fields'][0]['source_field_id'] is None
                        originals.append(result)
                    observed = describe(base, locator)
                    call(base, 'channels/save-description', dict(locator=locator, basis=observed['basis'],
                        editor_changes=dict(fields=dict(value=dict(definition='New meaning'))),
                        confirmations=observed['checks'].get('required_confirmations', [])))
                    for original in originals:
                        status, historical = request(base + '/api/tasks/result', dict(task_id=original['task_id']))
                        assert status == 200 and historical['semantic_context'] == original['semantic_context']
                    print('PASS', backend, 'zero rows, alias, count, sum, unknown and historical identity', flush=True)
            # The driver log proves the failed pushdown was not followed by a detail scan or another attempt.
            reads = [line.split('sqlite.example: ', 1)[1] for line in log.read_text().splitlines()
                     if 'DatabaseChannel::CreateReader: executing query on sqlite.example: ' in line]
            assert len([q for q in reads if aggregation + '_missing' in q]) == 1
            overflow = [q for q in reads if 'overflowing' in q and 'LIMIT 0' not in q]
            assert len(overflow) == 1 and 'SUM(' in overflow[0], overflow
    finally:
        for backend in reversed(prepared):
            prepare('cleanup_aggregation', backend, aggregation)
            prepare('cleanup', backend)


if __name__ == '__main__': main()
