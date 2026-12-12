// Resolve saved declarations only. Changing a control never recomputes an analysis.
const cellKey = cell => cell === null ? "null" : JSON.stringify([cell.type, cell.value]);
const fieldIndex = (evidence, field) => {
  const index = evidence.fields.findIndex(value => value.field_id === field);
  if (index < 0) throw Error("视图引用了不存在的字段");
  return index;
};

export function resolveView(block, values = {}) {
  const mapping = { ...block.mapping }, filters = new Map();
  const options = { ...block.options };
  for (const filter of block.filters || []) filters.set(filter.field_id, filter);
  for (const control of block.controls || []) {
    const selected = values[control.control_id] ?? control.default;
    if (!Number.isInteger(selected) || !control.options[selected]) throw Error("视图控制项超出允许范围");
    const option = control.options[selected];
    if (control.kind === "mapping") {
      mapping[control.role] = option.value;
      if (["x", "y"].includes(control.role)) options[control.role + "_label"] = option.label;
    }
    else filters.set(control.field_id, { field_id: control.field_id, op: "eq", value: option.value });
    if (option.sample) options.sample = option.sample;
    for (const axis of ['x_label', 'y_label']) if (option[axis]) options[axis] = option[axis];
  }
  return { ...block, mapping, options, filters: [...filters.values()], controls: undefined };
}

export function viewRowIndices(block, evidence) {
  const filters = (block.filters || []).map(filter => {
    if (filter.op !== "eq") throw Error("视图仅支持声明的等值筛选");
    return [fieldIndex(evidence, filter.field_id), cellKey(filter.value)];
  });
  return evidence.rows.flatMap((row, i) => filters.every(([column, key]) => cellKey(row[column]) === key) ? [i] : []);
}

export function filteredEvidence(block, evidence) {
  const indices = viewRowIndices(block, evidence);
  return { ...evidence, rows: indices.map(i => evidence.rows[i]), source_row_indices: indices };
}

export function memberIndices(source, selected, target, selection, lookupTarget) {
  const matches = [{ source_field: selection.source_field, target_field: selection.target_field },
    ...(selection.additional_matches || [])];
  const left = matches.map(pair => fieldIndex(source, pair.source_field));
  const right = matches.map(pair => fieldIndex(target, pair.target_field));
  const tuple = (row, columns) => JSON.stringify(columns.map(i => cellKey(row[i])));
  const chosen = new Set(selected.map(i => tuple(source.rows[i], left)));
  const indices = target.rows.flatMap((row, i) => chosen.has(tuple(row, right)) ? [i] : []);
  if (!selection.lookup) return indices;
  const from = fieldIndex(target, selection.lookup.source_field);
  const to = fieldIndex(lookupTarget, selection.lookup.target_field);
  const identities = new Set(indices.map(i => cellKey(target.rows[i][from])));
  return lookupTarget.rows.flatMap((row, i) => identities.has(cellKey(row[to])) ? [i] : []);
}

export function timeCoordinate(cell, field, options) {
  if (cell === null) return null;
  const timestamp = /^timestamp\[(s|ms|us|ns)(?:, tz=([^\]]+))?\]$/.exec(field.native_type || "");
  const date = /^(date32|date64)\[/.exec(field.native_type || "");
  if (cell.type !== "string" || !options.timezone ||
      (timestamp ? timestamp[1] !== options.time_unit ||
        (timestamp[2] || "UTC") !== options.timezone : !date || date[1] !== options.time_unit))
    throw Error("时间轴需要匹配的时间类型、单位和时区");
  // Arrow scalar text is ISO, with a space separator. A timezone-free Arrow
  // timestamp is explicitly interpreted as UTC; sub-ms precision remains in labels.
  let text = cell.value.replace(" ", "T");
  if (timestamp && !/(Z|[+-]\d\d:\d\d)$/.test(text)) text += "Z";
  const instant = Date.parse(text);
  if (!Number.isFinite(instant)) throw Error("时间值超出可绘制范围");
  return instant;
}
