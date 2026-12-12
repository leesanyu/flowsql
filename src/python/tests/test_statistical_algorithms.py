# Copyright (C) 2026 LIHUO. All rights reserved.
# Licensed under the MIT License.
import unittest

import numpy as np
import pyarrow as pa

from flowsql.statistical_contract import resolve_parameters, result_schemas, validate_results
from flowsql.statistical_input import prepare_input
from flowsql.statistical_descriptive import calculate_descriptive


class DescriptiveAlgorithmsTest(unittest.TestCase):
    def analyze(self, operator, values, **config):
        table = values if isinstance(values, pa.Table) else pa.table(values)
        params = resolve_parameters(operator, config)
        result = calculate_descriptive(operator, prepare_input(operator, params, table))
        validate_results(result_schemas(operator, params, table.schema), result)
        return result

    def test_basic_independent_summary_and_outlier_identity(self):
        result = self.analyze('statistic.basic', {'x': [1, 2, 3, 4, 100, None]}, features='["x"]')
        summary = result['primary'].to_pylist()[0]
        self.assertEqual((summary['n_valid'], summary['n_null'], summary['mean']), (5, 1, 22))
        self.assertAlmostEqual(summary['std']**2, 1902.5)
        self.assertEqual([summary[k] for k in ['q25', 'median', 'q75']], [2., 3., 4.])
        self.assertEqual(result['boxes']['whisker_low'].to_pylist(), [1.])
        self.assertEqual(result['boxes']['whisker_high'].to_pylist(), [4.])
        self.assertEqual(result['outliers'].to_pylist(), [dict(feature='x', row_id=4, value=100.)])
        self.assertEqual(result['box_plot']['record_kind'].to_pylist(), ['summary', 'outlier'])
        self.assertEqual(result['box_plot']['row_id'].to_pylist(), [None, 4])
        self.assertEqual(result['samples'].num_rows, 6)
        self.assertEqual(sum(result['histograms']['count'].to_pylist()), 5)

    def test_basic_empty_single_and_null_columns(self):
        for values in [[], [None], [5.]]:
            result = self.analyze('statistic.basic', pa.table({'x': pa.array(values, type=pa.float64())}),
                                  features='["x"]')
            row = result['primary'].to_pylist()[0]
            self.assertEqual(row['n_valid'], int(values == [5.]))
            self.assertIsNone(row['std'])
            if values != [5.]:
                self.assertIsNone(row['mean'])
                self.assertEqual(result['histograms'].num_rows, 0)
        multiple = self.analyze('statistic.basic', {'a': [1, None], 'b': [None, 4]}, features='["a","b"]')
        self.assertEqual(multiple['primary']['n_valid'].to_pylist(), [1, 1])
        self.assertEqual(multiple['samples'].num_rows, 2)

    def test_multiple_outliers_keep_distinct_original_rows(self):
        result = self.analyze('statistic.basic', {'x': list(range(9)) + [100, 200]}, features='["x"]')
        self.assertEqual(result['outliers']['row_id'].to_pylist(), [9, 10])
        self.assertEqual(result['box_plot']['row_id'].to_pylist(), [None, 9, 10])
        self.assertEqual(result['box_plot']['outlier'].to_pylist(), [None, 100., 200.])

    def test_histogram_boundaries_and_excluded_counts(self):
        result = self.analyze('statistic.hist', {'x': [0, 1, 2, 3, 4, None]},
                              value_column='x', edges='[0,2,4]')
        self.assertEqual(result['primary']['count'].to_pylist(), [2, 3])
        self.assertEqual(result['primary']['right_closed'].to_pylist(), [False, True])
        self.assertEqual(result['samples']['bin_index'].to_pylist(), [0, 0, 1, 1, 1, None])
        self.assertEqual(result['counts'].to_pylist(), [dict(n_input=6, n_valid=5, n_null=1,
                                                           n_underflow=0, n_overflow=0)])

    def test_unequal_density_and_overflow_denominator(self):
        result = self.analyze('statistic.hist', {'x': [0, .5, 1, 2, 3]}, value_column='x', edges='[0,1,3]')
        np.testing.assert_allclose(result['primary']['density'].to_pylist(), [.4, .3])
        result = self.analyze('statistic.hist', {'x': [-1., 0., .5, 1., 2., 3., 4.]},
                              value_column='x', edges='[0,1,3]')
        self.assertEqual(result['primary']['count'].to_pylist(), [2, 3])
        np.testing.assert_allclose(result['primary']['proportion'].to_pylist(), [2 / 7, 3 / 7])
        self.assertEqual(result['counts']['n_underflow'].to_pylist(), [1])
        self.assertEqual(result['counts']['n_overflow'].to_pylist(), [1])
        self.assertEqual(result['samples']['bin_index'].to_pylist(), [None, 0, 0, 1, 1, 1, None])

    def test_constant_and_empty_histograms(self):
        result = self.analyze('statistic.hist', {'x': [5, 5]}, value_column='x')
        self.assertEqual(result['primary'].to_pylist(), [dict(feature='x', bin_index=0, lower=5., upper=5.,
            right_closed=True, count=2, proportion=1., density=None, n_valid=2)])
        empty = self.analyze('statistic.hist', pa.table({'x': pa.array([], type=pa.float64())}), value_column='x')
        self.assertEqual(empty['primary'].num_rows, 0)
        self.assertEqual(empty['counts']['n_valid'].to_pylist(), [0])

    def test_complete_case_correlation_and_undefined_diagonal(self):
        result = self.analyze('statistic.correlation', {'a': [1, None, 3], 'b': [-1, -2, -3], 'c': [4, 4, 4]},
                              features='["a","b","c"]', null_policy='drop')
        rows = result['primary'].to_pylist()
        self.assertEqual(len(rows), 9)
        self.assertAlmostEqual(rows[1]['coefficient'], -1.)
        self.assertEqual(rows[1]['n'], 2)
        self.assertEqual((rows[1]['x_field_id'], rows[1]['y_field_id']), ('f1', 'f2'))
        self.assertIsNone(rows[-1]['coefficient'])
        self.assertEqual(rows[-1]['undefined_reason'], 'constant_feature')
        self.assertEqual(result['samples']['row_id'].to_pylist(), [0, 2])
        short = self.analyze('statistic.correlation', {'a': [1], 'b': [2]}, features='["a","b"]')
        self.assertTrue(all(v is None for v in short['primary']['coefficient'].to_pylist()))
        self.assertEqual(set(short['primary']['undefined_reason'].to_pylist()), {'insufficient_samples'})

    def test_spearman_average_ties(self):
        result = self.analyze('statistic.correlation', {'a': [1, 1, 2, 3], 'b': [1, 2, 2, 3]},
                              features='["a","b"]', method='spearman')
        self.assertAlmostEqual(result['primary']['coefficient'][1].as_py(), 5 / 6)

    def test_anova_effect_and_typed_groups(self):
        result = self.analyze('explore.anova', {'x': [1, 2, 3, 4, 5, 6], 'g': [10, 10, 10, 20, 20, 20]},
                              value_column='x', group='g')
        row = result['primary'].to_pylist()[0]
        self.assertAlmostEqual(row['f_statistic'], 13.5)
        self.assertAlmostEqual(row['eta_squared'], 27 / 35)
        self.assertEqual((row['df_between'], row['df_within'], row['n']), (1, 4, 6))
        self.assertTrue(row['reject_null'])
        self.assertEqual(result['groups']['group_value'].to_pylist(), [10, 20])
        self.assertEqual(result['boxes'].schema.field('group_key').type, pa.int64())

    def test_anova_degeneracies_fail(self):
        for values in [dict(x=[1, 2], g=['a', 'b']), dict(x=[1, 1, 2, 2], g=['a', 'a', 'b', 'b']),
                       dict(x=[1, 2, 3], g=['a', 'a', 'a'])]:
            with self.subTest(values=values), self.assertRaises(ValueError):
                self.analyze('explore.anova', values, value_column='x', group='g')

    def test_chisquare_full_grid_and_signed_residual(self):
        pairs = [(False, 'a')] * 10 + [(False, 'b')] * 20 + [(True, 'a')] * 20 + [(True, 'b')] * 10
        result = self.analyze('explore.chisquare', {'a': [a for a, _ in pairs], 'b': [b for _, b in pairs]},
                              col1='a', col2='b')
        row = result['primary'].to_pylist()[0]
        self.assertAlmostEqual(row['chi2'], 20 / 3)
        self.assertAlmostEqual(row['cramers_v'], 1 / 3)
        self.assertEqual(result['contingency']['observed'].to_pylist(), [10, 20, 20, 10])
        self.assertLess(result['contingency']['pearson_residual'][0].as_py(), 0)
        self.assertAlmostEqual(sum(result['contingency']['contribution'].to_pylist()), row['chi2'])
        zeros = self.analyze('explore.chisquare', {'a': ['a', 'a', 'b'], 'b': [1, 2, 2]}, col1='a', col2='b')
        self.assertEqual(zeros['contingency']['observed'].to_pylist(), [1, 1, 0, 1])
        self.assertEqual(zeros['primary']['low_expected_ratio'].to_pylist(), [1.])

    def test_chisquare_missing_and_degenerate(self):
        result = self.analyze('explore.chisquare', {'a': ['a', None, 'b'], 'b': [1, 2, 2]},
                              col1='a', col2='b', null_policy='drop')
        self.assertEqual(result['samples']['row_id'].to_pylist(), [0, 2])
        with self.assertRaises(ValueError):
            self.analyze('explore.chisquare', {'a': ['a', 'a'], 'b': [1, 2]}, col1='a', col2='b')


if __name__ == '__main__':
    unittest.main()
