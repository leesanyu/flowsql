# Copyright (C) 2026 LIHUO. All rights reserved.
# Licensed under the MIT License.
"""Parameter and Arrow output contracts for the standard statistical operators.

This module declares contracts; it does not register or execute any algorithm.
The same parameter definitions generate metadata and parse the SQL string channel.
"""
import copy
from dataclasses import dataclass
import json
import math

import pyarrow as pa
import pyarrow.compute as pc


_UNSET = object()


def _finite_number(value):
    if type(value) is float:
        return math.isfinite(value)
    if type(value) is int:
        # Integers in numeric JSON parameters must enter the float64 solver exactly.
        return abs(value) <= float.fromhex('0x1.fffffffffffffp+1023') and int(float(value)) == value
    return False


@dataclass(frozen=True)
class _Parameter:
    kind: str
    default: object = _UNSET
    required: bool = False
    choices: tuple = ()
    minimum: float | None = None
    maximum: float | None = None
    exclusive: bool = False
    min_items: int = 1

    def schema(self):
        if self.kind == 'columns':
            schema = dict(type='array', items=dict(type='string', minLength=1),
                          minItems=self.min_items, maxItems=64, uniqueItems=True)
        elif self.kind == 'edges':
            schema = dict(type='array', items=dict(type='number'), minItems=2, maxItems=101,
                          description='Strictly increasing finite bin edges.')
        elif self.kind == 'class':
            schema = dict(type=['boolean', 'integer', 'string'])
        elif self.kind == 'contamination':
            schema = dict(anyOf=[dict(const='auto'), dict(type='number', exclusiveMinimum=0, maximum=0.5)])
        else:
            schema = dict(type=self.kind)
            if self.kind == 'string':
                schema['minLength'] = 1
        if self.choices:
            schema['enum'] = list(self.choices)
        if self.minimum is not None:
            schema['exclusiveMinimum' if self.exclusive else 'minimum'] = self.minimum
        if self.maximum is not None:
            schema['exclusiveMaximum' if self.exclusive else 'maximum'] = self.maximum
        if self.default is not _UNSET:
            schema['default'] = copy.deepcopy(self.default)
        return schema

    def decode(self, text, key):
        if not isinstance(text, str):
            raise ValueError(f'{key}: SQL configuration values must be strings')
        if self.kind == 'string' or self.kind == 'contamination' and text == 'auto':
            value = text
        else:
            try:
                value = json.loads(text)
            except json.JSONDecodeError as error:
                raise ValueError(f'{key}: invalid JSON parameter') from error
        valid = True
        if self.kind == 'string':
            valid = bool(value)
        elif self.kind == 'integer':
            valid = type(value) is int
        elif self.kind == 'number':
            valid = _finite_number(value)
        elif self.kind == 'boolean':
            valid = type(value) is bool
        elif self.kind == 'class':
            valid = type(value) in (str, int, bool)
        elif self.kind == 'columns':
            valid = (isinstance(value, list) and self.min_items <= len(value) <= 64
                     and all(isinstance(v, str) and v for v in value))
            if valid:
                valid = len(set(value)) == len(value)
        elif self.kind == 'edges':
            valid = (isinstance(value, list) and 2 <= len(value) <= 101
                     and all(_finite_number(v) for v in value))
            if valid:
                valid = all(a < b for a, b in zip(value, value[1:]))
        elif self.kind == 'contamination':
            valid = (text == 'auto' if isinstance(value, str)
                     else _finite_number(value) and 0 < value <= 0.5)
        if not valid:
            raise ValueError(f'{key}: invalid {self.kind} value')
        if self.choices and value not in self.choices:
            raise ValueError(f'{key}: expected one of {self.choices}')
        if self.minimum is not None and (value <= self.minimum if self.exclusive else value < self.minimum):
            raise ValueError(f'{key}: below allowed range')
        if self.maximum is not None and (value >= self.maximum if self.exclusive else value > self.maximum):
            raise ValueError(f'{key}: above allowed range')
        return value


_TITLES = {
    'statistic.basic': '基本描述统计', 'statistic.hist': '直方图分布',
    'statistic.correlation': '变量相关分析', 'explore.pca': '主成分分析',
    'explore.kmeans': 'K-Means 聚类', 'explore.isolation_forest': '孤立森林探索',
    'explore.regression': '普通最小二乘回归', 'explore.logit': '二分类逻辑回归',
    'explore.decisiontree': '决策树探索', 'explore.anova': '单因素方差分析',
    'explore.chisquare': '卡方独立性检验',
}
_SUPERVISED = {'explore.regression', 'explore.logit', 'explore.decisiontree'}


def _parameters(operator):
    if operator not in _TITLES:
        raise ValueError(f'unknown statistical operator: {operator}')
    definitions = {
        'id_columns': _Parameter('columns', default=[], min_items=0),
        'time_column': _Parameter('string'),
    }
    if operator not in {'statistic.hist', 'explore.anova', 'explore.chisquare'}:
        definitions['features'] = _Parameter('columns', required=True,
                                            min_items=2 if operator == 'statistic.correlation' else 1)
    if operator in {'statistic.hist', 'explore.anova'}:
        definitions['value_column'] = _Parameter('string', required=True)
    if operator == 'explore.anova':
        definitions['group'] = _Parameter('string', required=True)
    if operator == 'explore.chisquare':
        definitions.update(col1=_Parameter('string', required=True), col2=_Parameter('string', required=True))
    if operator not in {'statistic.basic', 'statistic.hist'}:
        definitions['null_policy'] = _Parameter('string', default='error', choices=('error', 'drop'))
    if operator == 'statistic.hist':
        definitions.update(bins=_Parameter('integer', default=10, minimum=1, maximum=100),
                           edges=_Parameter('edges'))
    if operator == 'statistic.correlation':
        definitions['method'] = _Parameter('string', default='pearson', choices=('pearson', 'spearman'))
    if operator in {'explore.pca', 'explore.kmeans', 'explore.logit'}:
        definitions['standardize'] = _Parameter('string', default='none' if operator == 'explore.logit' else 'zscore',
                                               choices=('none', 'zscore'))
    if operator == 'explore.pca':
        definitions.update(n_components=_Parameter('integer', required=True, minimum=1, maximum=64),
                           svd_solver=_Parameter('string', default='full', choices=('full',)),
                           whiten=_Parameter('boolean', default=False, choices=(False,)))
    if operator in _SUPERVISED or operator in {'explore.kmeans', 'explore.isolation_forest'}:
        definitions['seed'] = _Parameter('integer', default=42, minimum=0, maximum=2**32 - 1)
    if operator == 'explore.kmeans':
        definitions.update(k=_Parameter('integer', required=True, minimum=1, maximum=64),
                           init=_Parameter('string', default='k-means++', choices=('k-means++',)),
                           n_init=_Parameter('integer', default=10, choices=(10,)),
                           max_iter=_Parameter('integer', default=300, minimum=1),
                           algorithm=_Parameter('string', default='lloyd', choices=('lloyd',)))
    if operator == 'explore.isolation_forest':
        definitions.update(n_estimators=_Parameter('integer', default=100, choices=(100,)),
                           contamination=_Parameter('contamination', default='auto'))
    if operator in _SUPERVISED:
        definitions.update(target=_Parameter('string', required=True),
                           evaluation=_Parameter('string', default='holdout', choices=('holdout', 'fit')),
                           validation_fraction=_Parameter('number', default=0.2, minimum=0, maximum=1,
                                                          exclusive=True))
    if operator == 'explore.logit':
        definitions.update(positive_class=_Parameter('class', required=True),
                           threshold=_Parameter('number', default=0.5, minimum=0, maximum=1),
                           C=_Parameter('number', default=1.0, minimum=0, exclusive=True),
                           solver=_Parameter('string', default='lbfgs', choices=('lbfgs',)),
                           penalty=_Parameter('string', default='l2', choices=('l2',)),
                           max_iter=_Parameter('integer', default=1000, minimum=1))
    if operator == 'explore.decisiontree':
        definitions.update(task=_Parameter('string', required=True, choices=('classification', 'regression')),
                           max_depth=_Parameter('integer', default=4, minimum=1, maximum=16),
                           min_samples_leaf=_Parameter('integer', default=1, minimum=1))
    if operator in {'explore.anova', 'explore.chisquare'}:
        definitions['alpha'] = _Parameter('number', default=0.05, minimum=0, maximum=1, exclusive=True)
    return definitions


def resolve_parameters(operator: str, parameters: dict[str, str]) -> dict:
    """Parse one complete invocation from the existing SQL string configuration."""
    definitions = _parameters(operator)
    if not isinstance(parameters, dict) or parameters.keys() - definitions.keys():
        raise ValueError('unknown statistical parameter or invalid parameter object')
    if 'bins' in parameters and 'edges' in parameters:
        raise ValueError('bins and edges are mutually exclusive')
    result = {}
    for key, definition in definitions.items():
        if key in parameters:
            result[key] = definition.decode(parameters[key], key)
        elif definition.required:
            raise ValueError(f'{key}: required parameter missing')
        elif definition.default is not _UNSET and not (key == 'bins' and 'edges' in parameters):
            result[key] = copy.deepcopy(definition.default)
    if 'n_components' in result and result['n_components'] > len(result['features']):
        raise ValueError('n_components exceeds the selected feature count')
    if 'target' in result and result['target'] in result['features']:
        raise ValueError('target must not also be a feature')
    for left, right in [('value_column', 'group'), ('col1', 'col2')]:
        if left in result and right in result and result[left] == result[right]:
            raise ValueError(f'{left} and {right} must select different fields')
    return result


def _s(name, nullable=False):
    return pa.field(name, pa.string(), nullable=nullable)


def _f(name, nullable=False):
    return pa.field(name, pa.float64(), nullable=nullable)


def _u(name):
    return pa.field(name, pa.uint64(), nullable=False)


def _i(name, nullable=False):
    return pa.field(name, pa.int32(), nullable=nullable)


def _b(name):
    return pa.field(name, pa.bool_(), nullable=False)


_HISTOGRAM = pa.schema([_s('feature'), _i('bin_index'), _f('lower'), _f('upper'), _b('right_closed'),
                        _u('count'), _f('proportion'), _f('density', True), _u('n_valid')])
_PREPROCESSING = pa.schema([_s('feature'), _f('center'), _f('scale'), _s('fit_partition')])
_EXPLAINED = pa.schema([_i('component'), _f('eigenvalue'), _f('ratio'), _f('cumulative_ratio')])
_LOADINGS = pa.schema([_i('component'), _s('feature'), _f('weight')])
_CENTERS = pa.schema([_s('feature'), _f('center')])
_COEFFICIENTS = pa.schema([_s('term'), _f('coefficient'), _s('space')])
_CURVE = pa.schema([_s('partition'), _i('point_index'), _f('threshold', True), _s('endpoint', True),
                   _f('x'), _f('y')])


def _fixed_primary(operator):
    return {
        'statistic.basic': pa.schema([_s('feature'), _u('n_valid'), _u('n_null')]
                                    + [_f(name, True) for name in ['min', 'max', 'mean', 'std', 'q25',
                                                                  'median', 'q75', 'p95', 'p99']]),
        'statistic.hist': _HISTOGRAM,
        'statistic.correlation': pa.schema([_s('feature_x'), _s('feature_y'), _f('coefficient', True),
                                           _u('n'), _s('undefined_reason', True), _s('x_field_id'), _s('y_field_id')]),
        'explore.anova': pa.schema([_f('f_statistic'), _f('p_value'), _i('df_between'), _i('df_within'),
                                   _f('eta_squared'), _f('alpha'), _b('reject_null'), _u('n'), _i('group_count')]),
        'explore.chisquare': pa.schema([_f('chi2'), _f('p_value'), _i('dof'), _f('cramers_v'), _f('alpha'),
                                       _b('reject_null'), _u('n'), _u('low_expected_count'), _f('low_expected_ratio')]),
    }.get(operator)


def _field(schema, name):
    indices = schema.get_all_field_indices(name)
    if len(indices) != 1:
        raise ValueError(f'input field missing or ambiguous: {name}')
    return schema.field(indices[0])


def _numeric(field):
    if not (pa.types.is_integer(field.type) or pa.types.is_floating(field.type) or pa.types.is_decimal(field.type)):
        raise ValueError(f'numeric input field required: {field.name}')


def _category(field):
    if not (pa.types.is_boolean(field.type) or pa.types.is_integer(field.type)
            or pa.types.is_string(field.type) or pa.types.is_large_string(field.type)):
        raise ValueError(f'categorical bool/integer/string field required: {field.name}')


def _sample_fields(operator, parameters, input_schema):
    fields = [_u('row_id')]
    for index, name in enumerate(parameters.get('features', [])):
        source = _field(input_schema, name)
        _numeric(source)
        fields.append(pa.field(f'feature_{index}', pa.float64(), nullable=operator == 'statistic.basic',
                               metadata=source.metadata))
    for index, name in enumerate(parameters['id_columns']):
        source = _field(input_schema, name)
        if pa.types.is_nested(source.type):
            raise ValueError(f'scalar identity field required: {name}')
        fields.append(source.with_name(f'id_{index}'))
    if 'time_column' in parameters:
        source = _field(input_schema, parameters['time_column'])
        if not (pa.types.is_timestamp(source.type) or pa.types.is_date(source.type)):
            raise ValueError('time_column requires a timestamp or date with an explicit unit')
        fields.append(source.with_name('time_value'))
    return fields


def _boxes(group_type):
    return pa.schema([pa.field('group_key', group_type, nullable=False), _u('n')]
                     + [_f(name, True) for name in ['minimum', 'q1', 'median', 'q3', 'maximum',
                                                   'whisker_low', 'whisker_high']])


def _box_plot(group_type):
    return pa.schema([pa.field('group_key', group_type, nullable=False)]
                     + [_f(name, True) for name in ['whisker_low', 'q1', 'median', 'q3', 'whisker_high', 'outlier']]
                     + [pa.field('row_id', pa.uint64()), _s('record_kind')])


def result_schemas(operator: str, parameters: dict, input_schema: pa.Schema, *,
                   display_sources=()) -> dict[str, pa.Schema]:
    """Resolve exact table schemas from parsed parameters and actual input fields.

    Row-value checks (precision, class membership, sample/rank sufficiency) belong
    to the later input preparation and algorithm slices, not this schema boundary.
    """
    _parameters(operator)
    samples = _sample_fields(operator, parameters, input_schema)
    excluded = pa.schema([_u('row_id'), _s('field'), _s('reason')]
                         + [field for field in samples if field.name.startswith('id_')])
    tables = {'excluded': excluded}
    fixed = _fixed_primary(operator)
    if fixed is not None:
        tables['primary'] = fixed
    if operator == 'statistic.basic':
        tables.update(samples=pa.schema(samples), histograms=_HISTOGRAM, boxes=_boxes(pa.string()),
                      box_plot=_box_plot(pa.string()),
                      outliers=pa.schema([_s('feature'), _u('row_id'), _f('value')]))
    if operator in {'statistic.hist', 'explore.anova'}:
        _numeric(_field(input_schema, parameters['value_column']))
        samples.append(_f('value', nullable=operator == 'statistic.hist'))
    if operator == 'statistic.hist':
        tables.update(samples=pa.schema(samples + [_i('bin_index', True)]),
                      counts=pa.schema([_u(name) for name in ['n_input', 'n_valid', 'n_null',
                                                             'n_underflow', 'n_overflow']]))
    if operator == 'statistic.correlation':
        tables['samples'] = pa.schema(samples)
    if operator == 'explore.pca':
        tables.update(primary=pa.schema(samples + [_f(f'pc_{i + 1}') for i in range(parameters['n_components'])]),
                      explained=_EXPLAINED, loadings=_LOADINGS, preprocessing=_PREPROCESSING, pca_centers=_CENTERS)
    if operator == 'explore.kmeans':
        tables.update(primary=pa.schema(samples + [_i('cluster'), _f('distance')]),
                      centers=pa.schema([_i('cluster'), _s('feature'), _f('center_original'), _f('center_analysis')]),
                      clusters=pa.schema([_i('cluster'), _u('count')]), preprocessing=_PREPROCESSING)
        if len(parameters['features']) > 2:
            tables.update(projection=pa.schema([_u('row_id'), _f('projection_1'), _f('projection_2'), _i('cluster')]),
                          projection_centers=_CENTERS, projection_loadings=_LOADINGS, projection_explained=_EXPLAINED)
    if operator == 'explore.isolation_forest':
        tables.update(primary=pa.schema(samples + [_f('score'), _b('is_anomaly')]), score_histogram=_HISTOGRAM,
                      thresholds=pa.schema([_f('threshold'), _s('contamination'), _u('n_anomaly'), _u('n_valid')]))
    classification = operator == 'explore.logit' or (operator == 'explore.decisiontree'
                                                     and parameters['task'] == 'classification')
    class_type = pa.string()
    if operator in _SUPERVISED:
        source = _field(input_schema, parameters['target'])
        if classification:
            _category(source)
            class_type = source.type
            if operator == 'explore.logit':
                positive = parameters['positive_class']
                valid = (type(positive) is bool if pa.types.is_boolean(class_type) else
                         type(positive) is int if pa.types.is_integer(class_type) else type(positive) is str)
                if not valid:
                    raise ValueError('positive_class must have the actual target scalar type')
                if pa.types.is_integer(class_type):
                    signed = pa.types.is_signed_integer(class_type)
                    low = -(2 ** (class_type.bit_width - 1)) if signed else 0
                    high = 2 ** (class_type.bit_width - int(signed)) - 1
                    if not low <= positive <= high:
                        raise ValueError('positive_class exceeds the actual target integer range')
        else:
            _numeric(source)
        target_type = class_type if classification else pa.float64()
        primary = samples + [pa.field('target_value', target_type, nullable=False)]
        if operator == 'explore.logit':
            primary += [_f('positive_probability'), pa.field('predicted_class', class_type, nullable=False)]
            tables.update(roc=_CURVE, pr=_CURVE,
                          probability_histogram=_HISTOGRAM.append(_s('partition')))
        else:
            primary.append(pa.field('prediction', target_type, nullable=False))
            if not classification:
                primary.append(_f('residual'))
            if operator == 'explore.decisiontree':
                primary.append(_i('leaf_id'))
        tables['primary'] = pa.schema(primary + [_s('partition')])
        if operator != 'explore.decisiontree':
            tables.update(coefficients=_COEFFICIENTS, preprocessing=_PREPROCESSING)
        if classification:
            tables['confusion'] = pa.schema([_s('partition'), pa.field('actual_class', class_type, nullable=False),
                                            pa.field('predicted_class', class_type, nullable=False), _u('count')])
        if operator == 'explore.decisiontree':
            tables.update(nodes=pa.schema([_i('node_id'), _i('parent_id', True), _s('branch', True),
                                           _s('feature', True), _f('threshold', True), _s('label'), _s('summary'),
                                           _u('train_count'), _f('impurity'),
                                           pa.field('prediction', target_type, nullable=False)]),
                          node_statistics=pa.schema([_i('node_id'), pa.field('class_value', class_type),
                                                     _u('count'), _f('mean', True), _f('std', True)]),
                          members=pa.schema([_i('node_id'), _u('row_id'), _s('partition')]))
    if operator in _SUPERVISED or operator == 'explore.kmeans':
        tables['metrics'] = pa.schema([_s('partition'), _s('metric'), pa.field('class_value', class_type),
                                       _f('value', True), _u('n'), _s('undefined_reason', True)])
    if operator == 'explore.anova':
        source = _field(input_schema, parameters['group'])
        _category(source)
        tables.update(samples=pa.schema(samples + [pa.field('group_value', source.type, nullable=False)]),
                      groups=pa.schema([pa.field('group_value', source.type, nullable=False),
                                        _u('n'), _f('mean'), _f('std')]),
                      boxes=_boxes(source.type), box_plot=_box_plot(source.type),
                      outliers=pa.schema([pa.field('group_value', source.type, nullable=False),
                                          _u('row_id'), _f('value')]))
    if operator == 'explore.chisquare':
        categories = [_field(input_schema, parameters[key]) for key in ['col1', 'col2']]
        for source in categories:
            _category(source)
        roles = [pa.field(name, source.type, nullable=False)
                 for name, source in zip(['col1_value', 'col2_value'], categories)]
        tables.update(samples=pa.schema(samples + roles),
                      contingency=pa.schema(roles + [_u('observed'), _f('expected'), _f('contribution'),
                                                     _f('pearson_residual')]))
    for source in display_sources:
        if source not in tables or source not in {'primary', 'samples', 'projection', 'roc', 'pr', 'box_plot'}:
            raise ValueError(f'unsupported display source: {source}')
        tables['display_' + source] = tables[source]
    return tables


def validate_results(schemas: dict[str, pa.Schema], datasets: dict[str, pa.Table]) -> None:
    """Validate one complete analysis at its publication boundary."""
    if datasets.keys() != schemas.keys():
        raise ValueError('analysis dataset identities do not match the declared result schemas')
    for name, schema in schemas.items():
        table = datasets[name]
        if not isinstance(table, pa.Table) or not table.schema.equals(schema, check_metadata=True):
            raise ValueError(f'{name}: result schema mismatch')
        for field, column in zip(schema, table.columns):
            if not field.nullable and column.null_count:
                raise ValueError(f'{name}.{field.name}: NULL in a non-nullable result field')
            if pa.types.is_floating(field.type):
                finite = pc.fill_null(pc.is_finite(column.cast(pa.float64())), True)
                if pc.any(pc.invert(finite)).as_py():
                    raise ValueError(f'{name}.{field.name}: non-finite result value')


def _json_row(schema):
    properties = {}
    for field in schema:
        kind = ('integer' if pa.types.is_integer(field.type) else
                'number' if pa.types.is_floating(field.type) else
                'boolean' if pa.types.is_boolean(field.type) else 'string')
        properties[field.name] = dict(type=[kind, 'null'] if field.nullable else kind,
                                     description=f'Arrow {field.type}; field order is resolved at invocation.')
    return dict(type='object', properties=properties, required=schema.names, additionalProperties=False)


def operator_contract(operator: str) -> dict:
    """Produce an author declaration understood by the existing operator catalog."""
    definitions = _parameters(operator)
    normalized = dict(type='object', properties={key: value.schema() for key, value in definitions.items()},
                      required=[key for key, value in definitions.items() if value.required],
                      additionalProperties=False)
    wire_properties = {}
    decoded = []
    for key, definition in definitions.items():
        wire = dict(type='string', description=f'{key}: ' + json.dumps(definition.schema(), ensure_ascii=False))
        if definition.kind == 'string':
            wire['minLength'] = 1
            if definition.choices:
                wire['enum'] = list(definition.choices)
        elif definition.kind != 'contamination':
            decoded.append(dict(key=key, encoding='json', schema_ref=f'#/resources/parameters/{key}'))
        if definition.default is not _UNSET:
            wire['default'] = (definition.default if isinstance(definition.default, str)
                               else json.dumps(definition.default, separators=(',', ':')))
        wire_properties[key] = wire
    wire_schema = dict(type='object', properties=wire_properties, required=normalized['required'],
                       additionalProperties=False)
    if operator == 'statistic.hist':
        for schema in [normalized, wire_schema]:
            schema['not'] = dict(required=['bins', 'edges'])
    primary_schema = _fixed_primary(operator)
    if primary_schema is not None:
        row = _json_row(primary_schema)
    else:
        fields = [_u('row_id')]
        if operator == 'explore.kmeans':
            fields += [_i('cluster'), _f('distance')]
        elif operator == 'explore.isolation_forest':
            fields += [_f('score'), _b('is_anomaly')]
        elif operator in _SUPERVISED:
            fields += [_s('partition')]
            if operator == 'explore.logit':
                fields += [_f('positive_probability')]
        row = _json_row(pa.schema(fields))
        row['patternProperties'] = {'^feature_[0-9]+$': dict(type='number'), '^id_[0-9]+$': {}}
        row['properties']['time_value'] = dict(type=['string', 'null'])
        if operator == 'explore.pca':
            row['patternProperties']['^pc_[1-9][0-9]*$'] = dict(type='number')
        if operator in _SUPERVISED:
            row['properties']['target_value'] = dict(type=['number', 'boolean', 'string'])
            row['required'].append('target_value')
            if operator == 'explore.logit':
                row['properties']['predicted_class'] = dict(type=['boolean', 'integer', 'string'])
                row['required'].append('predicted_class')
            else:
                row['properties']['prediction'] = dict(type=['number', 'boolean', 'string'])
                row['properties']['residual'] = dict(type='number')
                row['required'].append('prediction')
            if operator == 'explore.decisiontree':
                row['properties']['leaf_id'] = dict(type='integer')
                row['required'].append('leaf_id')
    roles = []
    for key in ['features', 'value_column', 'target', 'group', 'col1', 'col2', 'id_columns', 'time_column']:
        if key in definitions:
            roles.append(dict(role_id=key, required=definitions[key].required, types=[], nullable=None,
                              semantic_requirements={}, selector=dict(kind='config', scope='root',
                                  pointer='/' + key,
                                  cardinality='many' if key in {'features', 'id_columns'} else 'one')))
    category, name = operator.split('.')
    output = dict(port_id='primary', shape='dataframe',
                  mode='fixed' if primary_schema is not None else 'configured', rules=[])
    resources = dict(primary_row=row, parameters=normalized['properties'])
    if primary_schema is not None:
        resources['primary'] = dict(fields=[dict(name=field.name, nullable=field.nullable,
            type=dict(system='arrow', name=str(field.type), parameters={})) for field in primary_schema])
        output['structure_ref'] = '#/resources/primary'
    return dict(
        schema_id='flowsql.operator-data-contract', title=_TITLES[operator],
        operator=dict(category=category, name=name, version='1'),
        configuration=dict(invocation_schema=wire_schema, normalized_config_schema=normalized,
                           decoded_parameters=decoded,
                           affects={key: ['#/inputs', '#/outputs'] for key in definitions}),
        inputs=[dict(port_id='input', min_count=1, max_count=1, shape='dataframe', roles=roles)],
        outputs=[output], resources=resources,
        limitations=['仅支持有限表；结果Schema由已解析参数及实际输入Schema共同确定。',
                     '附属表由分析结果读取入口访问，不是额外SQL输出端口。',
                     '相关不表示因果；检验假设、拟合范围与展示采样均须随实际结果发布。'])
