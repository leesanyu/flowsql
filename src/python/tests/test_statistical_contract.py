# Copyright (C) 2026 LIHUO. All rights reserved.
# Licensed under the MIT License.
"""Executable parameter and output boundaries; no algorithm implementation claims."""
import json
import copy
from pathlib import Path
import unittest

import jsonschema
import pyarrow as pa
import numpy as np
from scipy import stats
from sklearn.decomposition import PCA
from sklearn.cluster import KMeans
from sklearn.ensemble import IsolationForest
from sklearn.linear_model import LinearRegression
from sklearn.metrics import roc_auc_score, average_precision_score, confusion_matrix, roc_curve
from sklearn.tree import DecisionTreeClassifier
from threadpoolctl import threadpool_limits

from flowsql.statistical_contract import (
    operator_contract, resolve_parameters, result_schemas, validate_results,
)
from flowsql.arrow_codec import encode_arrow_ipc


CASES = {
    'statistic.basic': {'features': '["x","y"]'},
    'statistic.hist': {'value_column': 'x'},
    'statistic.correlation': {'features': '["x","y"]'},
    'explore.pca': {'features': '["x","y"]', 'n_components': '2'},
    'explore.kmeans': {'features': '["x","y"]', 'k': '2'},
    'explore.isolation_forest': {'features': '["x","y"]'},
    'explore.regression': {'features': '["x","y"]', 'target': 'numeric_target'},
    'explore.logit': {'features': '["x","y"]', 'target': 'category', 'positive_class': '"yes"'},
    'explore.decisiontree': {'features': '["x","y"]', 'target': 'category', 'task': 'classification'},
    'explore.anova': {'value_column': 'x', 'group': 'category'},
    'explore.chisquare': {'col1': 'category', 'col2': 'other'},
}

INPUT = pa.schema([
    pa.field('x', pa.float64()), pa.field('y', pa.int64()), pa.field('z', pa.float32()),
    pa.field('numeric_target', pa.float64()), pa.field('category', pa.string()),
    pa.field('other', pa.bool_()), pa.field('identifier', pa.uint64(), nullable=False),
    pa.field('when', pa.timestamp('us', tz='Asia/Shanghai')),
])


class StatisticalViewContractTest(unittest.TestCase):
    def validate(self, view, report=False):
        root = Path(__file__).resolve().parents[3]
        filename = 'diagnosis-artifacts' if report else 'task-results'
        schema = json.loads((root / f'config/{filename}/api.schema.json').read_text())
        if report:
            block = {k: v for k, v in view.items() if k not in {'view_id', 'dataset_id'}}
            block.update(block_id=view['view_id'], evidence_id='evidence_1')
            if view['kind'] == 'box':
                block['mapping'] = dict(block['mapping'])
                block['mapping']['group'] = block['mapping'].pop('x')
            if 'selection' in block:
                block['selection'] = copy.deepcopy(block['selection'])
                block['selection']['evidence_id'] = block['selection'].pop('dataset_id')
                if 'lookup' in block['selection']:
                    join = block['selection']['lookup']
                    join['evidence_id'] = join.pop('dataset_id')
            schema['$ref'] = '#/definitions/block'
            jsonschema.Draft4Validator(schema).validate(block)
        else:
            schema['$ref'] = '#/$defs/view'
            jsonschema.Draft202012Validator(schema).validate(view)

    def test_view_and_report_control_contracts(self):
        view = dict(view_id='roc', kind='line', dataset_id='roc',
                    mapping=dict(x='f4', y='f5', order='f1'),
                    filters=[dict(field_id='f0', op='eq', value=dict(type='string', value='validation'))],
                    controls=[dict(control_id='partition', label='评价分区', kind='filter', field_id='f0', default=1,
                                   options=[dict(label=v, value=dict(type='string', value=v))
                                            for v in ['train', 'validation']])],
                    options=dict(x_type='value', x_min=0, x_max=1, y_min=0, y_max=1, line_step='start'))
        for report in [False, True]:
            with self.subTest(report=report):
                self.validate(view, report)
                for mutate in [lambda v: v['controls'][0].update(kind='expression'),
                               lambda v: v['filters'][0].update(op='sql'),
                               lambda v: v['options'].update(line_step='smooth'),
                               lambda v: v['controls'][0].update(default=-1),
                               lambda v: v['mapping'].update(order='unknown'),
                               lambda v: v['filters'][0].update(value={'type': 'float64', 'value': 1})]:
                    bad = copy.deepcopy(view)
                    mutate(bad)
                    with self.assertRaises(jsonschema.ValidationError):
                        self.validate(bad, report)

    def test_drilldown_lookup_time_and_outlier_contracts(self):
        heat = dict(view_id='correlation', kind='heatmap', dataset_id='primary',
                    mapping=dict(x='f0', y='f1', value='f2'),
                    drilldown=dict(view_id='pairs', x_field='f5', y_field='f6'))
        box = dict(view_id='box', kind='box', dataset_id='box_plot',
                   mapping=dict(x='f0', lower='f1', q1='f2', median='f3', q3='f4', upper='f5',
                                outlier='f6', row_id='f7'))
        tree = dict(view_id='tree', kind='tree', dataset_id='nodes',
                    mapping=dict(node='f0', parent='f1', label='f5', count='f7'),
                    selection=dict(dataset_id='members', source_field='f0', target_field='f0',
                                   lookup=dict(dataset_id='primary', source_field='f1', target_field='f0')))
        timeline = dict(view_id='time', kind='scatter', dataset_id='primary',
                        mapping=dict(x='f2', y='f3', row_id='f0'),
                        options=dict(x_type='time', time_unit='us', timezone='Asia/Shanghai'))
        for view in [heat, box, tree, timeline]:
            self.validate(view)
        for view in [heat, box, tree, timeline]:
            self.validate(view, True)
        bad = copy.deepcopy(heat)
        bad['drilldown']['x_field'] = 'x'
        with self.assertRaises(jsonschema.ValidationError):
            self.validate(bad)
        bad = copy.deepcopy(timeline)
        bad['options']['time_unit'] = 'guess'
        with self.assertRaises(jsonschema.ValidationError):
            self.validate(bad)


class StatisticalReferenceTest(unittest.TestCase):
    """Independent reference anchors, retained when production algorithms arrive."""
    @classmethod
    def setUpClass(cls):
        cls.thread_limit = threadpool_limits(limits=1)

    @classmethod
    def tearDownClass(cls):
        cls.thread_limit.restore_original_limits()

    def test_description_histogram_and_correlation(self):
        values = np.array([1, 2, 3, 4, 100], dtype=float)
        np.testing.assert_allclose(np.quantile(values, [.25, .5, .75], method='linear'), [2, 3, 4])
        self.assertEqual(np.mean(values), 22)
        self.assertAlmostEqual(np.var(values, ddof=1), 1902.5)
        np.testing.assert_array_equal(np.histogram([0, 1, 2, 3, 4], [0, 2, 4])[0], [2, 3])
        counts, edges = np.histogram([0, .5, 1, 2, 3], [0, 1, 3])
        np.testing.assert_allclose(counts / (5 * np.diff(edges)), [.4, .3])
        self.assertAlmostEqual(stats.spearmanr([1, 1, 2, 3], [1, 2, 2, 3]).statistic, 5 / 6)

    def test_anova_and_chisquare(self):
        self.assertAlmostEqual(stats.f_oneway([1, 2, 3], [4, 5, 6]).statistic, 13.5)
        chi = stats.chi2_contingency([[10, 20], [20, 10]], correction=False)
        self.assertAlmostEqual(chi.statistic, 20 / 3)
        self.assertAlmostEqual(np.sqrt(chi.statistic / 60), 1 / 3)

    def test_pca_kmeans_and_isolation_forest(self):
        x = np.array([[-2., -4.], [-1., -2.], [1., 2.], [2., 4.]])
        pca = PCA(n_components=1, svd_solver='full', whiten=False).fit(x)
        self.assertAlmostEqual(pca.explained_variance_ratio_[0], 1)
        np.testing.assert_allclose(pca.inverse_transform(pca.transform(x)), x, atol=1e-14)
        kmeans = KMeans(n_clusters=2, init='k-means++', n_init=10, algorithm='lloyd',
                        random_state=42, max_iter=300).fit(x[:, :1])
        np.testing.assert_allclose(np.sort(kmeans.cluster_centers_[:, 0]), [-1.5, 1.5])
        self.assertAlmostEqual(kmeans.inertia_, 1)
        data = np.array([[0.], [.1], [.2], [.3], [8.]])
        forest = IsolationForest(n_estimators=100, max_samples=5, contamination='auto',
                                 random_state=42, n_jobs=1).fit(data)
        scores = -forest.score_samples(data)
        np.testing.assert_allclose(scores, [.4317145667870241, .35784758758336327, .3589150937785485,
                                           .43300242785019105, .7314236268742241], rtol=1e-12)
        self.assertEqual(-forest.offset_, .5)
        np.testing.assert_array_equal(scores > .5, [False, False, False, False, True])
        self.assertGreater(scores[-1], .7)

    def test_ols_curves_and_tree(self):
        model = LinearRegression(fit_intercept=True).fit(np.array([[0.], [1.], [2.], [3.]]), [1., 3., 5., 7.])
        self.assertAlmostEqual(model.intercept_, 1)
        self.assertAlmostEqual(model.coef_[0], 2)
        truth, scores = [0, 0, 1, 1], [.1, .4, .35, .8]
        np.testing.assert_array_equal(confusion_matrix(truth, np.array(scores) >= .5), [[2, 0], [1, 1]])
        self.assertAlmostEqual(roc_auc_score(truth, scores), .75)
        self.assertAlmostEqual(average_precision_score(truth, scores), 5 / 6)
        fpr, tpr, _ = roc_curve(truth, scores, drop_intermediate=False)
        np.testing.assert_allclose(fpr, [0, 0, .5, .5, 1])
        np.testing.assert_allclose(tpr, [0, .5, .5, 1, 1])
        tree = DecisionTreeClassifier(max_depth=4, min_samples_leaf=1, random_state=42).fit(
            np.array([[0.], [1.], [2.], [3.]]), truth)
        self.assertEqual(tree.tree_.node_count, 3)
        self.assertAlmostEqual(tree.tree_.threshold[0], 1.5)
        np.testing.assert_array_equal(tree.decision_path([[0.], [3.]]).toarray(), [[1, 1, 0], [1, 0, 1]])


class StatisticalContractTest(unittest.TestCase):
    def test_catalog_physical_structures_are_not_json_row_schemas(self):
        fixed = operator_contract('statistic.basic')
        declared = fixed['resources']['primary']['fields']
        expected = self.layouts('statistic.basic')['primary']
        self.assertEqual(declared, [dict(name=field.name, nullable=field.nullable,
            type=dict(system='arrow', name=str(field.type), parameters={})) for field in expected])
        dynamic = operator_contract('explore.pca')
        self.assertNotIn('structure_ref', dynamic['outputs'][0])
        self.assertIn('patternProperties', dynamic['resources']['primary_row'])

    def parameters(self, operator, **overrides):
        return resolve_parameters(operator, dict(CASES[operator], **overrides))

    def layouts(self, operator, schema=INPUT, **overrides):
        return result_schemas(operator, self.parameters(operator, **overrides), schema)

    def test_all_declarations_use_the_existing_machine_contract(self):
        root = Path(__file__).resolve().parents[3]
        schema = json.loads((root / 'config/semantics/documents.schema.json').read_text())
        for operator, supplied in CASES.items():
            with self.subTest(operator=operator):
                declaration = operator_contract(operator)
                jsonschema.Draft202012Validator(schema).validate(declaration)
                self.assertEqual(declaration['operator']['category'] + '.' + declaration['operator']['name'], operator)
                self.assertEqual(len(declaration['outputs']), 1)  # Auxiliary tables are not SQL output ports.
                self.assertEqual(declaration['outputs'][0]['port_id'], 'primary')
                jsonschema.Draft202012Validator(declaration['configuration']['invocation_schema']).validate(supplied)
                normalized = declaration['configuration']['normalized_config_schema']
                jsonschema.Draft202012Validator(normalized).validate(self.parameters(operator))
                self.assertIn('primary', self.layouts(operator))

    def test_defaults_are_actual_parsed_values_and_independent(self):
        pca = self.parameters('explore.pca')
        self.assertEqual((pca['standardize'], pca['svd_solver'], pca['whiten']), ('zscore', 'full', False))
        kmeans = self.parameters('explore.kmeans')
        self.assertEqual((kmeans['n_init'], kmeans['max_iter'], kmeans['algorithm'], kmeans['seed']),
                         (10, 300, 'lloyd', 42))
        logit = self.parameters('explore.logit')
        self.assertEqual((logit['evaluation'], logit['validation_fraction'], logit['threshold'],
                          logit['standardize'], logit['solver'], logit['C']),
                         ('holdout', 0.2, 0.5, 'none', 'lbfgs', 1.0))
        first = operator_contract('explore.pca')
        first['configuration']['invocation_schema']['properties'].clear()
        self.assertIn('features', operator_contract('explore.pca')['configuration']['invocation_schema']['properties'])
        pca['features'].clear()
        self.assertEqual(self.parameters('explore.pca')['features'], ['x', 'y'])

    def test_string_channel_rejects_invalid_and_ambiguous_parameters(self):
        invalid = [
            ('statistic.basic', {'features': '[]'}),
            ('statistic.basic', {'features': '["x","x"]'}),
            ('statistic.basic', {'features': '[1]'}),
            ('statistic.basic', {'features': '"x"'}),
            ('statistic.basic', {'features': '["x"]', 'unknown': '1'}),
            ('statistic.basic', {'features': ['x']}),
            ('statistic.correlation', {'features': '["x"]'}),
            ('statistic.hist', {'value_column': 'x', 'bins': '2.0'}),
            ('statistic.hist', {'value_column': 'x', 'bins': 'true'}),
            ('statistic.hist', {'value_column': 'x', 'bins': '0'}),
            ('statistic.hist', {'value_column': 'x', 'bins': '101'}),
            ('statistic.hist', {'value_column': 'x', 'bins': '2', 'edges': '[0,1,2]'}),
            ('statistic.hist', {'value_column': 'x', 'edges': '[0,0,1]'}),
            ('statistic.hist', {'value_column': 'x', 'edges': '[1,0]'}),
            ('statistic.hist', {'value_column': 'x', 'edges': '[0,NaN]'}),
            ('statistic.hist', {'value_column': 'x', 'edges': '[0,9007199254740993]'}),
            ('statistic.hist', {'value_column': 'x', 'edges': '[0,' + '1' * 400 + ']'}),
            ('explore.kmeans', {'features': '["x"]', 'k': '65'}),
            ('explore.pca', {'features': '["x"]', 'n_components': '2'}),
            ('explore.regression', {'features': '["x"]', 'target': 'x'}),
            ('explore.regression', {'features': '["x"]', 'target': 'numeric_target', 'validation_fraction': '1'}),
            ('explore.logit', {'features': '["x"]', 'target': 'category', 'positive_class': 'null'}),
            ('explore.logit', {'features': '["x"]', 'target': 'category', 'positive_class': '1.2'}),
            ('explore.logit', {'features': '["x"]', 'target': 'category', 'positive_class': '"yes"', 'C': 'Infinity'}),
            ('explore.anova', {'value_column': 'x', 'group': 'x'}),
            ('explore.chisquare', {'col1': 'category', 'col2': 'category'}),
            ('explore.chisquare', {}),
        ]
        for operator, parameters in invalid:
            with self.subTest(operator=operator, parameters=parameters):
                with self.assertRaises(ValueError):
                    resolve_parameters(operator, parameters)
        with self.assertRaisesRegex(ValueError, 'operator'):
            operator_contract('explore.unknown')

    def test_histogram_edges_do_not_silently_enable_default_bins(self):
        self.assertEqual(self.parameters('statistic.hist')['bins'], 10)
        edges = self.parameters('statistic.hist', edges='[0,1,3]')
        self.assertEqual(edges['edges'], [0, 1, 3])
        self.assertNotIn('bins', edges)
        self.assertEqual(self.parameters('explore.isolation_forest')['contamination'], 'auto')
        self.assertEqual(self.parameters('explore.isolation_forest', contamination='0.1')['contamination'], 0.1)
        for value in ['0', '0.6', 'NaN', '"auto"']:
            with self.subTest(value=value), self.assertRaises(ValueError):
                self.parameters('explore.isolation_forest', contamination=value)

    def test_input_roles_require_real_unambiguous_fields_and_types(self):
        for features in ['["absent"]', '["category"]', '["other"]']:
            with self.subTest(features=features), self.assertRaises(ValueError):
                self.layouts('statistic.basic', features=features)
        duplicate = pa.schema([pa.field('x', pa.float64()), pa.field('x', pa.float64())])
        with self.assertRaises(ValueError):
            self.layouts('statistic.hist', schema=duplicate)
        with self.assertRaises(ValueError):
            self.layouts('explore.logit', positive_class='1')  # Typed string target cannot use integer positive class.
        with self.assertRaises(ValueError):
            self.layouts('explore.chisquare', col1='x')
        with self.assertRaises(ValueError):
            self.layouts('statistic.hist', time_column='x')  # No guessing a numeric timestamp unit.

    def test_sample_identity_and_source_types_survive_role_mapping(self):
        layouts = self.layouts('explore.pca', id_columns='["identifier"]', time_column='when')
        primary = layouts['primary']
        self.assertEqual(primary.names, ['row_id', 'feature_0', 'feature_1', 'id_0', 'time_value', 'pc_1', 'pc_2'])
        self.assertEqual(primary.field('row_id'), pa.field('row_id', pa.uint64(), nullable=False))
        self.assertEqual(primary.field('id_0').type, pa.uint64())
        self.assertFalse(primary.field('id_0').nullable)
        self.assertEqual(primary.field('time_value').type, pa.timestamp('us', tz='Asia/Shanghai'))
        self.assertTrue(primary.field('time_value').nullable)
        self.assertFalse(primary.field('feature_1').nullable)
        self.assertTrue(self.layouts('statistic.basic')['samples'].field('feature_1').nullable)
        self.assertTrue(self.layouts('statistic.hist')['samples'].field('bin_index').nullable)
        self.assertEqual(layouts['excluded'].field('row_id').type, pa.uint64())

    def test_integer_positive_class_and_identity_do_not_pass_through_float(self):
        schema = INPUT.append(pa.field('integer_target', pa.uint64()))
        positive = str(2**64 - 1)
        layout = self.layouts('explore.logit', schema=schema, target='integer_target', positive_class=positive)
        self.assertEqual(layout['primary'].field('predicted_class').type, pa.uint64())
        for invalid in [str(2**64), '-1', 'true']:
            with self.subTest(positive_class=invalid), self.assertRaises(ValueError):
                self.layouts('explore.logit', schema=schema, target='integer_target', positive_class=invalid)
        primary = layout['primary']
        data = {field.name: [None if field.nullable else 0] for field in primary}
        data.update(row_id=[7], feature_0=[1.0], feature_1=[2.0], target_value=[2**64 - 1],
                    positive_probability=[0.8], predicted_class=[2**64 - 1], partition=['validation'])
        table = pa.Table.from_pydict(data, schema=primary)
        validate_results({'primary': primary}, {'primary': table})
        self.assertEqual(table['predicted_class'][0].as_py(), 2**64 - 1)

    def test_fixed_statistics_layouts_and_nullability(self):
        basic = self.layouts('statistic.basic')
        self.assertEqual(set(basic), {'primary', 'histograms', 'boxes', 'box_plot', 'outliers', 'samples', 'excluded'})
        self.assertEqual(basic['primary'].names, ['feature', 'n_valid', 'n_null', 'min', 'max', 'mean', 'std',
                                                'q25', 'median', 'q75', 'p95', 'p99'])
        self.assertTrue(basic['primary'].field('std').nullable)
        self.assertFalse(basic['primary'].field('n_valid').nullable)
        hist = self.layouts('statistic.hist')['primary']
        self.assertEqual(hist.names, ['feature', 'bin_index', 'lower', 'upper', 'right_closed', 'count',
                                      'proportion', 'density', 'n_valid'])
        self.assertTrue(hist.field('density').nullable)
        correlation = self.layouts('statistic.correlation')['primary']
        self.assertTrue(correlation.field('coefficient').nullable)
        self.assertTrue(correlation.field('undefined_reason').nullable)
        self.assertIn('x_field_id', correlation.names)
        self.assertIn('pearson_residual', self.layouts('explore.chisquare')['contingency'].names)
        self.assertIn('eta_squared', self.layouts('explore.anova')['primary'].names)

    def test_dynamic_components_and_projection_layouts(self):
        one = self.layouts('explore.pca', n_components='1')['primary']
        self.assertIn('pc_1', one.names)
        self.assertNotIn('pc_2', one.names)
        two = self.layouts('explore.kmeans')
        self.assertNotIn('projection', two)
        three = self.layouts('explore.kmeans', features='["x","y","z"]')
        self.assertEqual(three['projection'].names, ['row_id', 'projection_1', 'projection_2', 'cluster'])
        self.assertEqual(three['projection_centers'].names, ['feature', 'center'])
        self.assertIn('preprocessing', three)
        self.assertIn('projection_loadings', three)
        self.assertIn('projection_explained', three)

    def test_supervised_partitions_class_types_and_tree_paths(self):
        logit = self.layouts('explore.logit')
        self.assertIn('partition', logit['primary'].names)
        self.assertEqual(logit['primary'].field('predicted_class').type, pa.string())
        self.assertEqual(logit['confusion'].field('actual_class').type, pa.string())
        self.assertTrue(logit['roc'].field('threshold').nullable)
        self.assertTrue(logit['pr'].field('endpoint').nullable)
        self.assertEqual(logit['roc'].field('point_index').type, pa.int32())
        boolean = self.layouts('explore.logit', target='other', positive_class='true')
        self.assertEqual(boolean['primary'].field('predicted_class').type, pa.bool_())
        tree = self.layouts('explore.decisiontree')
        self.assertEqual(tree['members'].names, ['node_id', 'row_id', 'partition'])
        for field in ['parent_id', 'branch', 'feature', 'threshold']:
            self.assertTrue(tree['nodes'].field(field).nullable)
        regression = self.layouts('explore.decisiontree', task='regression', target='numeric_target')
        self.assertIn('residual', regression['primary'].names)
        self.assertNotIn('confusion', regression)
        self.assertEqual(regression['nodes'].field('prediction').type, pa.float64())

    def test_optional_display_tables_are_explicit_and_keep_field_identity(self):
        parameters = self.parameters('explore.logit')
        layout = result_schemas('explore.logit', parameters, INPUT, display_sources=('primary', 'roc', 'pr'))
        for source in ['primary', 'roc', 'pr']:
            self.assertTrue(layout[source].equals(layout['display_' + source], check_metadata=True))
        with self.assertRaises(ValueError):
            result_schemas('explore.logit', parameters, INPUT, display_sources=('missing',))
        with self.assertRaises(ValueError):
            result_schemas('explore.logit', parameters, INPUT, display_sources=('coefficients',))

    def test_empty_analysis_preserves_all_declared_schemas(self):
        for operator in CASES:
            with self.subTest(operator=operator):
                layouts = self.layouts(operator)
                datasets = {name: pa.Table.from_batches([], schema=schema) for name, schema in layouts.items()}
                validate_results(layouts, datasets)

    def test_worker_arrow_encoding_keeps_empty_and_populated_result_contracts(self):
        layouts = self.layouts('statistic.basic')
        datasets = {name: pa.Table.from_batches([], schema=schema) for name, schema in layouts.items()}
        datasets['primary'] = pa.Table.from_pylist([
            dict(feature='x', n_valid=0, n_null=3, min=None, max=None, mean=None, std=None,
                 q25=None, median=None, q75=None, p95=None, p99=None),
        ], schema=layouts['primary'])
        encoded = {}
        for name, table in datasets.items():
            with pa.ipc.open_stream(encode_arrow_ipc(table)) as reader:
                encoded[name] = reader.read_all()
        validate_results(layouts, encoded)
        self.assertEqual(encoded['primary']['n_null'][0].as_py(), 3)
        self.assertIsNone(encoded['primary']['mean'][0].as_py())

    def test_missing_extra_wrong_order_type_and_null_are_boundary_errors(self):
        schema = pa.schema([pa.field('row_id', pa.uint64(), nullable=False),
                            pa.field('value', pa.float64(), nullable=True)])
        good = pa.Table.from_pylist([{'row_id': 0, 'value': None}, {'row_id': 2, 'value': 1.0}], schema=schema)
        validate_results({'primary': schema}, {'primary': good})
        bad = [{}, {'primary': good, 'extra': good}, {'primary': good.select(['value', 'row_id'])},
               {'primary': pa.table({'row_id': [0], 'value': [1]})},
               {'primary': pa.Table.from_pylist([{'row_id': None, 'value': 1}], schema=schema)}]
        for datasets in bad:
            with self.subTest(datasets=list(datasets)), self.assertRaises(ValueError):
                validate_results({'primary': schema}, datasets)

    def test_nonfinite_values_fail_in_every_table_and_chunk(self):
        schema = pa.schema([pa.field('value', pa.float64(), nullable=True)])
        for value in [float('nan'), float('inf'), -float('inf')]:
            table = pa.Table.from_arrays([pa.chunked_array([[1.0, None], [value]])], schema=schema)
            with self.subTest(value=value), self.assertRaisesRegex(ValueError, 'finite'):
                validate_results({'primary': schema}, {'primary': table})


if __name__ == '__main__':
    unittest.main()
