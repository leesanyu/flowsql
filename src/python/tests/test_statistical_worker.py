# Copyright (C) 2026 LIHUO. All rights reserved.
# Licensed under the MIT License.
import asyncio
import os
from pathlib import Path
import tempfile
import time
import unittest

import httpx
import numpy as np
import pyarrow as pa

from flowsql import worker
from flowsql.operator_registry import OperatorRegistry
from flowsql.statistical_operator import IMPLEMENTED
from flowsql.arrow_codec import encode_arrow_ipc_file


class StatisticalWorkerTest(unittest.IsolatedAsyncioTestCase):
    async def asyncSetUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.root = Path(self.temporary.name)
        worker.registry = OperatorRegistry()
        worker.registry.discover(self.root / 'operators')
        self.client = httpx.AsyncClient(transport=httpx.ASGITransport(app=worker.app), base_url='http://worker')

    async def asyncTearDown(self):
        await self.client.aclose()
        self.temporary.cleanup()

    async def test_empty_extension_directory_publishes_all_builtins(self):
        response = await self.client.get('/operators/python/list')
        self.assertEqual(response.status_code, 200)
        self.assertEqual({item['category'] + '.' + item['name'] for item in response.json()}, set(IMPLEMENTED))
        self.assertTrue(all(item['builtin'] and item['data_contract'] for item in response.json()))
        self.assertEqual(list((self.root / 'operators').iterdir()), [])
        item = response.json()[0]
        result = await self.client.post('/operators/python/source/stage', json={
            'filename': item['source_filename'], 'source': worker.registry.read_source(
                item['category'], item['name'])['source']})
        self.assertEqual(result.status_code, 400)
        self.assertIn('read-only', result.text)
        self.assertEqual((await self.client.get('/operators/python/list')).json(), response.json())

    def invocation(self, operator, parameters, frame, filename='sample_in'):
        category, name = operator.split('.')
        item = next(value for value in worker.registry.list_operators()
                    if value['category'] == category and value['name'] == name)
        prepared = worker.registry.prepare(category, name, item['component_revision'], parameters, [], {})
        path = self.root / filename
        encode_arrow_ipc_file(frame, str(path))
        return dict(input=str(path), component_revision=item['component_revision'],
                    invocation_token=prepared['invocation_token'])

    async def test_five_production_operators_publish_complete_typed_manifests(self):
        frame = pa.table({'x': [1., 2., 3., 4., 100., 6.], 'y': [2., 4., 6., 8., 200., 12.],
                          'group': ['a', 'a', 'a', 'b', 'b', 'b'], 'other': ['u', 'v', 'u', 'u', 'v', 'v'],
                          'id': pa.array([2**64 - i - 1 for i in range(6)], type=pa.uint64()),
                          'time': pa.array([0, 0, 1, 2, 3, None], type=pa.timestamp('us', tz='Asia/Shanghai'))})
        for operator, parameters in [
            ('statistic.basic', {'features': '["x","y"]'}),
            ('statistic.hist', {'value_column': 'x'}),
            ('statistic.correlation', {'features': '["x","y"]'}),
            ('explore.anova', {'value_column': 'y', 'group': 'group'}),
            ('explore.chisquare', {'col1': 'group', 'col2': 'other'}),
        ]:
            parameters.update(id_columns='["id"]', time_column='time')
            response = await self.client.post('/operators/python/work/' + operator.replace('.', '/'),
                                               json=self.invocation(operator, parameters, frame))
            self.assertEqual(response.status_code, 200, response.text)
            manifest = response.json()
            self.assertEqual(manifest['datasets'][0]['dataset_id'], 'primary')
            tables = {entry['dataset_id']: pa.ipc.open_stream(entry['path']).read_all()
                      for entry in manifest['datasets']}
            self.assertEqual(tables['samples'].schema.field('time_value').type, frame.schema.field('time').type)
            self.assertEqual(tables['samples']['id_0'].to_pylist(), frame['id'].to_pylist())
            self.assertEqual(manifest['basis']['population']['valid_rows'], 6)
            self.assertTrue(manifest['views'])

    async def test_error_never_publishes_output_and_keeps_health_available(self):
        frame = pa.table({'x': [1., float('inf')]})
        body = self.invocation('statistic.basic', {'features': '["x"]'}, frame)
        response = await self.client.post('/operators/python/work/statistic/basic', json=body)
        self.assertEqual(response.status_code, 500)
        self.assertIn('non-finite', response.text)
        self.assertFalse(list(self.root.glob('sample_out*')))
        self.assertEqual((await self.client.get('/operators/python/health')).status_code, 200)

    async def test_actual_child_cancel_reaps_pid_and_does_not_block_health(self):
        frame = pa.table({f'x{i}': np.arange(50000, dtype=float) for i in range(16)})
        body = self.invocation('statistic.basic', {'features': '[' + ','.join(f'"x{i}"' for i in range(16)) + ']'},
                               frame)
        pending = asyncio.create_task(self.client.post('/operators/python/work/statistic/basic', json=body))
        started = time.monotonic()
        child = None
        while time.monotonic() - started < 5:
            children = set()
            for path in Path('/proc/self/task').glob('*/children'):
                children.update(path.read_text().split())
            for pid in children:
                path = Path('/proc') / pid / 'cmdline'
                if path.exists() and b'flowsql.statistical_child' in path.read_bytes():
                    child = int(pid)
                    break
            if child:
                break
            await asyncio.sleep(.01)
        self.assertIsNotNone(child)
        self.assertFalse(pending.done())
        check = time.monotonic()
        self.assertEqual((await self.client.get('/operators/python/health')).status_code, 200)
        self.assertLess(time.monotonic() - check, .5)
        os.unlink(body['input'])
        response = await asyncio.wait_for(pending, 2)
        self.assertEqual(response.status_code, 500)
        self.assertFalse(Path(f'/proc/{child}').exists())
        self.assertFalse(list(self.root.glob('sample_out*')))


if __name__ == '__main__':
    unittest.main()
