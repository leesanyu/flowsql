# Copyright (C) 2026 LIHUO. All rights reserved.
# Licensed under the MIT License.
"""Single input boundary and train-only transformations for statistical operators."""
from dataclasses import dataclass
from decimal import Decimal

import numpy as np
import pyarrow as pa
from sklearn.model_selection import train_test_split

from .statistical_contract import result_schemas


MAX_WORKING_BYTES = 256 * 1024 * 1024


@dataclass
class PreparedInput:
    table: pa.Table
    parameters: dict
    indices: np.ndarray
    numeric: dict
    categories: dict
    missing: dict
    matrix: np.ndarray

    def sample_rows(self):
        """Keep identity/time in their source scalar types, including NULL."""
        params = self.parameters
        rows = []
        identities = {f'id_{i}': self.table[name].to_pylist() for i, name in enumerate(params['id_columns'])}
        if 'time_column' in params:
            identities['time_value'] = self.table[params['time_column']].to_pylist()
        for row_id in self.indices:
            row = dict(row_id=int(row_id))
            for i, name in enumerate(params.get('features', [])):
                row[f'feature_{i}'] = None if self.missing[name][row_id] else float(self.numeric[name][row_id])
            row.update({name: values[row_id] for name, values in identities.items()})
            if 'value_column' in params:
                name = params['value_column']
                row['value'] = None if self.missing[name][row_id] else float(self.numeric[name][row_id])
            if 'group' in params:
                row['group_value'] = self.table[params['group']][int(row_id)].as_py()
            for name in ['col1', 'col2']:
                if name in params:
                    row[name + '_value'] = self.table[params[name]][int(row_id)].as_py()
            rows.append(row)
        return rows

    def excluded_rows(self):
        identities = {f'id_{i}': self.table[name].to_pylist()
                      for i, name in enumerate(self.parameters['id_columns'])}
        return [dict(row_id=i, field=name, reason='NULL',
                     **{key: values[i] for key, values in identities.items()})
                for i in range(self.table.num_rows) for name, mask in self.missing.items() if mask[i]]


def _numeric_values(column, name):
    # Cast checks alone do not detect all integer/Decimal float64 rounding.
    values = column.to_pylist()
    result = np.empty(len(values), dtype=np.float64)
    for i, value in enumerate(values):
        if value is None:
            result[i] = np.nan
            continue
        converted = float(value)
        if not np.isfinite(converted):
            raise ValueError(f'{name}: non-finite numeric input at row {i}')
        if isinstance(value, int) and int(converted) != value:
            raise ValueError(f'{name}: float64 precision loss at row {i}')
        if isinstance(value, Decimal) and Decimal.from_float(converted) != value:
            raise ValueError(f'{name}: float64 precision loss at row {i}')
        result[i] = converted
    return result


def prepare_input(operator: str, parameters: dict, table: pa.Table) -> PreparedInput:
    """Validate values before complete-case deletion; never sample training input."""
    if not isinstance(table, pa.Table):
        raise TypeError('statistical input must be an Arrow table')
    result_schemas(operator, parameters, table.schema)
    n = table.num_rows
    if n > 100000:
        raise ValueError('statistical input exceeds 100000 rows')
    numeric_names = list(parameters.get('features', []))
    numeric_names += [parameters[key] for key in ['value_column'] if key in parameters]
    classification = operator == 'explore.logit' or (operator == 'explore.decisiontree'
                                                     and parameters['task'] == 'classification')
    category_names = [parameters[key] for key in ['group', 'col1', 'col2'] if key in parameters]
    if 'target' in parameters:
        (category_names if classification else numeric_names).append(parameters['target'])
    estimated = table.nbytes + n * max(1, len(numeric_names)) * 8 * 3
    if estimated > MAX_WORKING_BYTES:
        raise ValueError('statistical input and working matrix exceed 256 MiB budget')
    numeric = {name: _numeric_values(table[name], name) for name in numeric_names}
    missing = {name: np.array(table[name].is_null().to_pylist(), dtype=bool)
               for name in dict.fromkeys(numeric_names + category_names)}
    any_missing = np.zeros(n, dtype=bool)
    for mask in missing.values():
        any_missing |= mask
    description = operator in {'statistic.basic', 'statistic.hist'}
    if not description and np.any(any_missing) and parameters['null_policy'] == 'error':
        raise ValueError('NULL in selected analysis roles; use null_policy=drop explicitly')
    indices = np.arange(n) if description else np.flatnonzero(~any_missing)
    categories = {}
    for name in category_names:
        values = table[name].to_pylist()
        selected = [values[i] for i in indices]
        if len(set(selected)) > 64:
            raise ValueError(f'{name}: categorical input exceeds 64 categories')
        # Object dtype preserves uint64 and bool identities without lossy float/string coercion.
        categories[name] = np.array(selected, dtype=object)
    features = parameters.get('features', [])
    matrix = (np.column_stack([numeric[name][indices] for name in features]) if features
              else np.empty((len(indices), 0), dtype=np.float64))
    return PreparedInput(table, parameters, indices, numeric, categories, missing, matrix)


def fit_transform(matrix, train_indices, standardize, *, reject_constant=False):
    """Fit population z-scores on the specified training rows only."""
    training = matrix[train_indices]
    if not len(training):
        raise ValueError('no training samples')
    with np.errstate(over='ignore', invalid='ignore', divide='ignore'):
        variation = np.std(training, axis=0, ddof=0)
        if reject_constant and np.any(variation == 0):
            raise ValueError('constant feature in training input')
        centers = np.mean(training, axis=0) if standardize == 'zscore' else np.zeros(matrix.shape[1])
        scales = variation if standardize == 'zscore' else np.ones(matrix.shape[1])
        transformed = (matrix - centers) / scales
    if not all(np.all(np.isfinite(value)) for value in [variation, centers, scales, transformed]):
        raise ValueError('non-finite numeric transformation')
    return transformed, centers, scales


def split_partitions(n, parameters, labels=None):
    """Return sorted row offsets, retaining original output order and split labels."""
    indices = np.arange(n)
    if not n:
        raise ValueError('no valid samples')
    if parameters['evaluation'] == 'fit':
        return indices, np.array([], dtype=int), np.full(n, 'fit', dtype=object)
    train, validation = train_test_split(indices, test_size=parameters['validation_fraction'],
                                         random_state=parameters['seed'], stratify=labels)
    partitions = np.full(n, 'train', dtype=object)
    partitions[validation] = 'validation'
    return np.sort(train), np.sort(validation), partitions
