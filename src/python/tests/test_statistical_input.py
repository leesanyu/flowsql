# Copyright (C) 2026 LIHUO. All rights reserved.
# Licensed under the MIT License.
from decimal import Decimal
import unittest
from unittest.mock import patch

import numpy as np
import pyarrow as pa

from flowsql.statistical_contract import resolve_parameters
from flowsql.statistical_input import prepare_input, fit_transform, split_partitions


class StatisticalInputTest(unittest.TestCase):
    def prepare(self, table, operator='statistic.correlation', **config):
        parameters = resolve_parameters(operator, config or {'features': '["a","b"]'})
        return prepare_input(operator, parameters, table)

    def test_complete_cases_and_original_row_identity(self):
        table = pa.table({'a': [1, None, 3, 4], 'b': [2, 4, None, 8], 'key': [None, 'x', 'x', 'x']})
        data = self.prepare(table, features='["a","b"]', id_columns='["key"]', null_policy='drop')
        self.assertEqual(data.indices.tolist(), [0, 3])
        self.assertEqual(data.sample_rows(), [dict(row_id=0, feature_0=1., feature_1=2., id_0=None),
                                              dict(row_id=3, feature_0=4., feature_1=8., id_0='x')])
        self.assertEqual(data.excluded_rows(), [dict(row_id=1, field='a', reason='NULL', id_0='x'),
                                                dict(row_id=2, field='b', reason='NULL', id_0='x')])
        with self.assertRaisesRegex(ValueError, 'NULL'):
            self.prepare(table)

    def test_description_retains_per_field_nulls(self):
        table = pa.table({'a': [1, None], 'b': [None, 2]})
        data = self.prepare(table, 'statistic.basic', features='["a","b"]')
        self.assertEqual(data.indices.tolist(), [0, 1])
        self.assertEqual(data.sample_rows()[1]['feature_0'], None)
        self.assertEqual(len(data.excluded_rows()), 2)

    def test_precision_and_finite_boundary(self):
        for value in [2**53 + 1, 2**64 - 1, float('nan'), float('inf'), -float('inf')]:
            with self.subTest(value=value), self.assertRaisesRegex(ValueError, 'precision|finite'):
                column = pa.array([value], type=pa.uint64() if value == 2**64 - 1 else None)
                self.prepare(pa.table({'a': column}), 'statistic.basic', features='["a"]')
        exact = self.prepare(pa.table({'a': pa.array([2**63], type=pa.uint64())}),
                             'statistic.basic', features='["a"]')
        self.assertEqual(exact.numeric['a'][0], float(2**63))
        for value, accepted in [(Decimal('1.25'), True), (Decimal('1.234567890123456789'), False)]:
            table = pa.table({'a': pa.array([value], type=pa.decimal128(30, 18))})
            if accepted:
                self.assertEqual(self.prepare(table, 'statistic.basic', features='["a"]').numeric['a'][0], 1.25)
            else:
                with self.assertRaisesRegex(ValueError, 'precision'):
                    self.prepare(table, 'statistic.basic', features='["a"]')

    def test_bad_values_rejected_even_in_otherwise_dropped_rows(self):
        with self.assertRaisesRegex(ValueError, 'finite'):
            self.prepare(pa.table({'a': [float('inf')], 'b': [None]}).cast(
                pa.schema([('a', pa.float64()), ('b', pa.float64())])),
                features='["a","b"]', null_policy='drop')

    def test_target_group_missing_and_category_limit(self):
        table = pa.table({'x': [1, 2, 3], 'g': ['one', None, 'two'], 'id': [None, None, None]})
        data = self.prepare(table, 'explore.anova', value_column='x', group='g', null_policy='drop')
        self.assertEqual(data.indices.tolist(), [0, 2])
        self.assertEqual(data.categories['g'].tolist(), ['one', 'two'])
        with self.assertRaisesRegex(ValueError, '64'):
            self.prepare(pa.table({'x': list(range(65)), 'g': list(range(65))}),
                         'explore.anova', value_column='x', group='g')

    def test_input_budget_before_copying(self):
        with self.assertRaisesRegex(ValueError, '100000'):
            self.prepare(pa.table({'a': np.zeros(100001)}), 'statistic.basic', features='["a"]')
        with patch('flowsql.statistical_input.MAX_WORKING_BYTES', 16):
            with self.assertRaisesRegex(ValueError, 'budget'):
                self.prepare(pa.table({'a': [1, 2]}), 'statistic.basic', features='["a"]')

    def test_empty_description_has_typed_empty_matrix(self):
        data = self.prepare(pa.table({'a': pa.array([], type=pa.float64())}),
                            'statistic.basic', features='["a"]')
        self.assertEqual(data.matrix.shape, (0, 1))
        self.assertEqual(data.sample_rows(), [])

    def test_training_only_scaler(self):
        matrix = np.array([[0., 4.], [2., 8.], [100., 400.]])
        transformed, centers, scales = fit_transform(matrix, np.array([0, 1]), 'zscore')
        np.testing.assert_allclose(centers, [1., 6.])
        np.testing.assert_allclose(scales, [1., 2.])
        np.testing.assert_allclose(transformed, [[-1., -1.], [1., 1.], [99., 197.]])
        with self.assertRaisesRegex(ValueError, 'constant'):
            fit_transform(np.ones((3, 1)), np.array([0, 1]), 'none', reject_constant=True)
        with self.assertRaisesRegex(ValueError, 'finite'):
            fit_transform(np.array([[-1e308], [1e308]]), np.array([0, 1]), 'zscore')

    def test_partition_order_reproducible_and_stratified(self):
        params = dict(evaluation='holdout', validation_fraction=.2, seed=42)
        labels = np.array([0] * 10 + [1] * 10)
        train, validation, partitions = split_partitions(20, params, labels)
        self.assertEqual(validation.tolist(), [3, 6, 12, 16])
        self.assertEqual(len(train), 16)
        self.assertEqual(np.flatnonzero(partitions == 'validation').tolist(), validation.tolist())
        self.assertEqual(set(labels[validation]), {0, 1})
        fit = split_partitions(20, dict(evaluation='fit'), labels)
        self.assertEqual(fit[0].tolist(), list(range(20)))
        self.assertEqual(fit[1].tolist(), [])
        self.assertTrue(np.all(fit[2] == 'fit'))

    def test_insufficient_split_never_falls_back_to_fit(self):
        with self.assertRaises(ValueError):
            split_partitions(3, dict(evaluation='holdout', validation_fraction=.2, seed=42), np.array([0, 0, 1]))
        with self.assertRaises(ValueError):
            split_partitions(1, dict(evaluation='holdout', validation_fraction=.2, seed=42))


if __name__ == '__main__':
    unittest.main()
