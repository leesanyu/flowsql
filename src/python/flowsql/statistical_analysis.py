# Copyright (C) 2026 LIHUO. All rights reserved.
# Licensed under the MIT License.
"""Production analysis publication: complete calculations and explicit reading views."""
from importlib.metadata import version

import numpy as np
import pyarrow as pa

from .statistical_input import prepare_input
from .statistical_descriptive import calculate_descriptive
from .statistical_unsupervised import calculate_unsupervised
from .statistical_supervised import calculate_supervised


def sample_table(table, *, budget=5000, seed=42, keep=None):
    if table.num_rows <= budget:
        return table
    fixed = np.array(keep if keep is not None else [], dtype=np.int64)
    available = np.setdiff1d(np.arange(table.num_rows), fixed, assume_unique=True)
    chosen = np.random.default_rng(seed).choice(available, min(budget - len(fixed), len(available)), replace=False)
    return table.take(pa.array(np.sort(np.concatenate([fixed, chosen]))))


def _cell(value, dtype):
    if value is None:
        return None
    kind = ('decimal' if pa.types.is_uint64(dtype) else 'int64' if pa.types.is_integer(dtype) else
            'float64' if pa.types.is_floating(dtype) else 'string')
    text = ('true' if value else 'false') if pa.types.is_boolean(dtype) else str(value)
    return dict(type=kind, value=text)


class Views:
    def __init__(self, tables):
        self.tables, self.views = tables, []

    def fid(self, dataset, field):
        index = self.tables[dataset].schema.get_field_index(field)
        assert index >= 0, (dataset, field)
        return f'f{index}'

    def add(self, identity, kind, dataset, title, mapping=None, **kwargs):
        view = dict(view_id=identity, kind=kind, dataset_id=dataset, title=title,
                    mapping={role: self.fid(dataset, field) for role, field in (mapping or {}).items()}, **kwargs)
        self.views.append(view)
        return view

    def filter(self, view, field, values, label, *, default=0, control='range'):
        table = self.tables[view['dataset_id']]
        identity = self.fid(view['dataset_id'], field)
        dtype = table.schema.field(field).type
        options = [dict(label=str(value), value=_cell(value, dtype)) for value in values]
        view.setdefault('filters', []).append(dict(field_id=identity, op='eq', value=options[default]['value']))
        view.setdefault('controls', []).append(dict(control_id=control, kind='filter', field_id=identity,
                                                    label=label, default=default, options=options))

    def axes(self, view, field_options, *, x=0, y=1):
        for role, default in [('x', x), ('y', min(y, len(field_options) - 1))]:
            view.setdefault('controls', []).append(dict(control_id=role, kind='mapping', role=role,
                label='横轴' if role == 'x' else '纵轴', default=default,
                options=[dict(label=label, value=self.fid(view['dataset_id'], field))
                         for label, field in field_options]))

    def selection(self, view, dataset, source, target, *, extra=(), lookup=None):
        selection = dict(dataset_id=dataset, source_field=self.fid(view['dataset_id'], source),
                         target_field=self.fid(dataset, target))
        if extra:
            selection['additional_matches'] = [dict(source_field=self.fid(view['dataset_id'], left),
                                                     target_field=self.fid(dataset, right)) for left, right in extra]
        if lookup:
            destination, left, right = lookup
            selection['lookup'] = dict(dataset_id=destination, source_field=self.fid(dataset, left),
                                       target_field=self.fid(destination, right))
        view['selection'] = selection

    def display(self, dataset, *, keep=None, method='均匀无放回抽样', seed=42):
        full = self.tables[dataset]
        if len(full) <= 5000:
            return dataset, None
        identity = 'display_' + dataset
        self.tables[identity] = sample_table(full, seed=seed, keep=keep)
        return identity, dict(method=method, seed=seed, total=len(full), displayed=len(self.tables[identity]))


def _box(views, params, *, basic=False):
    table = views.tables['box_plot']
    summaries = np.flatnonzero(np.array(table['record_kind'].to_pylist()) == 'summary')
    dataset, sample = views.display('box_plot', keep=summaries, method='保留全部箱线摘要，离群点均匀抽样')
    view = views.add('box', 'box', dataset, '箱线与离群点', dict(x='group_key', lower='whisker_low', q1='q1',
        median='median', q3='q3', upper='whisker_high', outlier='outlier', row_id='row_id'))
    if sample:
        view['options'] = dict(sample=sample)
    if basic:
        views.filter(view, 'group_key', params['features'], '字段')
        if sample:
            full_groups = table['group_key'].to_pylist()
            shown_groups = views.tables[dataset]['group_key'].to_pylist()
            for option, name in zip(view['controls'][-1]['options'], params['features']):
                option['sample'] = dict(sample, total=full_groups.count(name), displayed=shown_groups.count(name))
    views.selection(view, 'samples', 'row_id', 'row_id')


def _hist(views, dataset, title, *, feature=None, identity='histogram'):
    table = views.tables[dataset]
    bins = table.to_pylist()
    if feature is not None:
        bins = [row for row in bins if row['feature'] == feature]
    constant = bool(bins) and all(row['lower'] == row['upper'] for row in bins)
    widths = [row['upper'] - row['lower'] for row in bins]
    unequal = bool(widths) and any(not np.isclose(width, widths[0], rtol=1e-12, atol=0) for width in widths)
    if constant:
        view = views.add(identity, 'bar', dataset, title, dict(x='lower', y='count'))
    else:
        view = views.add(identity, 'histogram', dataset, title,
                         dict(lower='lower', upper='upper', count='density' if unequal else 'count'))
    view['options'] = dict(x_label=feature or '取值', y_label='概率密度' if unequal else '频数')
    view['description'] = '左闭右开，末箱右闭；比例分母为全部有效值，显式箱界外数量另存。'
    return view


def _descriptive_views(operator, data, tables):
    params = data.parameters
    views = Views(tables)
    def label(name):
        unit = (data.table.schema.field(name).metadata or {}).get(b'unit', b'').decode()
        return name + (f' ({unit})' if unit else '')
    if operator == 'statistic.basic':
        views.add('summary', 'table', 'primary', '基本统计摘要')
        # A constant uses bar geometry; regular fields share a histogram control.
        for constant in [False, True]:
            features = [name for name in params['features'] if any(
                row['feature'] == name and (row['lower'] == row['upper']) == constant
                for row in tables['histograms'].to_pylist())]
            if not features and not constant and not len(tables['histograms']):
                features = params['features']
            if features:
                view = _hist(views, 'histograms', '常量分布' if constant else '字段分布', feature=features[0],
                              identity='constant_distribution' if constant else 'distribution')
                views.filter(view, 'feature', features, '字段')
                for option, name in zip(view['controls'][-1]['options'], features):
                    option['x_label'] = label(name)
        _box(views, params, basic=True)
    elif operator == 'statistic.hist':
        view = _hist(views, 'primary', '数值分布', feature=params['value_column'])
        view['options']['x_label'] = label(params['value_column'])
        views.selection(view, 'samples', 'bin_index', 'bin_index')
        views.add('counts', 'table', 'counts', '有效、缺失与箱界外数量')
    elif operator == 'statistic.correlation':
        heat = views.add('correlation', 'heatmap', 'primary', '相关系数',
                          dict(x='feature_x', y='feature_y', value='coefficient'),
                          options=dict(color_min=-1, color_max=1))
        heat['drilldown'] = dict(view_id='pairs', x_field=views.fid('primary', 'x_field_id'),
                                 y_field=views.fid('primary', 'y_field_id'))
        dataset, sample = views.display('samples')
        scatter = views.add('pairs', 'scatter', dataset, '完整案例的配对样本', dict(x='feature_0', y='feature_1'))
        views.axes(scatter, [(label(name), f'feature_{i}') for i, name in enumerate(params['features'])])
        if sample:
            scatter['options'] = dict(sample=sample)
        views.selection(scatter, 'samples', 'row_id', 'row_id')
    elif operator == 'explore.anova':
        _box(views, params)
        for identity, field, title in [('group_count', 'n', '各组有效数量'), ('group_mean', 'mean', '各组均值')]:
            view = views.add(identity, 'bar', 'groups', title, dict(x='group_value', y=field))
            views.selection(view, 'samples', 'group_value', 'group_value')
        views.add('test', 'table', 'primary', 'ANOVA 检验与效应量')
    elif operator == 'explore.chisquare':
        view = views.add('contingency', 'heatmap', 'contingency', '列联表',
                          dict(x='col1_value', y='col2_value', value='observed'))
        view['controls'] = [dict(control_id='measure', kind='mapping', role='value', label='度量', default=0,
            options=[dict(label=title, value=views.fid('contingency', field)) for title, field in
                     [('观测频数', 'observed'), ('期望频数', 'expected'), ('卡方贡献', 'contribution'),
                      ('Pearson残差', 'pearson_residual')]])]
        views.selection(view, 'samples', 'col1_value', 'col1_value', extra=[('col2_value', 'col2_value')])
        views.add('test', 'table', 'primary', '卡方检验、效应量与低期望频数比例')
    return views.views


def _unsupervised_views(operator, data, tables):
    p = data.parameters
    views = Views(tables)
    def label(name):
        unit = (data.table.schema.field(name).metadata or {}).get(b'unit', b'').decode()
        return name + (f' ({unit})' if unit else '')
    keep = None
    method = '均匀无放回抽样'
    if operator == 'explore.isolation_forest':
        flags = np.array(tables['primary']['is_anomaly'])
        scores = np.array(tables['primary']['score'])
        candidates = np.flatnonzero(flags)
        keep = candidates[np.argsort(-scores[candidates], kind='stable')][:2500]
        method = '保留最高评分的至多2500个异常，再从剩余记录均匀抽样'
    source = 'projection' if operator == 'explore.kmeans' and len(p['features']) > 2 else 'primary'
    dataset, sample = views.display(source, keep=keep, method=method, seed=p.get('seed', 42))
    if operator == 'explore.pca':
        explained = views.add('explained', 'bar', 'explained', '主成分解释率', dict(x='component', y='ratio'),
                              options=dict(y_min=0, y_max=1, x_label='主成分', y_label='解释方差比例'))
        explained['controls'] = [dict(control_id='measure', kind='mapping', role='y', label='度量', default=0,
            options=[dict(label=title, value=views.fid('explained', field))
                     for title, field in [('解释方差比例', 'ratio'), ('累计解释比例', 'cumulative_ratio')]])]
        count = p['n_components']
        scatter = views.add('scores', 'scatter', dataset, '主成分得分',
                            dict(x='pc_1' if count > 1 else 'row_id', y='pc_2' if count > 1 else 'pc_1'))
        if count > 1:
            views.axes(scatter, [(f'PC {i+1}', f'pc_{i+1}') for i in range(count)])
        else:
            scatter['options'] = dict(x_label='样本序号', y_label='PC 1')
        views.selection(scatter, 'primary', 'row_id', 'row_id')
        views.add('loadings', 'heatmap', 'loadings', '主成分载荷（轴系数）',
                  dict(x='feature', y='component', value='weight'), options=dict(color_min=-1, color_max=1))
    elif operator == 'explore.kmeans':
        dimensions = len(p['features'])
        if dimensions > 2:
            mapping = dict(x='projection_1', y='projection_2', series='cluster')
            options = dict(x_label='展示 PC 1', y_label='展示 PC 2')
        else:
            mapping = dict(x='feature_0' if dimensions == 2 else 'row_id',
                           y='feature_1' if dimensions == 2 else 'feature_0', series='cluster')
            options = dict(x_label=label(p['features'][0]) if dimensions == 2 else '样本序号',
                           y_label=label(p['features'][-1]))
        scatter = views.add('clusters', 'scatter', dataset, '聚类样本（PCA展示投影）' if dimensions > 2 else '聚类样本',
                            mapping, options=options)
        views.selection(scatter, 'primary', 'row_id', 'row_id')
        sizes = views.add('cluster_sizes', 'bar', 'clusters', '各簇完整成员数量', dict(x='cluster', y='count'))
        views.selection(sizes, 'primary', 'cluster', 'cluster')
        centers = views.add('centers', 'heatmap', 'centers',
                            '标准化中心' if p['standardize'] == 'zscore' else '原单位中心（未标准化）',
                            dict(x='feature', y='cluster', value='center_analysis'))
        views.selection(centers, 'primary', 'cluster', 'cluster')
    else:
        histogram = _hist(views, 'score_histogram', '异常评分分布', feature='score')
        threshold = tables['thresholds']['threshold'][0].as_py()
        histogram['options'].update(x_label='异常评分（越大越异常）',
            reference_lines=[dict(axis='x', value=threshold, label='异常阈值（严格大于）')])
        dimensions = len(p['features'])
        scatter = views.add('anomalies', 'scatter', dataset, '异常标记样本',
            dict(x='feature_0' if dimensions > 1 else 'row_id',
                 y='feature_1' if dimensions > 1 else 'feature_0', series='is_anomaly'),
            options=dict(x_label=label(p['features'][0]) if dimensions > 1 else '样本序号',
                         y_label=label(p['features'][1] if dimensions > 1 else p['features'][0])))
        views.selection(scatter, 'primary', 'row_id', 'row_id')
        if 'time_column' in p:
            dtype = data.table.schema.field(p['time_column']).type
            time = views.add('time', 'scatter', dataset, '按时间查看异常评分',
                dict(x='time_value', y='score', series='is_anomaly'), options=dict(x_type='time',
                    time_unit=dtype.unit if pa.types.is_timestamp(dtype) else 'date32' if pa.types.is_date32(dtype) else 'date64',
                    timezone=dtype.tz or 'UTC' if pa.types.is_timestamp(dtype) else 'UTC',
                    x_label=p['time_column'], y_label='异常评分',
                    reference_lines=[dict(axis='y', value=threshold, label='异常阈值（严格大于）')]))
            if sample:
                time['options']['sample'] = sample
            views.selection(time, 'primary', 'row_id', 'row_id')
    if sample:
        scatter.setdefault('options', {})['sample'] = sample
    return views.views


def _partition_display(views, dataset, parameters):
    full = views.tables[dataset]
    partitions = list(dict.fromkeys(full['partition'].to_pylist()))
    tables, metadata = [], {}
    for partition in partitions:
        indices = np.flatnonzero(np.array(full['partition'].to_pylist()) == partition)
        selected = full.take(pa.array(indices))
        if dataset in {'roc', 'pr'} and len(selected) > 5000:
            thresholds = selected['threshold'].to_pylist()
            values = np.array([np.nan if value is None else value for value in thresholds])
            eligible = np.flatnonzero(values >= parameters['threshold'])
            current = (int(eligible[-1] if dataset == 'roc' else eligible[0]) if len(eligible)
                       else 0 if dataset == 'roc' else len(selected)-1)
            keep = np.unique(np.r_[0, len(selected)-1, current,
                np.linspace(0, len(selected)-1, 4997, dtype=int)])
            shown = selected.take(pa.array(keep))
            method = '曲线简化：保留端点、当前阈值工作点及等序号点'
        else:
            shown = sample_table(selected, seed=parameters['seed'])
            method = '分区内均匀无放回抽样'
        tables.append(shown)
        metadata[partition] = dict(method=method, seed=parameters['seed'], total=len(selected), displayed=len(shown))
    if any(info['total'] != info['displayed'] for info in metadata.values()):
        identity = 'display_' + dataset
        views.tables[identity] = pa.concat_tables(tables)
        return identity, metadata
    return dataset, None


def _supervised_views(operator, data, tables):
    p = data.parameters
    views = Views(tables)
    fit = p['evaluation'] == 'fit'
    scopes = ['fit'] if fit else ['train', 'validation']
    selected = 0 if fit else 1
    caption = '样本内拟合' if fit else '训练/验证（默认验证）'
    def scope(view, metadata=None):
        views.filter(view, 'partition', scopes, '评价分区', default=selected, control='partition')
        if metadata:
            control = view['controls'][-1]
            for option, name in zip(control['options'], scopes):
                option['sample'] = metadata[name]
            view.setdefault('options', {})['sample'] = metadata[scopes[selected]]
    if operator == 'explore.regression':
        dataset, metadata = _partition_display(views, 'primary', p)
        scatter = views.add('predictions', 'scatter', dataset, '实际与预测 · ' + caption,
            dict(x='target_value', y='prediction'), options=dict(x_label=p['target']+'（实际）',
                y_label=p['target']+'（预测）', reference_lines=[dict(axis='y', value=0, diagonal=True, label='实际=预测')]))
        scope(scatter, metadata)
        views.selection(scatter, 'primary', 'row_id', 'row_id')
        residual = views.add('residuals', 'scatter', dataset, '残差 · ' + caption,
            dict(x='prediction', y='residual'), options=dict(x_label=p['target']+'（预测）',
                y_label='实际−预测', reference_lines=[dict(axis='y', value=0, label='零残差')]))
        scope(residual, metadata)
        views.selection(residual, 'primary', 'row_id', 'row_id')
    if operator in {'explore.regression', 'explore.logit'}:
        views.add('coefficients', 'bar', 'coefficients',
            '拟合系数（标准化空间）' if p.get('standardize') == 'zscore' else '拟合系数（原单位空间）',
            dict(x='term', y='coefficient'))
    if operator == 'explore.logit':
        histogram = _hist(views, 'probability_histogram', '正类概率分布 · ' + caption)
        histogram['options'].update(x_label='正类概率', x_min=0, x_max=1,
            reference_lines=[dict(axis='x', value=p['threshold'], label='分类阈值')])
        scope(histogram)
        for name, title in [('roc', 'ROC'), ('pr', 'PR')]:
            dataset, metadata = _partition_display(views, name, p)
            curve = views.add(name, 'line', dataset, title+' · '+caption, dict(x='x', y='y', order='point_index'),
                options=dict(x_type='value', x_min=0, x_max=1, y_min=0, y_max=1,
                    x_label='假阳性率' if name == 'roc' else '召回率', y_label='真正率' if name == 'roc' else '精确率'))
            if name == 'pr':
                curve['options']['line_step'] = 'start'
            scope(curve, metadata)
    if operator == 'explore.decisiontree':
        tree = views.add('tree', 'tree', 'nodes', '决策树（训练成员统计）',
            dict(node='node_id', parent='parent_id', label='label', count='train_count', summary='summary'))
        views.selection(tree, 'members', 'node_id', 'node_id', lookup=('primary', 'row_id', 'row_id'))
        if p['task'] == 'regression':
            dataset, metadata = _partition_display(views, 'primary', p)
            residual = views.add('residuals', 'scatter', dataset, '残差 · '+caption,
                dict(x='prediction', y='residual'), options=dict(x_label=p['target']+'（预测）',
                    y_label='实际−预测', reference_lines=[dict(axis='y', value=0, label='零残差')]))
            scope(residual, metadata)
            views.selection(residual, 'primary', 'row_id', 'row_id')
    if 'confusion' in tables:
        confusion = views.add('confusion', 'heatmap', 'confusion', '混淆计数 · '+caption,
            dict(x='predicted_class', y='actual_class', value='count'), options=dict(x_label='预测类别', y_label='实际类别'))
        scope(confusion)
        target = 'predicted_class' if operator == 'explore.logit' else 'prediction'
        views.selection(confusion, 'primary', 'actual_class', 'target_value',
                        extra=[('predicted_class', target), ('partition', 'partition')])
    metrics = views.add('metrics', 'table', 'metrics', '评价指标 · '+caption)
    scope(metrics)
    return views.views


def analyze(operator, parameters, table):
    data = prepare_input(operator, parameters, table)
    unsupervised = operator in {'explore.pca', 'explore.kmeans', 'explore.isolation_forest'}
    supervised = operator in {'explore.regression', 'explore.logit', 'explore.decisiontree'}
    calculate = calculate_supervised if supervised else calculate_unsupervised if unsupervised else calculate_descriptive
    reading = _supervised_views if supervised else _unsupervised_views if unsupervised else _descriptive_views
    tables = calculate(operator, data)
    views = reading(operator, data, tables)
    roles = {key: parameters[key] for key in ['features', 'value_column', 'target', 'group', 'col1', 'col2',
                                            'id_columns', 'time_column'] if key in parameters}
    units = {field.name: (field.metadata or {}).get(b'unit', b'').decode() for field in table.schema}
    limitations = ['相关不表示因果，离群值不等于故障。', '展示选择不会重新计算，完整计算结果保存在具名表。']
    if operator == 'explore.anova':
        limitations += ['经典ANOVA假设观察独立、组内近似正态与方差齐性；未进行事后两两检验。']
    if operator == 'explore.chisquare':
        limitations += ['Pearson渐近检验，无Yates修正；低期望频数比例见主表，不自动合并类别。']
    if operator == 'explore.pca':
        limitations += ['载荷为components_轴系数；得分使用已保存的预处理及PCA中心，无白化。']
    if operator == 'explore.kmeans':
        limitations += ['聚类与距离在完整分析空间计算；高维PCA仅用于展示，簇编号没有排序含义。']
    if operator == 'explore.isolation_forest':
        limitations += ['score=-score_samples，越大越异常；严格大于阈值才标异常，auto不保证异常比例。']
    if supervised:
        limitations += ['预处理及模型仅使用训练分区拟合；默认验证评价。fit明确为样本内描述。',
                        '随机holdout假设观察独立，不证明重复对象或时间依赖的数据可泛化。',
                        '指标表保存分区与分母；未定义指标为NULL并给原因。系数不含显著性或置信区间。']
    basis = dict(description=operator, operator=operator, parameters=parameters, roles=roles, units=units,
                 population=dict(input_rows=len(table), valid_rows=len(data.indices),
                                 excluded_rows=len(set(tables['excluded']['row_id'].to_pylist()))),
                 dependencies={name: version(name) for name in ['numpy', 'scipy', 'scikit-learn', 'statsmodels',
                                                                'pyarrow']}, limitations=limitations)
    if supervised:
        basis['evaluation'] = dict(mode=parameters['evaluation'], seed=parameters['seed'],
            validation_fraction=parameters['validation_fraction'], preprocessing_fit='fit' if parameters['evaluation']=='fit' else 'train',
            partitions={name: tables['primary']['partition'].to_pylist().count(name)
                        for name in dict.fromkeys(tables['primary']['partition'].to_pylist())})
    primary = tables.pop('primary')
    return primary, dict(auxiliary=tables, basis=basis, views=views)
