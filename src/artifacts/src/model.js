// Shared data/format contract for interactive SVG and server SVG. No statistics.
import { resolveView, viewRowIndices, timeCoordinate } from "./view.js";
const shifts = { identity: 0, milli: -3, micro: -6, kilo: 3, mega: 6 };
function decimal(text, format) {
  const match = /^(-?)(\d+)(?:\.(\d+))?(?:e([+-]?\d+))?$/i.exec(text);
  if (!match) throw Error("Invalid numeric cell");
  let digits = (match[2] + (match[3] || "")).replace(/^0+/, "") || "0";
  let exponent =
    Number(match[4] || 0) -
    (match[3] || "").length +
    shifts[format.scale || "identity"];
  if (!Number.isInteger(exponent) || Math.abs(exponent) > 1200)
    throw Error("Numeric display limit");
  const negative = match[1] && digits !== "0" ? "-" : "";
  const fixed = (coefficient, power, precision) => {
    const move = power + precision;
    let value = BigInt(coefficient);
    if (move >= 0) value *= 10n ** BigInt(move);
    else {
      const divisor = 10n ** BigInt(-move);
      const rest = value % divisor;
      value /= divisor;
      if (rest * 2n >= divisor) ++value;
    }
    const text = value.toString().padStart(precision + 1, "0");
    return precision
      ? text.slice(0, -precision) + "." + text.slice(-precision)
      : text;
  };
  if (format.style === "scientific") {
    let scientificExponent = digits === "0" ? 0 : digits.length + exponent - 1;
    const precision = format.fraction_digits ?? 6;
    let mantissa = fixed(digits, -(digits.length - 1), precision);
    if (mantissa.startsWith("10")) {
      ++scientificExponent;
      mantissa = fixed(digits, -digits.length, precision);
    }
    return negative + mantissa + "e" + scientificExponent;
  }
  if (format.style === "fixed")
    return negative + fixed(digits, exponent, format.fraction_digits ?? 2);
  let point = digits.length + exponent;
  let result =
    point <= 0
      ? "0." + "0".repeat(-point) + digits
      : point >= digits.length
        ? digits + "0".repeat(point - digits.length)
        : digits.slice(0, point) + "." + digits.slice(point);
  if (result.includes("."))
    result = result.replace(/0+$/, "").replace(/\.$/, "");
  return negative + result;
}
export function formatCell(cell, format = {}) {
  if (cell === null) return "NULL";
  let value = cell.value;
  if (["int64", "decimal", "float64"].includes(cell.type))
    value = decimal(value, format);
  else if (format.timezone) {
    const instant = new Date(value);
    if (!Number.isFinite(instant.getTime()))
      throw Error("Time mapping requires an explicit ISO instant");
    const fraction = /\.(\d+)(?:Z|[+-]\d\d:\d\d)$/.exec(value)?.[1];
    value =
      new Intl.DateTimeFormat("sv-SE", {
        timeZone: format.timezone,
        year: "numeric",
        month: "2-digit",
        day: "2-digit",
        hour: "2-digit",
        minute: "2-digit",
        second: "2-digit",
        hourCycle: "h23",
      }).format(instant) +
      (fraction ? "." + fraction : "") +
      " " +
      format.timezone;
  }
  return value + (format.unit ? " " + format.unit : "");
}
export function fieldFormat(block, field) {
  const explicit = block.formats?.[field] || { style: "plain" };
  return block.mapping?.x === field &&
    block.options?.timezone &&
    !explicit.timezone
    ? { ...explicit, timezone: block.options.timezone }
    : explicit;
}
export function compareCells(a, b) {
  if (a === null || b === null) return a === b ? 0 : a === null ? 1 : -1;
  if (
    ["int64", "decimal", "float64"].includes(a.type) &&
    ["int64", "decimal", "float64"].includes(b.type)
  ) {
    const x = decimal(a.value, {}),
      y = decimal(b.value, {});
    const negativeX = x.startsWith("-"),
      negativeY = y.startsWith("-");
    if (negativeX !== negativeY) return negativeX ? -1 : 1;
    const [xi, xf = ""] = x.replace(/^-/, "").split("."),
      [yi, yf = ""] = y.replace(/^-/, "").split(".");
    const left =
      xi.padStart(Math.max(xi.length, yi.length), "0") +
      xf.padEnd(Math.max(xf.length, yf.length), "0");
    const right =
      yi.padStart(Math.max(xi.length, yi.length), "0") +
      yf.padEnd(Math.max(xf.length, yf.length), "0");
    return (left < right ? -1 : left > right ? 1 : 0) * (negativeX ? -1 : 1);
  }
  return a.value < b.value ? -1 : a.value > b.value ? 1 : 0;
}
const escape = (v) =>
  String(v).replace(
    /[&<>"']/g,
    (c) =>
      ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" })[
        c
      ],
  );
export function buildModel(block, evidence) {
  if (evidence.evidence_kind !== "data")
    throw Error("Execution manifest is not plot data");
  block = resolveView(block);
  const rowIndices = viewRowIndices(block, evidence);
  const entries = rowIndices.map(i => [i, evidence.rows[i]]);
  if (entries.length > 10000)
    throw Error("图形超过 10,000 行预算，请保存明确范围的新证据");
  if (block.kind === "box") block = { ...block, mapping: { ...block.mapping, group: block.mapping.group || block.mapping.x } };
  const map = block.mapping,
    kind = block.kind,
    options = block.options || {};
  const column = (field) => {
    const i = evidence.fields.findIndex((f) => f.field_id === field);
    if (i < 0) throw Error("Unknown field");
    return i;
  };
  const cell = (row, role) => row[column(map[role])];
  const fmt = (field) => fieldFormat(block, field);
  const label = (c, field) => formatCell(c, fmt(field));
  const quantitative = (c, field) => {
    if (c === null) return null;
    if (!["int64", "float64", "decimal"].includes(c.type))
      throw Error("Numeric mapping type mismatch");
    const raw = decimal(c.value, {}),
      value = Number(raw);
    if (
      !Number.isFinite(value) ||
      (c.type !== "float64" && Math.abs(value) > Number.MAX_SAFE_INTEGER) ||
      (value === 0 && !/^(-?0)(\.0*)?$/.test(raw))
    )
      throw Error("Numeric coordinate exceeds safe range / 安全范围");
    return value * 10 ** shifts[fmt(field).scale || "identity"];
  };
  const q = (row, role) => quantitative(cell(row, role), map[role]);
  const text = (row, role) => label(cell(row, role), map[role]);
  const key = (row, role) => JSON.stringify(cell(row, role));
  if (kind === "tree") {
    const nodes = new Map(), roots = [];
    entries.forEach(([rowIndex, row]) => {
      const id = key(row, "node");
      if (nodes.has(id) || cell(row, "node") === null) throw Error("树节点身份重复或为空");
      const count = q(row, "count");
      if (count === null || count < 0) throw Error("树节点计数无效");
      nodes.set(id, { name: text(row, "label") + " · " + text(row, "count") +
        (map.summary ? " · " + text(row, "summary") : ""), value: count, rowIndex, children: [] });
    });
    entries.forEach(([, row]) => {
      const node = nodes.get(key(row, "node"));
      if (cell(row, "parent") === null) roots.push(node);
      else {
        const parent = nodes.get(key(row, "parent"));
        if (!parent || parent === node) throw Error("树父节点无效");
        parent.children.push(node);
      }
    });
    const visited = new Set();
    const visit = (node, depth) => {
      if (depth > 128 || visited.has(node)) throw Error("树结构循环或超过深度预算");
      visited.add(node); node.children.forEach(child => visit(child, depth + 1));
    };
    roots.forEach(root => visit(root, 0));
    if (visited.size !== nodes.size) throw Error("树结构含循环");
    return { option: { animation: false, textStyle: { fontFamily: "Noto Sans CJK SC, sans-serif" },
      title: { text: block.title || "" }, series: [{ type: "tree", data: roots, roam: true,
        expandAndCollapse: true, initialTreeDepth: -1, label: { position: "right" },
        leaves: { label: { position: "right" } }, left: 50, right: 230, top: 55, bottom: 30 }] },
      projections: [], categories: [], note: `保存范围：${evidence.basis.scope}；${nodes.size} 个节点，计数与说明来自计算方。` };
  }
  const categoryRole =
    kind === "pie" ? "category" : kind === "box" ? "group" : "x";
  const categories = [],
    categoryKeys = new Map(),
    yCategories = [],
    yKeys = new Map();
  const category = (row, role, keys, labels) => {
    const k = key(row, role);
    if (!keys.has(k)) {
      keys.set(k, labels.length);
      labels.push(text(row, role));
    }
    return keys.get(k);
  };
  const group = new Map(),
    series = [],
    projections = [];
  const ensureSeries = (row) => {
    const id = map.series ? key(row, "series") : "";
    if (!group.has(id)) {
      const s = {
        name: map.series ? text(row, "series") : "数据",
        data: [],
        type: kind === "line" ? "line" : kind === "scatter" ? "scatter" : "bar",
        connectNulls: false,
        symbolSize: 10,
        label: { show: kind !== "scatter", formatter: (p) => p.data.labelText },
      };
      group.set(id, s);
      series.push(s);
    }
    return group.get(id);
  };
  const coordinates = new Set(),
    boxes = new Set();
  for (const [rowIndex, row] of entries) {
    let point, s, labelText;
    const duplicate = (k) => {
      if (coordinates.has(k)) throw Error("duplicate / 重复坐标，不能隐式合并");
      coordinates.add(k);
    };
    if (kind === "pie") {
      if (!series.length)
        series.push({
          type: "pie",
          radius: ["0%", "65%"],
          stillShowZeroSum: false,
          data: [],
          label: { formatter: (p) => p.data.labelText },
        });
      duplicate(key(row, "category"));
      const value = q(row, "value");
      if (value !== null && value < 0)
        throw Error("Pie values must be nonnegative");
      point = {
        name: text(row, "category"),
        value,
        rowIndex,
        labelText: map.ratio ? text(row, "ratio") : text(row, "value"),
      };
      series[0].data.push(point);
      continue;
    }
    if (kind === "histogram") {
      const lo = q(row, "lower"),
        hi = q(row, "upper"),
        count = q(row, "count");
      if (lo === null || hi === null || lo >= hi || count < 0)
        throw Error("Invalid histogram bin");
      duplicate(JSON.stringify([lo, hi, map.series ? key(row, "series") : ""]));
      s = ensureSeries(row);
      s.type = "custom";
      s.encode = { x: [0, 1], y: 2 };
      s.label.show = false;
      s.renderItem = (params, api) => {
        const low = api.coord([api.value(0), 0]),
          high = api.coord([api.value(1), api.value(2)]);
        return {
          type: "group",
          children: [
            {
              type: "rect",
              shape: {
                x: low[0] + 1,
                y: high[1],
                width: Math.max(0, high[0] - low[0] - 2),
                height: low[1] - high[1],
              },
              style: { fill: api.visual("color") },
            },
            {
              type: "text",
              style: {
                x: (low[0] + high[0]) / 2,
                y: high[1] - 7,
                text: s.data[params.dataIndex].labelText,
                align: "center",
                verticalAlign: "bottom",
                fill: option.textStyle.color || "#18334c",
                fontSize: 12,
              },
            },
          ],
        };
      };
      point = {
        value: [lo, hi, count],
        rowIndex,
        labelText: text(row, "count"),
      };
      s.data.push(point);
      projections.push({
        rowIndex,
        value: [(lo + hi) / 2, count / 2],
        seriesIndex: series.indexOf(s),
      });
      continue;
    }
    if (kind === "box") {
      if (!series.length)
        series.push(
          {
            type: "boxplot",
            name: "箱线",
            data: [],
            label: { show: true, formatter: (p) => p.data.labelText },
          },
          {
            type: "scatter",
            name: "离群点",
            data: [],
            symbolSize: 9,
            label: { show: true, formatter: (p) => p.data.labelText },
          },
          {
            type: "scatter",
            name: "箱线",
            data: [],
            symbolSize: 1,
            label: {
              show: true,
              position: "right",
              formatter: (p) => p.data.labelText,
            },
          },
        );
      const cat = category(row, "group", categoryKeys, categories),
        values = ["lower", "q1", "median", "q3", "upper"].map((r) => q(row, r));
      if (!boxes.has(cat) && values.some((v) => v !== null)) {
        boxes.add(cat);
        series[0].data.push({
          value: values,
          rowIndex,
          selectable: !map.row_id || cell(row, "row_id") !== null,
          labelText: ["lower", "q1", "median", "q3", "upper"]
            .map((r) => text(row, r))
            .join(" / "),
        });
        series[2].data.push({
          value: [cat, values[2]],
          rowIndex,
          selectable: !map.row_id || cell(row, "row_id") !== null,
          labelText: [
            ["下须", "lower"],
            ["Q1", "q1"],
            ["中位数", "median"],
            ["Q3", "q3"],
            ["上须", "upper"],
          ]
            .map(([name, role]) => name + " " + text(row, role))
            .join(" · "),
        });
      }
      if (map.outlier && cell(row, "outlier") !== null) {
        series[1].data.push({
          value: [cat, q(row, "outlier")],
          rowIndex,
          labelText: text(row, "outlier"),
        });
        projections.push({ rowIndex, value: [cat, q(row, "outlier")], seriesIndex: 1 });
      } else if (values[2] !== null && (!map.row_id || cell(row, "row_id") !== null)) {
        projections.push({ rowIndex, value: [cat, values[2]], seriesIndex: 0 });
      }
      continue;
    }
    if (kind === "heatmap") {
      if (!series.length)
        series.push({
          type: "heatmap",
          name: "数值",
          data: [],
          label: { show: true, formatter: (p) => p.data.labelText },
        });
      duplicate(key(row, "x") + "|" + key(row, "y"));
      const x = category(row, "x", categoryKeys, categories),
        y = category(row, "y", yKeys, yCategories);
      point = {
        value: [x, y, q(row, "value")],
        rowIndex,
        labelText: text(row, "value"),
      };
      if (point.value[2] === null) continue;
      series[0].data.push(point);
      projections.push({ rowIndex, value: [x, y], seriesIndex: 0 });
      continue;
    }
    s = ensureSeries(row);
    const x = options.x_type === "time"
      ? timeCoordinate(cell(row, "x"), evidence.fields[column(map.x)], options)
      : (kind === "scatter" || (kind === "line" && options.x_type === "value"))
        ? q(row, "x")
        : category(row, categoryRole, categoryKeys, categories);
    const role = kind === "stack" ? "value" : kind === "box" ? "median" : "y",
      normalized = kind === "stack" && options.normalized;
    const y = q(row, normalized ? "ratio" : role);
    if (kind !== "scatter")
      duplicate(JSON.stringify([kind === "line" && map.order ? q(row, "order") : x,
        map.series ? key(row, "series") : ""]));
    if (kind === "stack") s.stack = "saved-geometry";
    point = {
      value:
        options.orientation === "horizontal" && kind === "bar"
          ? [y, x]
          : [x, y],
      rowIndex,
      order: kind === "line" && map.order ? q(row, "order") : undefined,
      labelText:
        kind === "scatter"
          ? text(row, "x") + ", " + text(row, "y")
          : text(row, normalized ? "ratio" : role),
    };
    if (kind === "scatter" && (x === null || y === null)) continue;
    s.data.push(point);
    projections.push({
      rowIndex,
      value: point.value,
      seriesIndex: series.indexOf(s),
    });
  }
  if (kind === "line") for (const item of series) {
    if (map.order) {
      if (item.data.some(point => point.order === null)) throw Error("曲线顺序不能为空");
      item.data.sort((a, b) => a.order - b.order);
    }
    item.smooth = false;
    if (options.line_step) item.step = options.line_step;
  }
  const fieldTitle = (role) =>
    map[role]
      ? (evidence.fields[column(map[role])].name || map[role]) +
        (fmt(map[role]).unit !== undefined
          ? " (" + fmt(map[role]).unit + ")"
          : "（单位未知）")
      : "";
  const option = {
    animation: false,
    textStyle: { fontFamily: "Noto Sans CJK SC, sans-serif" },
    title: {
      text: block.title || "",
      textStyle: { fontSize: 17 },
      left: 16,
      top: 8,
    },
    grid: { left: 85, right: 65, top: 80, bottom: 145 },
    legend: { top: 36 },
    tooltip: {
      trigger: "item",
      renderMode: "html",
      formatter: (p) => {
        const data = p.data;
        if (data?.rowIndex === undefined) return "";
        const row = evidence.rows[data.rowIndex];
        return evidence.fields
          .map(
            (f, i) =>
              escape(f.name || f.field_id) +
              ": " +
              escape(label(row[i], f.field_id)),
          )
          .join("<br>");
      },
    },
    series,
  };
  if (kind !== "pie") {
    option.xAxis = {
      type: options.x_type === "time" ? "time" :
        kind === "scatter" || kind === "histogram" || options.x_type === "value" ? "value" : "category",
      data: categories,
      name: fieldTitle(
        kind === "box" ? "group" : kind === "histogram" ? "lower" : "x",
      ),
      nameLocation: "middle",
      nameGap: 35,
    };
    if (options.x_type === "time") {
      const clock = new Intl.DateTimeFormat("sv-SE", { timeZone: options.timezone,
        year: "numeric", month: "2-digit", day: "2-digit", hour: "2-digit", minute: "2-digit",
        second: "2-digit", hourCycle: "h23" });
      option.xAxis.axisLabel = { hideOverlap: true, formatter: value => clock.format(value).replace(" ", "\n") };
    }
    option.yAxis = {
      type: kind === "heatmap" ? "category" : "value",
      data: yCategories,
      name: fieldTitle(
        kind === "heatmap"
          ? "y"
          : kind === "histogram"
            ? "count"
            : kind === "stack"
              ? options.normalized
                ? "ratio"
                : "value"
              : kind === "box"
                ? "median"
                : "y",
      ),
      nameGap: 35,
    };
    if (options.orientation === "horizontal" && kind === "bar")
      [option.xAxis, option.yAxis] = [option.yAxis, option.xAxis];
    if (["line", "scatter", "stack"].includes(kind))
      option.dataZoom = [
        { type: "inside", xAxisIndex: 0 },
        { type: "slider", xAxisIndex: 0, bottom: 75 },
      ];
    if (kind === "scatter")
      option.dataZoom.push({ type: "inside", yAxisIndex: 0 });
  }
  if (kind === "heatmap") {
    const values =
      series[0]?.data.map((v) => v.value[2]).filter((v) => v !== null) || [];
    const signed = values.some(value => value < 0);
    const magnitude = Math.max(0, ...values.map(Math.abs));
    option.visualMap = {
      min: options.color_min ?? (signed ? -magnitude : values.length ? Math.min(...values) : 0),
      max: options.color_max ?? (signed ? magnitude : values.length ? Math.max(...values) : 1),
      calculable: true,
      orient: "vertical",
      right: 0,
      top: 95,
      inRange: { color: (options.color_min ?? Math.min(0, ...values)) < 0
        ? ["#2166ac", "#f7f7f7", "#b2182b"] : ["#e9f5ff", "#1763a6"] },
    };
  }
  if (option.xAxis && options.x_label) option.xAxis.name = options.x_label;
  if (option.xAxis && options.x_type === "time") option.xAxis.name += " (" + options.timezone + ")";
  if (option.yAxis && options.y_label) option.yAxis.name = options.y_label;
  for (const axis of ["x", "y"]) if (option[axis + "Axis"]) {
    for (const bound of ["min", "max"]) if (options[axis + "_" + bound] !== undefined)
      option[axis + "Axis"][bound] = options[axis + "_" + bound];
  }
  if (options.reference_lines?.length && series.length) series[0].markLine = {
    silent: true, symbol: "none", data: options.reference_lines.map(line => {
      if (line.diagonal) {
        const values = projections.flatMap(point => point.value).filter(value => value !== null);
        const low = values.length ? Math.min(...values) : 0, high = values.length ? Math.max(...values) : 1;
        return [{ coord: [low, low], name: line.label, label: { formatter: line.label } }, { coord: [high, high] }];
      }
      return { [line.axis === "x" ? "xAxis" : "yAxis"]: line.value, name: line.label || String(line.value),
        label: { formatter: line.label || String(line.value), position: "insideEndTop" } };
    }) };
  const nullCount = entries.filter(([, row]) =>
    Object.values(map).some((f) => row[column(f)] === null),
  ).length;
  const note =
    `保存范围：${evidence.basis.scope}；${entries.length} 行；包含 NULL 的行 ${nullCount}。绘图位置使用近似数值，标签/数据保留精确值。` +
    (options.sample ? ` 展示${options.sample.displayed}/${options.sample.total}；${options.sample.method}。` : "") +
    (options.timezone ? " 时区：" + options.timezone : "") +
    (evidence.basis.calculation
      ? " 计算：" + evidence.basis.calculation.algorithm
      : "") +
    (kind === "pie" && !entries.some(([, r]) => q(r, "value") > 0)
      ? " 总量为零或无有效值，无可用占比。"
      : "");
  option.graphic = [
    {
      type: "text",
      left: 16,
      bottom: 4,
      style: {
        text: note,
        width: 900,
        overflow: "break",
        lineHeight: 16,
        fontSize: 11,
        fill: "#50687d",
      },
    },
  ];
  return { option, projections, note, categories };
}
export function selectionPrompt(selection) {
  return (
    `请继续调查这个已保存选区：selection_id=${selection.selection_id}。` +
    "请先通过 get_selection 读取选区，核对报告修订、上下文和来源权限。" +
    "从 get_evidence 的保存依据和 describe_source 绑定原始字段，" +
    "通过 query 按选中实体与运行身份或精确范围重新验证；无法映射时说明缺口，不扩大查询范围。" +
    "验证候选解释，保留证据、反证和缺口，复用已有表图并保存简短更新报告。"
  );
}
export function evidenceProvenance(basis, path = "result", resultRef) {
  const node = {
    path,
    result_ref: resultRef,
    scope: basis.scope,
    field_lineage: basis.field_lineage || [],
  };
  if (basis.calculation?.input_basis) {
    node.calculation = basis.calculation.parameters;
    node.input = evidenceProvenance(
      basis.calculation.input_basis,
      path + "/input",
      basis.calculation.input_result_ref,
    );
  } else if (basis.correlation) {
    node.correlation = basis.correlation.operation;
    node.inputs = basis.correlation.inputs.map((input, i) =>
      evidenceProvenance(
        input.basis,
        path + (i === 0 ? "/left" : "/right"),
        input.result_ref,
      ),
    );
  } else if (basis.source) {
    node.source_ref = basis.source.source_ref;
    node.source_fields = basis.source.description.fields || [];
    node.effective_workflow = basis.effective_workflow;
  }
  return node;
}
export function provenanceSummary(basis) {
  const lines = [];
  const visit = (node) => {
    if (node.calculation) {
      lines.push(
        `计算：${node.calculation.kind} · 输入 ${node.input.result_ref}`,
      );
      visit(node.input);
    } else if (node.correlation) {
      const labels = {
        inner_join: "内连接",
        left_join: "左连接",
        compare: "两侧完整比较",
      };
      lines.push(`关联：${labels[node.correlation.operation]}`);
      lines.push(
        "关联键：" +
          node.correlation.keys
            .map((k) => `${k.left_field_id} = ${k.right_field_id}`)
            .join("，"),
      );
      node.inputs.forEach((input, i) => {
        lines.push(`输入 ${i + 1}：${input.result_ref} · 范围 ${input.scope}`);
        visit(input);
      });
    } else if (node.source_ref) {
      lines.push(
        `来源：${node.source_ref.source_id} · 修订 ${node.source_ref.source_revision}`,
      );
    }
    for (const field of node.field_lineage) {
      lines.push(
        field.calculation
          ? `${field.field_id}：计算 ${field.calculation}（${(field.input_field_ids || []).join(", ")}）`
          : `${field.field_id} ← ${field.side ? field.side + " · " : ""}${field.input_result_ref} / ${field.input_field_id}`,
      );
    }
  };
  visit(evidenceProvenance(basis));
  return lines;
}
export function selectionModelContext(selection, evidence) {
  const provenance = evidenceProvenance(evidence.basis);
  const sourceContexts = [];
  const collect = (node) => {
    if (node.input) collect(node.input);
    else if (node.inputs) node.inputs.forEach(collect);
    else if (node.source_ref) sourceContexts.push(node);
  };
  collect(provenance);
  const instruction = sourceContexts.length
    ? `请继续调查已保存选区 selection_id=${selection.selection_id}。` +
      "先 get_selection 核对宿主上下文中的同一选区及修订。source_contexts 是页面从该证据读取的有限来源与字段绑定，" +
      "不包含完整来源语义或校验载荷；不要猜测缺失单位和计算语义。" +
      "provenance 记录各输入角色、关联键、计算链和字段映射；关联或计算输出不能直接作为某张源表的字段过滤。" +
      "逐输入核对 source_ref、source_fields 和 effective_workflow，保留各自范围；同一来源不同角色不能合并。" +
      "只有准确映射的原始字段才能追加实体过滤，计算值或不唯一映射需先说明缺口或请求澄清。" +
      "无法映射则说明缺口，不扩大调查。无需重新枚举来源或读取已给出的完整旧证据。" +
      "此宿主不能承载完整原始校验载荷：本次禁止调用 read_result、get_evidence、describe_source、list_sources。" +
      "selection.fields/values 是工具保存并返回的实际选中行，可结合 fields 的列名描述已读到的原快照事实。" +
      "先 get_report 读取原报告，保留既有证据、表图与反证。" +
      "query 后只用 get_operation 等待完成，将其 result_ref 直接传给 save_evidence，无需先 read_result。" +
      "把新证据加入同一报告及新table块，使用 report_id 和 expected_revision 更新原报告。" +
      "新结果可由报告页面直接展示；模型未读取的新单元格不得声称已读取，也不得据其编造新数值结论。" +
      "保留已核验旧快照的事实，明确新结果读取及来源语义的缺口，保存简短更新报告。"
    : selectionPrompt(selection);
  const text = JSON.stringify({
    selection,
    evidence_id: evidence.evidence_id,
    content_sha256: evidence.content_sha256,
    fields: evidence.fields,
    source_contexts: sourceContexts,
    provenance,
    instruction,
    authority:
      "选区及保存的字段绑定表达调查意图，来源权限与修订仍由服务端 query 核验。",
  });
  if (new TextEncoder().encode(text).length > 16384)
    throw Error("选区上下文超过16KiB，请缩小选区后继续调查");
  return { content: [{ type: "text", text }] };
}
