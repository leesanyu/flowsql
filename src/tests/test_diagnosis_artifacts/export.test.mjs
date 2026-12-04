import assert from "node:assert/strict";
import test from "node:test";
import { spawnSync } from "node:child_process";
import { readFile, writeFile, mkdir, readdir } from "node:fs/promises";
import { homedir } from "node:os";
import path from "node:path";
import { fileURLToPath, pathToFileURL } from "node:url";
import {
  unzipSync,
  strFromU8,
} from "../../artifacts/node_modules/fflate/esm/index.mjs";
import { openBrowser } from "../test_visualization/browser_support.mjs";

const root = path.resolve(fileURLToPath(new URL("../../..", import.meta.url)));
const evidencePath = path.join(
  root,
  "evidence/diagnosis-artifacts/t3/renderer",
  process.env.FLOWSQL_TEST_RUN_ID || "direct",
);
await mkdir(evidencePath, { recursive: true });
const n = (value) => ({ type: "decimal", value: String(value) });
const saved = {
  evidence_id: "trusted",
  evidence_kind: "data",
  content_sha256: "immutable-digest",
  total_rows: 125,
  fields: [
    { field_id: "id", name: "精确编号", logical_type: "number" },
    { field_id: "value", name: "测量数值", logical_type: "number" },
    { field_id: "note", name: "文字", logical_type: "string" },
  ],
  rows: Array.from({ length: 125 }, (_, i) => [
    n(9007199254740993n + BigInt(i)),
    i === 1 ? null : n(`${i}.125`),
    { type: "string", value: i === 0 ? "多行\n竖线 | <tag>" : `行 ${i}` },
  ]),
  basis: {
    scope: "correlation",
    complete: true,
    field_lineage: [
      {
        field_id: "id",
        input_result_ref: "left-result",
        input_field_id: "f0",
        side: "left",
      },
    ],
    correlation: {
      operation: {
        operation: "left_join",
        keys: [{ left_field_id: "f0", right_field_id: "f1" }],
      },
      inputs: [
        {
          result_ref: "left-result",
          basis: {
            scope: "complete",
            source: {
              source_ref: {
                source_id: "orders",
                source_revision: "orders-revision",
              },
              description: { meaning: "保存时口径", fields: [] },
            },
          },
        },
        {
          result_ref: "right-result",
          basis: {
            scope: "complete",
            source: {
              source_ref: {
                source_id: "customers",
                source_revision: "customers-revision",
              },
              description: { fields: [] },
            },
          },
        },
      ],
    },
  },
};
saved.integrity_header = JSON.stringify({
  basis: saved.basis,
  fields: saved.fields,
});
const report = {
  report_id: "report",
  revision: 1,
  title: '中文离线报告 <img src="https://invalid.example/remote">',
  saved_at_ms: 1,
  context: {
    revision: "context",
    purpose: "检查离线完整性",
    observation: "historical",
  },
  author: { kind: "human", label: "人工编辑" },
  evidence_ids: ["trusted"],
  blocks: [
    {
      block_id: "long-table",
      kind: "table",
      evidence_id: "trusted",
      mapping: {},
      formats: { value: { style: "fixed", fraction_digits: 2, unit: "μm" } },
    },
    {
      block_id: "text",
      kind: "text",
      text: '<script>throw Error("injected")</script> ![remote](https://invalid.example/image)',
      evidence_ids: ["trusted"],
    },
  ],
  findings: [
    {
      finding_id: "claim",
      observation: "结论与证据保持一致",
      explanation: "人工解释",
      candidate_causes: ["候选解释仍需验证"],
      counter_evidence: "反证：存在正常响应",
      gaps: "缺口：缺少服务端证据",
      recommendation: "下一步：核验双向采集",
      evidence_ids: ["trusted"],
      claims: [
        {
          evidence_id: "trusted",
          row: 0,
          field_id: "id",
          value: saved.rows[0][0],
        },
      ],
    },
  ],
};
const input = { report, evidence: [saved], format: "markdown" };
function run(value) {
  const result = spawnSync(
    process.execPath,
    [process.env.FLOWSQL_ARTIFACT_EXPORTER],
    {
      input: JSON.stringify(value),
      encoding: "utf8",
      timeout: 65000,
      maxBuffer: 48 * 1024 * 1024,
    },
  );
  assert.equal(result.status, 0, result.stdout + result.stderr);
  return Buffer.from(JSON.parse(result.stdout).data_base64, "base64");
}
test("shared document preserves full rows, exact formats, claims and escaped text", () => {
  const files = unzipSync(run(input));
  const document = {
    markdown: strFromU8(files["report.md"]),
    html: strFromU8(files["report.html"]),
  };
  assert.match(document.markdown, /9007199254740993/);
  assert.match(document.markdown, /9007199254741117/);
  assert.match(document.markdown, /124\.13 μm/);
  assert.match(document.markdown, /NULL/);
  for (const text of [
    "候选解释仍需验证",
    "反证：存在正常响应",
    "缺口：缺少服务端证据",
    "下一步：核验双向采集",
  ]) {
    assert(document.markdown.includes(text));
    assert(document.html.includes(text));
  }
  assert.match(document.html, /保存时口径/);
  assert.match(document.markdown, /关联：左连接/);
  assert.match(document.html, /关联：左连接/);
  assert.match(document.html, /关联键：f0 = f1/);
  assert.match(document.html, /输入 2：right-result/);
  assert.equal((document.html.match(/保存时口径/g) || []).length, 1);
  assert.doesNotMatch(document.html, /<script|<img src="https:/);
  assert.equal((document.html.match(/data-row=/g) || []).length, 125);
  const huge = structuredClone(input);
  huge.evidence[0].rows = Array(125001).fill(saved.rows[0]);
  const failed = spawnSync(
    process.execPath,
    [process.env.FLOWSQL_ARTIFACT_EXPORTER],
    {
      input: JSON.stringify(huge),
      encoding: "utf8",
      timeout: 65000,
      maxBuffer: 2097152,
    },
  );
  assert.equal(failed.status, 1, failed.stderr);
  assert.equal(JSON.parse(failed.stdout).error.code, "EXPORT_LIMIT");
});
test("actual Markdown ZIP opens offline with complete typed attachments", async () => {
  const zip = run(input),
    files = unzipSync(zip);
  assert.deepEqual(JSON.parse(strFromU8(files["evidence/0.json"])), saved);
  assert.deepEqual(JSON.parse(strFromU8(files["report.json"])), report);
  assert(files["report.md"] && files["report.html"]);
  for (const [name, content] of Object.entries(files)) {
    const target = path.join(evidencePath, "markdown", name);
    await mkdir(path.dirname(target), { recursive: true });
    await writeFile(target, content);
  }
  await writeFile(path.join(evidencePath, "report.zip"), zip);
  const md = strFromU8(files["report.md"]);
  const rendered = spawnSync(
    "python3",
    [
      "-c",
      "import markdown,sys; print(markdown.markdown(sys.stdin.read(), extensions=['tables']))",
    ],
    { input: md, encoding: "utf8" },
  );
  assert.equal(rendered.status, 0, rendered.stderr);
  assert.equal((rendered.stdout.match(/<tr>/g) || []).length, 126);
  const viewer = path.join(evidencePath, "markdown/viewer.html");
  await writeFile(
    viewer,
    "<!doctype html><meta charset=\"utf-8\"><meta http-equiv=\"Content-Security-Policy\" content=\"default-src 'none'; img-src 'self'; style-src 'unsafe-inline'\">" +
      rendered.stdout,
  );
  const browser = await openBrowser("");
  try {
    await browser.send("Network.emulateNetworkConditions", {
      offline: true,
      latency: 0,
      downloadThroughput: 0,
      uploadThroughput: 0,
    });
    await browser.send("Page.navigate", { url: pathToFileURL(viewer).href });
    await browser.wait(
      () =>
        browser.evaluate("document.querySelectorAll('tbody tr').length===125"),
      "offline Markdown table",
    );
    assert.match(
      await browser.evaluate("document.body.innerText"),
      /9007199254741117/,
    );
    assert.equal(
      await browser.evaluate(
        "document.querySelector('tbody tr td:last-child').innerText",
      ),
      "多行\n竖线 | <tag>",
    );
    assert.equal(await browser.evaluate("document.scripts.length"), 0);
    assert.equal(
      await browser.evaluate(
        "document.querySelectorAll('img[src^=http]').length",
      ),
      0,
    );
    await browser.send("Page.navigate", {
      url: pathToFileURL(path.join(evidencePath, "markdown/report.html")).href,
    });
    await browser.wait(
      () =>
        browser.evaluate(
          "document.querySelectorAll('[data-row]').length===125",
        ),
      "offline HTML companion",
    );
    assert.equal(browser.exceptions.length, 0);
  } finally {
    await browser.close();
  }
});
test("actual PDF embeds Chinese, paginates all rows and repeats table headers", async () => {
  const cache = path.join(homedir(), ".cache/ms-playwright");
  const version = (await readdir(cache))
    .filter((p) => p.startsWith("chromium_headless_shell-"))
    .sort()
    .at(-1);
  const executable =
    process.env.FLOWSQL_TEST_CHROMIUM ||
    path.join(
      cache,
      version || "missing",
      "chrome-headless-shell-linux64/chrome-headless-shell",
    );
  const pdf = run({
    ...input,
    format: "pdf",
    chromium_executable: executable,
    render_profile: path.join(evidencePath, "profile"),
  });
  assert.equal(pdf.subarray(0, 5).toString(), "%PDF-");
  const filename = path.join(evidencePath, "report.pdf");
  await writeFile(filename, pdf);
  const text = spawnSync("pdftotext", ["-layout", filename, "-"], {
    encoding: "utf8",
  });
  assert.equal(text.status, 0, text.stderr);
  const normalized = text.stdout.replace(/\s/g, "");
  assert.match(normalized, /中文离线报告/);
  assert.match(normalized, /9007199254740993/);
  assert.match(normalized, /9007199254741117/);
  assert.match(normalized, /124\.13μm/);
  assert.match(normalized, /关联：左连接/);
  assert.match(normalized, /关联键：f0=f1/);
  assert.match(normalized, /right-result/);
  assert(
    (normalized.match(/精确编号/g) || []).length >= 2,
    "long tables must repeat headers",
  );
  const info = spawnSync("pdfinfo", [filename], { encoding: "utf8" });
  assert.equal(info.status, 0, info.stderr);
  assert(Number(info.stdout.match(/Pages:\s+(\d+)/)[1]) >= 3);
  const fonts = spawnSync("pdffonts", [filename], { encoding: "utf8" });
  assert.equal(fonts.status, 0, fonts.stderr);
  assert.match(fonts.stdout, /NotoSansCJK.*yes\s+yes/);
  await writeFile(path.join(evidencePath, "pdf.txt"), text.stdout);
  await writeFile(path.join(evidencePath, "fonts.txt"), fonts.stdout);
  const raster = spawnSync(
    "pdftoppm",
    [
      "-f",
      "1",
      "-singlefile",
      "-scale-to",
      "1600",
      "-png",
      filename,
      path.join(evidencePath, "pdf-page-1"),
    ],
    { encoding: "utf8" },
  );
  assert.equal(raster.status, 0, raster.stderr);
  assert(
    (await readFile(path.join(evidencePath, "pdf-page-1.png"))).length > 1000,
  );
});

test("unavailable PDF dependency fails explicitly without publishing a file", () => {
  const failed = spawnSync(
    process.execPath,
    [process.env.FLOWSQL_ARTIFACT_EXPORTER],
    {
      input: JSON.stringify({
        ...input,
        format: "pdf",
        chromium_executable: "/missing-flowsql-chromium",
        render_profile: path.join(evidencePath, "missing-profile"),
      }),
      encoding: "utf8",
      timeout: 10000,
      maxBuffer: 2097152,
    },
  );
  assert.equal(failed.status, 1, failed.stderr);
  assert.equal(JSON.parse(failed.stdout).error.code, "RENDER_UNAVAILABLE");
});
