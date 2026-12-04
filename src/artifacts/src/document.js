import { formatCell, fieldFormat, provenanceSummary } from "./model.js";
import { renderSvg } from "./svg.js";

const html = (value) =>
  String(value).replace(
    /[&<>"']/g,
    (c) =>
      ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" })[
        c
      ],
  );
const markdown = (value) =>
  String(value)
    .replace(/&/g, "&amp;")
    .replace(/</g, "&lt;")
    .replace(/>/g, "&gt;")
    .replace(/~/g, "&#126;")
    .replace(/[\\`*_{}\[\]()#+|-]/g, "\\$&")
    .replace(/\r?\n/g, "  \n");
const tableCell = (value) => markdown(value).replace(/  \n/g, "<br>");
const json = (value) => JSON.stringify(value, null, 2);
const css = `
@page {size:A4; margin:16mm 12mm 18mm}
body {font:12px/1.6 "Noto Sans CJK SC",sans-serif; color:#172b42; margin:0; overflow-wrap:anywhere}
h1 {font-size:24px} h2 {font-size:18px; break-after:avoid} h3 {font-size:14px;break-after:avoid}
p,pre {white-space:pre-wrap} pre {font:10px/1.45 "Noto Sans CJK SC",sans-serif;overflow-wrap:anywhere}
table {border-collapse:collapse;width:100%;table-layout:fixed;font-size:10px;margin:8px 0 16px}
th,td {border:1px solid #b9c6d3;padding:4px;vertical-align:top;overflow-wrap:anywhere}
td {white-space:pre-wrap}
thead {display:table-header-group} th {background:#eef3f8;text-align:left}
tr {break-inside:avoid} .figure {break-inside:avoid} .figure svg {width:100%;height:auto}
.figure {margin:10px 0}.basis {break-before:page} a {color:#174b90}
`;

// One bounded document model: no queries, statistical calculations, arbitrary
// templates, user HTML, filesystem paths or remote resource references.
export function buildDocument({ report, evidence }) {
  const data = new Map(evidence.map((e) => [e.evidence_id, e]));
  const images = [],
    attachments = evidence.map((e, index) => ({
      name: `evidence/${index}.json`,
      content: json(e),
    }));
  const md = [],
    body = [];
  let cells = 0,
    bytes = 0;
  const append = (m, h) => {
    bytes += Buffer.byteLength(m) + Buffer.byteLength(h);
    if (bytes > 64 * 1024 * 1024)
      throw Error("Export document budget / 排版预算 exceeded");
    md.push(m);
    body.push(h);
  };
  const text = (value, tag = "p") =>
    append(
      (tag === "h1"
        ? "# "
        : tag === "h2"
          ? "## "
          : tag === "h3"
            ? "### "
            : "") + markdown(value),
      `<${tag}>${html(value)}</${tag}>`,
    );
  const details = (label, value, compact = false) => {
    text(label, "h3");
    const content = compact ? JSON.stringify(value) : json(value);
    append(
      content
        .split("\n")
        .map((line) => "    " + line)
        .join("\n"),
      `<pre>${html(content)}</pre>`,
    );
  };
  const table = (block, e) => {
    const ids = block.fields?.length
      ? block.fields
      : e.fields.map((f) => f.field_id);
    cells += e.rows.length * ids.length;
    if (cells > 250000)
      throw Error("Export table cell budget / 单元格预算 exceeded");
    // Wide tables are split into column groups; every group retains row numbers.
    for (let first = 0; first < ids.length; first += 6) {
      const columns = ids
        .slice(first, first + 6)
        .map((id) => e.fields.findIndex((f) => f.field_id === id));
      const headers = [
        "行",
        ...columns.map(
          (i) =>
            (e.fields[i].name || e.fields[i].field_id) +
            ` [${e.fields[i].field_id}]`,
        ),
      ];
      const mh = [
        "| " + headers.map(tableCell).join(" | ") + " |",
        "| " + headers.map(() => "---").join(" | ") + " |",
      ];
      const hh = [
        "<table><thead><tr>" +
          headers.map((h) => `<th>${html(h)}</th>`).join("") +
          "</tr></thead><tbody>",
      ];
      for (let index = 0; index < e.rows.length; index++) {
        const values = [
          String(index),
          ...columns.map((i) =>
            formatCell(
              e.rows[index][i],
              fieldFormat(block, e.fields[i].field_id),
            ),
          ),
        ];
        mh.push("| " + values.map(tableCell).join(" | ") + " |");
        hh.push(
          `<tr data-row="${index}">` +
            values.map((v) => `<td>${html(v)}</td>`).join("") +
            "</tr>",
        );
      }
      hh.push("</tbody></table>");
      append(mh.join("\n"), hh.join("\n"));
    }
    if (!e.rows.length) text("保存结果为空；0 行。NULL 与零值按原值保留。");
  };
  text(report.title, "h1");
  text(
    `报告 ${report.report_id} · 修订 ${report.revision} · 保存时间 ${report.saved_at_ms}`,
  );
  details("分析上下文", report.context);
  details("作者", report.author);
  for (const block of report.blocks) {
    text(block.title || block.block_id, "h2");
    if (block.kind === "text") {
      text(block.text);
      text("证据引用：" + block.evidence_ids.join(", "));
      continue;
    }
    const e = data.get(block.evidence_id);
    text(
      `证据 ${e.evidence_id} · ${e.rows.length} 行（全部） · SHA256 ${e.content_sha256}`,
    );
    text(
      `保存范围：${e.basis.scope}；完整来源、计算参数与字段说明见证据目录。`,
    );
    if (block.kind !== "table") {
      const svg = renderSvg(block, e),
        name = `images/${images.length}.svg`;
      images.push({ name, content: svg });
      append(
        `![${markdown(block.title || block.kind)}](${name})`,
        `<div class="figure" data-chart="${html(block.kind)}">${svg}</div>`,
      );
      text("对应完整数据", "h3");
    }
    table(block, e);
  }
  text("观察与解释", "h2");
  for (const finding of report.findings) {
    text(finding.observation, "h3");
    if (finding.explanation) text(finding.explanation);
    if (finding.candidate_causes?.length) {
      text("候选解释", "h4");
      for (const cause of finding.candidate_causes) text(cause);
    }
    for (const [label, value] of [
      ["反证", finding.counter_evidence],
      ["缺口", finding.gaps],
      ["下一步", finding.recommendation],
    ]) {
      if (value) {
        text(label, "h4");
        text(value);
      }
    }
    text("证据引用：" + finding.evidence_ids.join(", "));
    for (const claim of finding.claims)
      text(
        `${claim.field_id} = ${formatCell(claim.value)}（证据 ${claim.evidence_id}，行 ${claim.row}）`,
      );
  }
  append("## 证据目录", '<section class="basis"><h2>证据目录</h2>');
  evidence.forEach((e, index) => {
    text(`证据 ${e.evidence_id} · SHA256 ${e.content_sha256}`, "h3");
    for (const line of provenanceSummary(e.basis)) text(line);
    details(
      "字段、来源与保存信息",
      Object.fromEntries(
        Object.entries(e).filter(
          ([key]) => key !== "rows" && key !== "integrity_header",
        ),
      ),
      true,
    );
    if (e.integrity_header)
      text(
        "完整性头是上述 basis 与 fields 的规范 JSON，内容不重复排版；精确原件保存在完整精确类型证据 JSON 附件。",
      );
    append(`[完整精确类型证据 ${index}](evidence/${index}.json)`, "");
  });
  body.push("</section>");
  return {
    markdown: md.join("\n\n") + "\n",
    html:
      '<!doctype html><html lang="zh-CN"><head><meta charset="utf-8"><meta http-equiv="Content-Security-Policy" content="default-src \'none\'; style-src \'unsafe-inline\'; img-src \'self\' data:"><title>' +
      html(report.title) +
      "</title><style>" +
      css +
      "</style></head><body>" +
      body.join("\n") +
      "</body></html>",
    images,
    attachments,
  };
}
