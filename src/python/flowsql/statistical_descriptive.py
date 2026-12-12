# Copyright (C) 2026 LIHUO. All rights reserved.
# Licensed under the MIT License.
"""Complete-data descriptive statistics and classical one-way tests."""
import numpy as np
import pyarrow as pa
from scipy import stats

from .statistical_contract import result_schemas, validate_results
from .statistical_input import PreparedInput


def histogram_rows(feature, values, *, bins=10, edges=None):
    """Return saved bins and one bin identity per valid value; outside is None."""
    if not len(values):
        return [], []
    if edges is None and np.min(values) == np.max(values):
        value = float(values[0])
        return [dict(feature=feature, bin_index=0, lower=value, upper=value, right_closed=True,
                     count=len(values), proportion=1., density=None, n_valid=len(values))], [0] * len(values)
    counts, boundaries = np.histogram(values, bins=np.asarray(edges) if edges is not None else bins)
    widths = np.diff(boundaries)
    if not np.all(np.isfinite(boundaries)) or np.any(widths <= 0) or not np.all(np.isfinite(widths)):
        raise ValueError('histogram bin range cannot be represented by finite float64 values')
    rows = [dict(feature=feature, bin_index=i, lower=float(boundaries[i]), upper=float(boundaries[i + 1]),
                 right_closed=i == len(counts) - 1, count=int(count), proportion=float(count / len(values)),
                 density=float(count / (len(values) * widths[i])), n_valid=len(values))
            for i, count in enumerate(counts)]
    indices = np.searchsorted(boundaries, values, side='right') - 1
    indices[values == boundaries[-1]] = len(counts) - 1
    return rows, [int(i) if 0 <= i < len(counts) else None for i in indices]


def box_rows(key, values, row_ids):
    """Keep summary statistics separate from full outliers and plotting records."""
    if len(values):
        q1, median, q3 = np.quantile(values, [.25, .5, .75], method='linear')
        iqr = q3 - q1
        outside = (values < q1 - 1.5 * iqr) | (values > q3 + 1.5 * iqr)
        inside = values[~outside]
        low, high = float(np.min(inside)), float(np.max(inside))
        minimum, maximum = float(np.min(values)), float(np.max(values))
        q1, median, q3 = float(q1), float(median), float(q3)
    else:
        minimum = maximum = q1 = median = q3 = low = high = None
        outside = np.zeros(0, dtype=bool)
    summary = dict(group_key=key, n=len(values), minimum=minimum, q1=q1, median=median, q3=q3,
                   maximum=maximum, whisker_low=low, whisker_high=high)
    plot = [dict(group_key=key, whisker_low=low, q1=q1, median=median, q3=q3, whisker_high=high,
                 outlier=None, row_id=None, record_kind='summary')]
    outliers = []
    for value, row_id in zip(values[outside], row_ids[outside]):
        outliers.append(dict(row_id=int(row_id), value=float(value)))
        plot.append(dict(group_key=key, whisker_low=None, q1=None, median=None, q3=None, whisker_high=None,
                         outlier=float(value), row_id=int(row_id), record_kind='outlier'))
    return summary, plot, outliers


def _basic(data, rows):
    for feature in data.parameters['features']:
        mask = ~data.missing[feature]
        values, ids = data.numeric[feature][mask], np.flatnonzero(mask)
        summary = dict(feature=feature, n_valid=len(values), n_null=int(np.sum(~mask)))
        for key in ['min', 'max', 'mean', 'std', 'q25', 'median', 'q75', 'p95', 'p99']:
            summary[key] = None
        if len(values):
            summary.update(min=float(np.min(values)), max=float(np.max(values)), mean=float(np.mean(values)),
                           std=float(np.std(values, ddof=1)) if len(values) > 1 else None)
            summary.update(zip(['q25', 'median', 'q75', 'p95', 'p99'],
                               map(float, np.quantile(values, [.25, .5, .75, .95, .99], method='linear'))))
        rows['primary'].append(summary)
        rows['histograms'].extend(histogram_rows(feature, values)[0])
        box, plot, outliers = box_rows(feature, values, ids)
        rows['boxes'].append(box)
        rows['box_plot'].extend(plot)
        rows['outliers'].extend(dict(feature=feature, **row) for row in outliers)


def _hist(data, rows):
    params = data.parameters
    name = params['value_column']
    mask = ~data.missing[name]
    values = data.numeric[name][mask]
    histogram, indices = histogram_rows(name, values, bins=params.get('bins', 10), edges=params.get('edges'))
    rows['primary'] = histogram
    assigned = dict(zip(np.flatnonzero(mask), indices))
    for row in rows['samples']:
        row['bin_index'] = assigned.get(row['row_id'])
    underflow = int(np.sum(values < params['edges'][0])) if 'edges' in params else 0
    overflow = int(np.sum(values > params['edges'][-1])) if 'edges' in params else 0
    rows['counts'] = [dict(n_input=data.table.num_rows, n_valid=len(values), n_null=int(np.sum(~mask)),
                          n_underflow=underflow, n_overflow=overflow)]


def _correlation(data, rows):
    features = data.parameters['features']
    matrix = data.matrix
    if data.parameters['method'] == 'spearman' and len(matrix):
        matrix = stats.rankdata(matrix, axis=0, method='average')
    n = len(matrix)
    constant = np.ptp(matrix, axis=0) == 0 if n else np.ones(len(features), dtype=bool)
    coefficients = np.zeros((len(features), len(features)))
    varying = np.flatnonzero(~constant)
    if n >= 2 and len(varying):
        coefficients[np.ix_(varying, varying)] = np.atleast_2d(np.corrcoef(matrix[:, varying], rowvar=False))
    for x, feature_x in enumerate(features):
        for y, feature_y in enumerate(features):
            reason, coefficient = None, None
            if n < 2:
                reason = 'insufficient_samples'
            elif constant[x] or constant[y]:
                reason = 'constant_feature'
            else:
                coefficient = float(coefficients[x, y])
            rows['primary'].append(dict(feature_x=feature_x, feature_y=feature_y, coefficient=coefficient,
                                         n=n, undefined_reason=reason,
                                         x_field_id=f'f{x + 1}', y_field_id=f'f{y + 1}'))


def _anova(data, rows):
    params = data.parameters
    values = data.numeric[params['value_column']][data.indices]
    labels = data.categories[params['group']]
    groups = sorted(set(labels))
    if len(groups) < 2:
        raise ValueError('ANOVA requires at least two groups')
    samples = [values[labels == label] for label in groups]
    if any(len(sample) < 2 for sample in samples):
        raise ValueError('ANOVA requires at least two valid samples in each group')
    within = sum(float(np.sum((sample - np.mean(sample))**2)) for sample in samples)
    if not np.isfinite(within) or within <= 0:
        raise ValueError('ANOVA within-group sum of squares must be finite and positive')
    between = sum(len(sample) * float((np.mean(sample) - np.mean(values))**2) for sample in samples)
    f_statistic, p_value = stats.f_oneway(*samples)
    rows['primary'] = [dict(f_statistic=float(f_statistic), p_value=float(p_value), df_between=len(groups) - 1,
                            df_within=len(values) - len(groups), eta_squared=between / (between + within),
                            alpha=params['alpha'], reject_null=bool(p_value < params['alpha']),
                            n=len(values), group_count=len(groups))]
    for label, sample in zip(groups, samples):
        rows['groups'].append(dict(group_value=label, n=len(sample), mean=float(np.mean(sample)),
                                    std=float(np.std(sample, ddof=1))))
        box, plot, outliers = box_rows(label, sample, data.indices[labels == label])
        rows['boxes'].append(box)
        rows['box_plot'].extend(plot)
        rows['outliers'].extend(dict(group_value=label, **row) for row in outliers)


def _chisquare(data, rows):
    params = data.parameters
    left, right = [data.categories[params[key]] for key in ['col1', 'col2']]
    categories = [sorted(set(values)) for values in [left, right]]
    if any(len(values) < 2 for values in categories):
        raise ValueError('chi-square requires at least two categories on each axis')
    offsets = [{label: i for i, label in enumerate(values)} for values in categories]
    observed = np.zeros((len(categories[0]), len(categories[1])), dtype=np.int64)
    for a, b in zip(left, right):
        observed[offsets[0][a], offsets[1][b]] += 1
    chi2, p_value, dof, expected = stats.chi2_contingency(observed, correction=False)
    contributions = (observed - expected)**2 / expected
    residuals = (observed - expected) / np.sqrt(expected)
    low = int(np.sum(expected < 5))
    rows['primary'] = [dict(chi2=float(chi2), p_value=float(p_value), dof=int(dof),
                            cramers_v=float(np.sqrt(chi2 / (len(left) * min(observed.shape[0] - 1,
                                                                           observed.shape[1] - 1)))),
                            alpha=params['alpha'], reject_null=bool(p_value < params['alpha']), n=len(left),
                            low_expected_count=low, low_expected_ratio=low / expected.size)]
    for i, a in enumerate(categories[0]):
        for j, b in enumerate(categories[1]):
            rows['contingency'].append(dict(col1_value=a, col2_value=b, observed=int(observed[i, j]),
                                            expected=float(expected[i, j]), contribution=float(contributions[i, j]),
                                            pearson_residual=float(residuals[i, j])))


_CALCULATORS = {'statistic.basic': _basic, 'statistic.hist': _hist, 'statistic.correlation': _correlation,
                'explore.anova': _anova, 'explore.chisquare': _chisquare}


def calculate_descriptive(operator: str, data: PreparedInput) -> dict[str, pa.Table]:
    schemas = result_schemas(operator, data.parameters, data.table.schema)
    rows = {name: [] for name in schemas}
    rows['samples'] = data.sample_rows()
    rows['excluded'] = data.excluded_rows()
    with np.errstate(over='raise', divide='raise', invalid='raise'):
        _CALCULATORS[operator](data, rows)
    tables = {name: pa.Table.from_pylist(rows[name], schema=schema) for name, schema in schemas.items()}
    validate_results(schemas, tables)
    return tables
