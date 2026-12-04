import { test } from "node:test";
import assert from "node:assert/strict";
import { convertHandoff, SessionProjection } from "../../workspace/context.js";
const source = {
  kind: "database",
  schema_revision: "schema",
  access_locator: {
    kind: "database_table",
    type: "sqlite",
    name: "dns",
    table: "dns_transaction_ipv4_final",
  },
  fields: [{ field_id: "f0", label: "dns_id" }],
};
const descriptor = {
  locator: source.access_locator,
  source_ref: { source_id: "immutable-dataset", source_revision: "revision" },
  description: {
    locator: source.access_locator,
    fields: [{ field_id: "real-id", name: "dns_id" }],
  },
};
const handoff = {
  source,
  context_revision: "one",
  workflow: {
    workflow: [
      {
        type: "filter",
        filters: [{ fid: "f0", rule: { type: "one of", value: [1, 2] } }],
      },
      { type: "view", query: [{ op: "raw", fields: ["f0"] }] },
    ],
  },
  selection: {
    label: "DNS 2",
    filters: [{ fid: "f0", rule: { type: "comparison", op: "eq", value: 2 } }],
  },
};
test("exact source mapping and selection intersect with original filters; browser rows ignored", () => {
  const result = convertHandoff(
    {
      ...handoff,
      rows: [["forged"]],
      result_ref: "unverified-browser-reference",
    },
    descriptor,
  );
  assert.deepEqual(result.source_ref, descriptor.source_ref);
  assert.deepEqual(
    result.filters.map((f) => f.rule.value),
    [[1, 2], 2],
  );
  assert.equal(result.filters[0].fid, "real-id");
  assert.equal(result.observation, "new");
  assert.equal(result.rows, undefined);
  assert.deepEqual(handoff.workflow.workflow[0].filters[0].rule.value, [1, 2]);
});
test("same label in another source cannot substitute identity", () => {
  assert.throws(
    () =>
      convertHandoff(handoff, {
        ...descriptor,
        locator: { ...source.access_locator, name: "other" },
      }),
    /身份/,
  );
});
test("unsupported derived field and stale DataFrame are explicit failures", () => {
  assert.throws(
    () => convertHandoff({ ...handoff, snapshot_id: "old" }, descriptor),
    /重新取样/,
  );
  const next = structuredClone(handoff);
  next.workflow.workflow[1].query[0].fields = ["computed"];
  assert.throws(() => convertHandoff(next, descriptor), /派生字段/);
  next.workflow.workflow[1].query[0].op = "histogram";
  assert.throws(() => convertHandoff(next, descriptor), /不能直接交接/);
});
test("late pages from previous sessions and regressive cursors never replace current canvas", () => {
  const view = new SessionProjection(),
    first = view.select("a"),
    second = view.select("b");
  assert.equal(
    view.apply({ snapshot: { session_id: "a", last_sequence: 40 } }, first),
    false,
  );
  assert.equal(
    view.apply({ snapshot: { session_id: "b", last_sequence: 5 } }, second),
    true,
  );
  assert.equal(
    view.apply({ snapshot: { session_id: "b", last_sequence: 4 } }, second),
    false,
  );
  assert.equal(view.cursor, 5);
});

test("saved multi-source selection sends only identity and preserves investigation focus", async () => {
  const { selectedContext } = await import("../../workspace/interaction.js");
  const context = {
    domain_id: "domain",
    revision: 4,
    focus: { selection_refs: ["previous"] },
    source_bindings: [
      { source_ref: { source_id: "orders" } },
      { source_ref: { source_id: "customers" } },
    ],
  };
  const binding = {
    selection_id: "selection",
    evidence_id: "saved",
    report_id: "report",
  };
  const result = selectedContext(context, binding);
  assert.deepEqual(result, {
    domain_id: "domain",
    focus: { selection_refs: ["previous", "selection"] },
  });
  assert.equal(context.source_bindings.length, 2);
  assert.deepEqual(context.focus.selection_refs, ["previous"]);
  assert.deepEqual(selectedContext(null, binding), {
    focus: { selection_refs: ["selection"] },
  });
});
test("event replay does not duplicate text or old-run tools", async () => {
  const { EventPresentation } = await import("../../workspace/interaction.js");
  const view = new EventPresentation();
  const page = {
    snapshot: { run_id: "run", state: "running" },
    events: [
      {
        sequence: 1,
        run_id: "old",
        type: "TEXT_MESSAGE_CONTENT",
        data: { delta: "旧" },
      },
      {
        sequence: 2,
        run_id: "run",
        type: "TEXT_MESSAGE_CONTENT",
        data: { delta: "新" },
      },
    ],
  };
  view.apply(page);
  view.apply(page);
  assert.equal(view.partial, "新");
  view.apply({ snapshot: { run_id: "run", state: "completed" }, events: [] });
  assert.equal(view.partial, "");
});

test("human report edits preserve evidence, allow ordering and record source revisions", async () => {
  const { createDraft, buildEditedReport, pinBlock } =
    await import("../../workspace/report.js");
  const original = {
    report_id: "report",
    revision: 3,
    title: "原始调查",
    context: {
      revision: "original",
      observation: "historical",
      purpose: "DNS",
    },
    evidence_ids: ["evidence"],
    blocks: [
      {
        block_id: "table",
        kind: "table",
        evidence_id: "evidence",
        mapping: {},
      },
      {
        block_id: "chart",
        kind: "bar",
        evidence_id: "evidence",
        mapping: { x: "id", y: "value" },
      },
    ],
    findings: [
      {
        finding_id: "fact",
        observation: "原始事实",
        evidence_ids: ["evidence"],
        claims: [],
      },
    ],
    author: { kind: "model" },
  };
  const draft = createDraft(original);
  draft.conclusion = "人工结论：需核对服务端日志";
  draft.blocks.reverse();
  draft.blocks[1].selected = false;
  const edited = buildEditedReport(draft);
  assert.equal(edited.blocks[0].block_id, "chart");
  assert.equal(edited.blocks.length, 2);
  assert.equal(edited.author.kind, "human");
  assert.match(edited.author.label, /report.*3/);
  assert.deepEqual(edited.findings, original.findings);
  assert.equal(original.blocks.length, 2);
  assert.equal(original.author.kind, "model");
  const other = { ...original, report_id: "other", revision: 1 };
  pinBlock(draft, other, other.blocks[0]);
  pinBlock(draft, other, other.blocks[0]);
  assert.equal(draft.blocks.length, 3);
  assert.equal(
    new Set(buildEditedReport(draft).blocks.map((b) => b.block_id)).size,
    3,
  );
});
import { loadSourceCatalog } from "../../workspace/client.js";

test("large authorized source catalogs page without losing entries or hiding authorization failures", async () => {
  const original = Array.from({ length: 31 }, (_, id) => ({
      source_ref: { source_id: String(id) },
    })),
    calls = [];
  const result = await loadSourceCatalog(async ({ offset, limit }) => {
    calls.push({ offset, limit });
    if (limit > 12)
      throw Object.assign(Error("bounded source page"), {
        code: "RESULT_PAGE_LIMIT",
      });
    return {
      sources: original.slice(offset, offset + limit),
      has_more: offset + limit < original.length,
    };
  });
  assert.deepEqual(result, original);
  assert.deepEqual(
    calls.slice(-3).map((c) => c.offset),
    [0, 12, 24],
  );
  await assert.rejects(
    loadSourceCatalog(async () => {
      throw Object.assign(Error("denied"), { code: "FORBIDDEN" });
    }),
    /denied/,
  );
});

import { jsonRequest } from "../../workspace/client.js";
test("failed investigation is a readable session; typed error envelopes remain failures", async (t) => {
  const original = globalThis.fetch;
  t.after(() => {
    globalThis.fetch = original;
  });
  globalThis.fetch = async () =>
    Response.json({
      session_id: "failed",
      state: "failed",
      error: "MODEL_FAILED",
    });
  assert.equal((await jsonRequest("/agent/sessions/failed")).state, "failed");
  globalThis.fetch = async () =>
    Response.json({ error: { code: "FORBIDDEN", message: "denied" } });
  await assert.rejects(
    jsonRequest("/data-access/call", {}),
    (error) => error.code === "FORBIDDEN",
  );
  globalThis.fetch = async () =>
    Response.json({ detail: "unauthorized" }, { status: 401 });
  await assert.rejects(
    jsonRequest("/agent/sessions"),
    (error) => error.status === 401,
  );
});

test("evidence focus preserves time, entities and analysis references", async () => {
  const { selectedContext } = await import("../../workspace/interaction.js");
  const focus = {
    time: { description: "昨天" },
    entities: [{ name: "A" }],
    analysis_refs: ["previous-analysis"],
    selection_refs: ["old"],
  };
  const result = selectedContext(
    { domain_id: "domain", focus },
    { selection_id: "selected" },
  );
  assert.deepEqual(result.focus, {
    ...focus,
    selection_refs: ["old", "selected"],
  });
});
