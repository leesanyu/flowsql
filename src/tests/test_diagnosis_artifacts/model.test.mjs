import assert from "node:assert/strict";
import test from "node:test";
import { formatCell, buildModel } from "../../artifacts/src/model.js";
import { selectionModelContext } from "../../artifacts/src/model.js";
import { spawnSync } from "node:child_process";
test("Apps selection carries bounded real source bindings without full verification payload", () => {
  const selection = { selection_id: "chosen", evidence_id: "saved", rows: [0] };
  const source_ref = { source_id: "source", source_revision: "revision" };
  const field = { field_id: "source.entity", name: "entity", type: "string" };
  const evidence = {
    evidence_id: "saved",
    content_sha256: "digest",
    fields: [{ field_id: "output.entity", name: "entity" }],
    integrity_header: "x".repeat(100000),
    basis: {
      source: {
        source_ref,
        description: { fields: [field], semantics: "x".repeat(100000) },
      },
      effective_workflow: {
        workflow: [
          {
            type: "filter",
            filters: [
              {
                fid: "run",
                rule: { type: "comparison", op: "eq", value: "run-a" },
              },
            ],
          },
        ],
      },
      scope: "complete",
    },
  };
  const payload = selectionModelContext(selection, evidence);
  const context = JSON.parse(payload.content[0].text);
  assert.deepEqual(context.selection, selection);
  assert.deepEqual(context.source_contexts[0].source_ref, source_ref);
  assert.deepEqual(context.source_contexts[0].source_fields, [field]);
  assert.deepEqual(context.fields, evidence.fields);
  assert.deepEqual(
    context.source_contexts[0].effective_workflow,
    evidence.basis.effective_workflow,
  );
  assert(!payload.content[0].text.includes("x".repeat(1000)));
  assert(new TextEncoder().encode(payload.content[0].text).length <= 16384);
  assert.deepEqual(
    JSON.parse(
      selectionModelContext(selection, { ...evidence, basis: {} }).content[0]
        .text,
    ).source_contexts,
    [],
  );
  assert.throws(
    () =>
      selectionModelContext(
        { ...selection, values: ["界".repeat(6000)] },
        evidence,
      ),
    /缩小选区/,
  );
});
test("associated and calculated selection keeps separate input roles and ranges", () => {
  const leaf = (id, range) => ({
    scope: "complete",
    source: {
      source_ref: { source_id: id, source_revision: "revision" },
      description: { fields: [{ field_id: "f0", name: "entity" }] },
    },
    effective_workflow: { workflow: [{ type: "filter", range }] },
  });
  const joined = {
    scope: "correlation",
    complete: true,
    field_lineage: [
      {
        field_id: "f0",
        input_result_ref: "first",
        input_field_id: "f0",
        side: "left",
      },
    ],
    correlation: {
      operation: {
        operation: "left_join",
        keys: [{ left_field_id: "f0", right_field_id: "f0" }],
      },
      inputs: [
        { result_ref: "first", basis: leaf("same", "before") },
        {
          result_ref: "second",
          basis: {
            scope: "correlation",
            field_lineage: [],
            correlation: {
              operation: { operation: "inner_join", keys: [] },
              inputs: [
                { result_ref: "third", basis: leaf("same", "after") },
                { result_ref: "fourth", basis: leaf("other", "after") },
              ],
            },
          },
        },
      ],
    },
  };
  const evidence = {
    evidence_id: "saved",
    content_sha256: "hash",
    fields: [{ field_id: "calc.ratio" }],
    basis: {
      ...joined,
      field_lineage: [
        {
          field_id: "calc.ratio",
          calculation: "ratio",
          input_field_ids: ["f0", "f1"],
        },
      ],
      calculation: {
        input_result_ref: "joined",
        input_basis: joined,
        parameters: {
          kind: "ratio",
          field_id: "f0",
          denominator_field_id: "f1",
        },
      },
    },
  };
  const context = JSON.parse(
    selectionModelContext({ selection_id: "chosen" }, evidence).content[0].text,
  );
  assert.equal(context.source_contexts.length, 3);
  assert.deepEqual(
    context.source_contexts.map((s) => s.source_ref.source_id),
    ["same", "same", "other"],
  );
  assert.deepEqual(
    context.source_contexts.map((s) => s.effective_workflow.workflow[0].range),
    ["before", "after", "after"],
  );
  assert.equal(new Set(context.source_contexts.map((s) => s.path)).size, 3);
  assert.equal(context.provenance.calculation.kind, "ratio");
  assert.equal(context.provenance.input.correlation.operation, "left_join");
  assert.equal(context.provenance.input.field_lineage[0].side, "left");
  assert.match(context.instruction, /不能直接/);
});
function renderSvg(block, evidence) {
  const child = spawnSync(
    process.execPath,
    [process.env.FLOWSQL_ARTIFACT_RENDERER],
    {
      input: JSON.stringify({ block, evidence }),
      encoding: "utf8",
      timeout: 12000,
      maxBuffer: 2097152,
    },
  );
  assert.equal(child.status, 0, child.stderr);
  return JSON.parse(child.stdout).svg;
}
const n = (value) => ({ type: "decimal", value: String(value) });
const e = {
  evidence_kind: "data",
  fields: [
    { field_id: "x", name: "类别", logical_type: "string" },
    { field_id: "y", name: "数值", logical_type: "number" },
  ],
  rows: [
    [{ type: "string", value: "A" }, n("12.345")],
    [{ type: "string", value: "B" }, null],
  ],
  basis: { scope: "complete" },
};
test("lossless decimal half-up, signed values, scale, scientific, NULL and explicit timezone", () => {
  assert.equal(
    formatCell(n("9007199254740993.125"), {
      style: "fixed",
      fraction_digits: 2,
    }),
    "9007199254740993.13",
  );
  assert.equal(
    formatCell(n("-1.005"), { style: "fixed", fraction_digits: 2 }),
    "-1.01",
  );
  assert.equal(
    formatCell(n("1.25"), {
      style: "fixed",
      fraction_digits: 1,
      scale: "kilo",
      unit: "ms",
    }),
    "1250.0 ms",
  );
  assert.equal(
    formatCell(n("123.45"), { style: "scientific", fraction_digits: 2 }),
    "1.23e2",
  );
  assert.equal(formatCell(null, {}), "NULL");
  assert.match(
    formatCell(
      { type: "string", value: "2026-11-29T00:00:00.123456789Z" },
      { style: "plain", timezone: "Asia/Shanghai" },
    ),
    /08:00:00\.123456789/,
  );
});
test("one model drives options and SVG, with NULL gaps and escaped text", () => {
  const b = {
    kind: "line",
    title: "中文 <script>alert(1)</script>",
    mapping: { x: "x", y: "y" },
    formats: { y: { style: "fixed", fraction_digits: 2 } },
  };
  const model = buildModel(b, e);
  assert.equal(model.option.series[0].data[1].value[1], null);
  assert.equal(model.option.series[0].data[0].labelText, "12.35");
  const svg = renderSvg(b, e);
  assert.match(svg, /<svg/);
  assert.match(svg, /中文/);
  assert.doesNotMatch(svg, /<script>/);
});
test("unsafe coordinates and duplicate heatmap cells fail explicitly", () => {
  const unsafe = structuredClone(e);
  unsafe.rows[0][1] = n("9007199254740993");
  assert.throws(
    () => buildModel({ kind: "bar", mapping: { x: "x", y: "y" } }, unsafe),
    /safe|安全/,
  );
  const duplicate = structuredClone(e);
  duplicate.rows.push(structuredClone(e.rows[0]));
  assert.throws(
    () =>
      buildModel(
        { kind: "heatmap", mapping: { x: "x", y: "x", value: "y" } },
        duplicate,
      ),
    /duplicate|重复/,
  );
});
const ids = [
  "category",
  "group",
  "value",
  "ratio",
  "denominator",
  "lower",
  "upper",
  "count",
  "q1",
  "median",
  "q3",
  "low",
  "high",
  "outlier",
  "id",
];
const matrix = {
  evidence_kind: "data",
  fields: ids.map((id, i) => ({
    field_id: id,
    name: id,
    logical_type: i < 2 ? "string" : "number",
  })),
  rows: [
    ["A", "组", 2, 0.4, 5, 0, 2, 2, 1, 2, 3, 0, 4, null, 0],
    ["B", "组", 3, 0.6, 5, 2, 4, 3, 1, 2, 3, 0, 4, 100, 1],
  ].map((r) =>
    r.map((v, i) =>
      v === null ? null : i < 2 ? { type: "string", value: v } : n(v),
    ),
  ),
  basis: { scope: "complete", calculation: { algorithm: "fixed fixture" } },
};
for (const [kind, mapping] of Object.entries({
  line: { x: "category", y: "value" },
  bar: { x: "category", y: "value" },
  pie: {
    category: "category",
    value: "value",
    ratio: "ratio",
    denominator: "denominator",
  },
  histogram: { lower: "lower", upper: "upper", count: "count" },
  stack: {
    x: "category",
    series: "group",
    value: "value",
    ratio: "ratio",
    denominator: "denominator",
  },
  scatter: { x: "id", y: "value", row_id: "id" },
  box: {
    group: "group",
    q1: "q1",
    median: "median",
    q3: "q3",
    lower: "low",
    upper: "high",
    outlier: "outlier",
  },
  heatmap: { x: "category", y: "group", value: "value" },
}))
  test("actual SVG " + kind, () => {
    const block = {
      kind,
      mapping,
      title: "固定数值 " + kind,
      options: { normalized: kind === "stack" },
    };
    const svg = renderSvg(block, matrix);
    assert.match(svg, /<svg/);
    assert.match(svg, /固定数值/);
    assert.doesNotMatch(svg, /NaN|undefined|Infinity/);
    assert.match(svg, /fixed fixture/);
  });
test("missing heatmap cells remain separate from zeros", () => {
  const missing = structuredClone(matrix);
  missing.rows[0][2] = null;
  missing.rows[1][2] = n(0);
  const model = buildModel(
    { kind: "heatmap", mapping: { x: "category", y: "group", value: "value" } },
    missing,
  );
  assert.equal(model.option.series[0].data.length, 1);
  assert.equal(model.option.series[0].data[0].value[2], 0);
});

test("normalized stack axis identifies the saved ratio field", () => {
  const model = buildModel(
    {
      kind: "stack",
      mapping: {
        x: "category",
        series: "group",
        value: "value",
        ratio: "ratio",
        denominator: "denominator",
      },
      options: { normalized: true },
    },
    matrix,
  );
  assert.match(model.option.yAxis.name, /ratio/);
});

test("histogram axes include both bin edges and use saved counts", () => {
  const model = buildModel(
    {
      kind: "histogram",
      mapping: { lower: "lower", upper: "upper", count: "count" },
    },
    matrix,
  );
  assert.deepEqual(model.option.series[0].encode, { x: [0, 1], y: 2 });
  assert.deepEqual(model.option.series[0].data.at(-1).value, [2, 4, 3]);
  assert.equal(model.option.series[0].label.show, false);
});

test("box SVG includes the saved five-number summary without hover", () => {
  const svg = renderSvg(
    {
      kind: "box",
      mapping: {
        group: "group",
        lower: "low",
        q1: "q1",
        median: "median",
        q3: "q3",
        upper: "high",
        outlier: "outlier",
      },
    },
    matrix,
  );
  assert.match(svg, /下须 0/);
  assert.match(svg, /Q1 1/);
  assert.match(svg, /中位数 2/);
  assert.match(svg, /Q3 3/);
  assert.match(svg, /上须 4/);
});

import { chartAppearance } from "../../artifacts/src/theme.js";
test("chart theme leaves saved values, axes, and interaction state unchanged", () => {
  const option = {
    xAxis: { name: "saved field" },
    yAxis: { type: "value" },
    dataZoom: [{ start: 25, end: 75 }],
    series: [{ type: "line", data: [{ value: 0 }, { value: null }] }],
  };
  const before = structuredClone(option);
  const dark = chartAppearance(option, true),
    light = chartAppearance(option, false);
  assert.notEqual(dark.textStyle.color, light.textStyle.color);
  assert.equal(dark.xAxis.axisLabel.color, dark.textStyle.color);
  assert.equal(dark.series[0].label.color, dark.textStyle.color);
  assert.equal(dark.series[0].data, undefined);
  assert.equal(dark.dataZoom[0].start, undefined);
  assert.deepEqual(option, before);
  assert.equal(
    chartAppearance({ series: [{ type: "pie" }] }, true).xAxis,
    undefined,
  );
});

test('task numeric x and reference lines use supplied coordinates', () => {
  const n = value => ({ type: 'float64', value: String(value) })
  const evidence = { evidence_kind: 'data', fields: ['f0', 'f1'].map(field_id => ({ field_id })),
    rows: [[n(1.5), n(3)], [n(9), n(7)]], basis: { scope: 'stage_output_before_filter' } }
  const model = buildModel({ kind: 'line', mapping: { x: 'f0', y: 'f1' }, options: {
    x_type: 'value', reference_lines: [{ axis: 'y', value: 4, label: '阈值 Threshold' }] } }, evidence)
  assert.equal(model.option.xAxis.type, 'value')
  assert.deepEqual(model.option.series[0].data.map(d => d.value), [[1.5, 3], [9, 7]])
  assert.equal(model.option.series[0].markLine.data[0].yAxis, 4)
  assert.match(renderSvg({ kind: 'line', mapping: { x: 'f0', y: 'f1' }, options: {
    x_type: 'value', reference_lines: [{ axis: 'y', value: 4, label: '阈值 Threshold' }] } }, evidence), /Threshold/)
})
test('task tree uses saved node identities counts and summaries and rejects cycles', () => {
  const s = value => value === null ? null : ({ type: 'string', value })
  const n = value => ({ type: 'int64', value: String(value) })
  const block = { kind: 'tree', mapping: { node: 'f0', parent: 'f1', label: 'f2', count: 'f3', summary: 'f4' } }
  const evidence = { evidence_kind: 'data', fields: Array.from({ length: 5 }, (_, i) => ({ field_id: 'f' + i })),
    rows: [[s('root'), null, s('根 Root'), n(20), s('x < 3')], [s('leaf'), s('root'), s('叶 Leaf'), n(7), s('mean=2')]],
    basis: { scope: 'complete' } }
  const tree = buildModel(block, evidence).option.series[0].data[0]
  assert.equal(tree.value, 20); assert.equal(tree.children[0].value, 7)
  assert.equal(tree.children[0].rowIndex, 1); assert.match(tree.children[0].name, /mean=2/)
  assert.match(renderSvg(block, evidence), /mean=2/)
  evidence.rows[0][1] = s('leaf')
  assert.throws(() => buildModel(block, evidence), /循环/)
})
