# Copyright (C) 2026 LIHUO. All rights reserved.
# Licensed under the MIT License.
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import jsonschema
import numpy as np
import pyarrow as pa

from flowsql.statistical_analysis import analyze
from flowsql.statistical_contract import resolve_parameters, result_schemas, validate_results
from flowsql.operator_registry import OperatorRegistry
from flowsql.operator_base import execute_analysis
from flowsql.statistical_operator import IMPLEMENTED


class StatisticalAnalysisTest(unittest.TestCase):
    def test_field_controls_declare_source_names_and_units(self):
        schema = pa.schema([pa.field('latency', pa.float64(), metadata={b'unit': b'ms'}),
                            pa.field('bytes', pa.float64(), metadata={b'unit': b'B'})])
        frame = pa.Table.from_arrays([[1., 2.], [3., 5.]], schema=schema)
        _, analysis = self.check('statistic.basic', {'features': '["latency","bytes"]'}, frame)
        distribution = next(view for view in analysis['views'] if view['view_id'] == 'distribution')
        self.assertEqual([option['x_label'] for option in distribution['controls'][0]['options']],
                         ['latency (ms)', 'bytes (B)'])

    def check(self, operator, parameters, frame):
        parameters = resolve_parameters(operator, parameters)
        primary, analysis = analyze(operator, parameters, frame)
        tables = dict(primary=primary, **analysis['auxiliary'])
        displays = [name.removeprefix('display_') for name in tables if name.startswith('display_')]
        validate_results(result_schemas(operator, parameters, frame.schema, display_sources=displays), tables)
        root = Path(__file__).resolve().parents[3]
        schema = json.loads((root / 'config/task-results/api.schema.json').read_text())
        schema['$ref'] = '#/$defs/view'
        for view in analysis['views']:
            jsonschema.Draft202012Validator(schema).validate(view)
            table = tables[view['dataset_id']]
            for identity in view['mapping'].values():
                self.assertLess(int(identity[1:]), table.num_columns)
        self.assertEqual(analysis['basis']['parameters'], parameters)
        return tables, analysis

    def test_all_five_views_use_actual_fields_and_complete_members(self):
        table = pa.table({'x': [1., 2., 3., 4., 100., None], 'y': [2., 4., 6., 8., 200., 12.],
                          'group': ['a', 'a', 'a', 'b', 'b', 'b'], 'other': ['u', 'v', 'u', 'u', 'v', 'v']})
        for operator, parameters in [
            ('statistic.basic', {'features': '["x","y"]'}),
            ('statistic.hist', {'value_column': 'x', 'edges': '[0,2,100]'}),
            ('statistic.correlation', {'features': '["x","y"]', 'null_policy': 'drop'}),
            ('explore.anova', {'value_column': 'y', 'group': 'group'}),
            ('explore.chisquare', {'col1': 'group', 'col2': 'other'}),
        ]:
            with self.subTest(operator=operator):
                tables, analysis = self.check(operator, parameters, table)
                self.assertTrue(analysis['views'])
                if operator == 'statistic.correlation':
                    heat = analysis['views'][0]
                    self.assertEqual(heat['options']['color_min'], -1)
                    self.assertEqual(heat['drilldown']['view_id'], 'pairs')
                    self.assertEqual(tables['primary']['x_field_id'].to_pylist(), ['f1', 'f1', 'f2', 'f2'])
                if operator == 'explore.chisquare':
                    self.assertEqual(len(analysis['views'][0]['selection']['additional_matches']), 1)

    def test_constant_empty_and_nonuniform_histogram_geometry(self):
        tables, analysis = self.check('statistic.hist', {'value_column': 'x'}, pa.table({'x': [5., 5.]}))
        self.assertEqual(analysis['views'][0]['kind'], 'bar')
        self.assertEqual(tables['primary']['count'].to_pylist(), [2])
        _, analysis = self.check('statistic.hist', {'value_column': 'x', 'edges': '[0,1,3]'},
                                 pa.table({'x': [0., .5, 1., 2., 3.]}))
        self.assertEqual(analysis['views'][0]['mapping']['count'], 'f7')
        self.check('statistic.basic', {'features': '["x"]'}, pa.table({'x': pa.array([], type=pa.float64())}))

    def test_display_is_reproducible_and_keeps_full_valid_row_identity(self):
        frame = pa.table({'x': np.arange(5002, dtype=float), 'y': np.arange(5002, dtype=float) * 2})
        params = {'features': '["x","y"]'}
        tables, analysis = self.check('statistic.correlation', params, frame)
        self.assertEqual(tables['samples'].num_rows, 5002)
        self.assertEqual(tables['display_samples'].num_rows, 5000)
        self.assertEqual(len(set(tables['display_samples']['row_id'].to_pylist())), 5000)
        repeated, _ = self.check('statistic.correlation', params, frame)
        self.assertTrue(tables['display_samples'].equals(repeated['display_samples']))
        self.assertEqual(analysis['views'][1]['options']['sample']['total'], 5002)

    def test_builtin_registration_requires_no_extension_files(self):
        with tempfile.TemporaryDirectory() as temporary:
            registry = OperatorRegistry()
            registry.discover(temporary)
            metadata = registry.list_operators()
            self.assertEqual({value['category']+'.'+value['name'] for value in metadata},set(IMPLEMENTED))
            self.assertTrue(all(value['builtin'] for value in metadata))
            self.assertEqual(list(Path(temporary).iterdir()), [])
            registry.reload(temporary)
            self.assertEqual(registry.list_operators(), metadata)
            item = next(value for value in metadata if value['name'] == 'basic')
            prepared = registry.prepare('statistic', 'basic', item['component_revision'],
                                         {'features': '["x"]'}, [], {})
            self.assertEqual(prepared['normalized_config']['features'], ['x'])
            op = registry.take_invocation('statistic', 'basic', item['component_revision'],
                                           prepared['invocation_token'])
            primary, analysis = execute_analysis(op, pa.table({'x': [1., 2., 3., 4., 100.]}))
            self.assertEqual(primary['mean'].to_pylist(), [22.])
            self.assertIn('samples', analysis['auxiliary'])

    def test_builtin_revision_changes_with_package_and_retains_old_snapshot(self):
        with tempfile.TemporaryDirectory() as temporary:
            registry = OperatorRegistry()
            registry.discover(temporary)
            original = registry.get_component('statistic', 'basic')
            with patch('flowsql.builtin_operators.implementation_digest', return_value='changed-package'):
                registry.reload(temporary)
            self.assertNotEqual(registry.get_component('statistic', 'basic').revision, original.revision)
            self.assertIs(registry.get_component('statistic', 'basic', original.revision), original)
            self.assertEqual(list(Path(temporary).iterdir()), [])

    def test_builtin_and_uploaded_extension_coexist(self):
        with tempfile.TemporaryDirectory() as temporary:
            registry = OperatorRegistry()
            registry.discover(temporary)
            source = ('from flowsql import OperatorBase, register_operator\n'
                      '@register_operator(category="custom", name="demo")\n'
                      'class Demo(OperatorBase):\n    def work(self, frame): return frame\n')
            pending = registry.stage_source('custom.py', source)
            registry.transition(pending['token'], 'activate')
            registry.transition(pending['token'], 'finalize')
            registry.reload(temporary)
            self.assertEqual(len(registry.list_operators()), len(IMPLEMENTED) + 1)
            custom = next(item for item in registry.list_operators() if item['category'] == 'custom')
            self.assertFalse(custom['builtin'])
            self.assertEqual(registry.read_source('custom', 'demo')['source'], source)

    def test_builtin_overrides_fail_without_replacing_published_registry(self):
        with tempfile.TemporaryDirectory() as temporary:
            registry = OperatorRegistry()
            registry.discover(temporary)
            original = registry.list_operators()
            source = ('from flowsql import OperatorBase, register_operator\n'
                      '@register_operator(category="STATISTIC", name="BASIC")\n'
                      'class Demo(OperatorBase):\n    def work(self, frame): return frame\n')
            builtin = registry.read_source('statistic', 'basic')
            for filename, candidate in [(builtin['filename'], builtin['source']),
                                        (builtin['filename'].upper().replace('.PY', '.py'), source),
                                        ('custom.py', source)]:
                with self.subTest(filename=filename):
                    with self.assertRaises(ValueError):
                        registry.stage_source(filename, candidate)
                    self.assertEqual(registry.list_operators(), original)
            path = Path(temporary) / 'custom.py'
            path.write_text(source)
            with self.assertRaises(ValueError):
                registry.reload(temporary)
            self.assertEqual(registry.list_operators(), original)
            path.unlink()
            (Path(temporary) / builtin['filename']).write_text(builtin['source'])
            with self.assertRaises(ValueError):
                registry.reload(temporary)
            self.assertEqual(registry.list_operators(), original)


if __name__ == '__main__':
    unittest.main()
