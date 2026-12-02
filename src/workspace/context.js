// Converts query intent only. F1 verifies every reference; browser rows never enter evidence.
export function sameLocator(left, right) {
  const keys = ['kind', 'type', 'name', 'table', 'schema', 'database'];
  const normalized = (value, key) => key === 'schema' && value?.type === 'sqlite' ? value[key] || 'main' : value?.[key] || '';
  return keys.every((key) => normalized(left, key) === normalized(right, key));
}

export function convertHandoff(handoff, descriptor) {
  const source = handoff.source, description = descriptor.description;
  if (!handoff.context_revision || !source?.schema_revision ||
      !sameLocator(source.access_locator, descriptor.locator))
    throw Error('来源身份不匹配，请刷新探索来源');
  if (source.kind === 'dataframe' || handoff.snapshot_id)
    throw Error('探索快照租约不能直接复用；请明确重新取样，或阅读已存证据');
  const mapping = new Map(source.fields.map((field) => {
    const matches = description.fields.filter((f) => f.name === field.label);
    if (matches.length !== 1) throw Error('字段结构已变化，请刷新探索来源');
    return [field.field_id, matches[0].field_id];
  }));
  const field = (id) => {
    if (id === '*' || id === 'gw_count_fid') return '*';
    if (!mapping.has(id)) throw Error('不支持派生字段或表达式；原探索上下文已保留');
    return mapping.get(id);
  };
  const filter = (value) => {
    if (value.op) {
      if (!['and', 'or'].includes(value.op) || !value.filters?.length) throw Error('不支持的过滤组合');
      return { op: value.op, filters: value.filters.map(filter) };
    }
    const rule = value.rule;
    if (!rule || !['comparison', 'range', 'one of', 'not in', 'is null', 'is not null'].includes(rule.type))
      throw Error('不支持的筛选条件；原探索上下文已保留');
    if (rule.type === 'comparison' && !['eq', 'ne', 'lt', 'lte', 'gt', 'gte'].includes(rule.op))
      throw Error('不支持的比较条件');
    return { fid: field(value.fid), rule: structuredClone(rule) };
  };
  const workflow = handoff.workflow?.workflow;
  if (Object.keys(handoff.workflow || {}).some((key) => !['workflow', 'limit', 'offset'].includes(key)))
    throw Error('不支持此工作流设置；原探索上下文已保留');
  if (!Array.isArray(workflow) || !workflow.length) throw Error('请先绘图，再诊断当前数据');
  const aliases = new Set();
  const filters = [], converted = workflow.map((node) => {
    if (node.type === 'filter') {
      const items = node.filters.map(filter); filters.push(...items);
      return { type: 'filter', filters: items };
    }
    if (node.type === 'sort') return { ...node, by: node.by.map((id) => aliases.has(id) ? id : field(id)) };
    if (node.type !== 'view' || node.query?.length !== 1) throw Error('不支持此工作流；原探索上下文已保留');
    const query = node.query[0];
    if (query.op === 'raw') return { type: 'view', query: [{ op: 'raw', fields: query.fields.map(field) }] };
    if (query.op !== 'aggregate' || query.groupBy.some((id) => typeof id !== 'string'))
      throw Error('此图表的时间桶、直方图或表达式不能直接交接；原探索上下文已保留');
    const measures = query.measures.map((m) => {
      if (!['count', 'distinctCount', 'sum', 'mean', 'min', 'max'].includes(m.agg)) throw Error('不支持此聚合');
      aliases.add(m.asFieldKey);
      return { ...m, field: field(m.field) };
    });
    return { type: 'view', query: [{ op: 'aggregate', groupBy: query.groupBy.map(field), measures }] };
  });
  const selection = (handoff.selection?.filters || []).map(filter);
  filters.push(...selection);
  if (selection.length) converted.unshift({ type: 'filter', filters: selection });
  return {
    source_ref: descriptor.source_ref,
    filters,
    workflow: converted,
    ...(handoff.workflow.limit !== undefined ? { limit: handoff.workflow.limit } : {}),
    ...(handoff.workflow.offset !== undefined ? { offset: handoff.workflow.offset } : {}),
    observation: 'new',
    handoff_revision: handoff.context_revision,
    chart: handoff.chart,
    original: structuredClone(handoff),
  };
}

export class SessionProjection {
  constructor() { this.generation = 0; this.cursor = 0; this.snapshot = null; }
  select(id) { this.id = id; this.cursor = 0; this.snapshot = null; return ++this.generation; }
  apply(page, generation) {
    if (generation !== this.generation || page.snapshot.session_id !== this.id) return false;
    if (this.snapshot && page.snapshot.last_sequence < this.cursor) return false;
    this.snapshot = page.snapshot;
    this.cursor = page.snapshot.last_sequence;
    return true;
  }
}
