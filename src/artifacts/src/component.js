import * as echarts from "echarts";
import { chartAppearance } from "./theme.js";
import { detailEntry, setFeedback } from "../../webui/details.js";
import { resolveView, filteredEvidence, memberIndices } from "./view.js";
import {
  buildModel,
  formatCell,
  compareCells,
  fieldFormat,
  provenanceSummary,
} from "./model.js";
export {
  buildModel,
  formatCell,
  compareCells,
  fieldFormat,
  selectionPrompt,
  selectionModelContext,
} from "./model.js";
const element = (tag, text, attrs = {}) => {
  const node = document.createElement(tag);
  if (text !== undefined) node.textContent = text;
  for (const [k, v] of Object.entries(attrs)) node.setAttribute(k, v);
  return node;
};
export function createArtifactClient({ endpoint = "", token, transport }) {
  const call =
    transport ||
    (async (name, args) => {
      const response = await fetch(endpoint + "/data-access/call", {
        method: "POST",
        headers: {
          "Content-Type": "application/json",
          Authorization: "Bearer " + token,
        },
        body: JSON.stringify({ name, arguments: args }),
        credentials: "omit",
        cache: "no-store",
        signal: AbortSignal.timeout(65000),
      });
      const body = await response.json();
      if (!response.ok || body.error) {
        const error = Error(body.error?.message || "读取失败");
        error.code = body.error?.code;
        throw error;
      }
      return body;
    });
  const evidence = async (id) => {
    let offset = 0,
      limit = 1000,
      output;
    while (true) {
      let page;
      try {
        page = await call("get_evidence", { evidence_id: id, offset, limit });
      } catch (error) {
        if (error.code !== "RESULT_PAGE_LIMIT" || limit === 1) throw error;
        limit = Math.max(1, Math.floor(limit / 2));
        continue;
      }
      if (!output) output = { ...page, rows: [] };
      output.rows.push(...page.rows);
      offset += page.rows.length;
      if (!page.has_more) break;
    }
    return output;
  };
  const downloadExport = async (operation, { onProgress = () => {} } = {}) => {
    const chunks = [];
    let offset = 0;
    while (true) {
      const page = await call("read_artifact_export", {
        operation_id: operation.operation_id,
        offset,
        limit: 65536,
      });
      const raw = atob(page.data_base64),
        bytes = Uint8Array.from(raw, (c) => c.charCodeAt(0));
      if (
        page.next_offset !== offset + bytes.length ||
        (page.has_more && !bytes.length)
      )
        throw Error("导出下载的分块不完整");
      chunks.push(bytes);
      offset = page.next_offset;
      onProgress(offset, operation.byte_size);
      if (!page.has_more) break;
    }
    const blob = new Blob(chunks, { type: operation.mime_type });
    const digest = [
      ...new Uint8Array(
        await crypto.subtle.digest("SHA-256", await blob.arrayBuffer()),
      ),
    ]
      .map((value) => value.toString(16).padStart(2, "0"))
      .join("");
    if (
      blob.size !== operation.byte_size ||
      digest !== operation.content_sha256
    )
      throw Error("导出下载的大小或 SHA256 不一致");
    return { blob, file_name: operation.file_name };
  };
  return { call, evidence, downloadExport };
}
function dataTable(host, block, evidence, select) {
  const ids = block.fields?.length
    ? block.fields
    : evidence.fields.map((f) => f.field_id);
  const columns = ids.map((id) =>
      evidence.fields.findIndex((f) => f.field_id === id),
    ),
    pageSize = 50;
  let page = 0,
    sortColumn = null,
    direction = 1;
  const controls = element("div", undefined, { class: "table-controls" }),
    filter = element("input", undefined, {
      "aria-label": "在保存数据内筛选",
      placeholder: "在保存数据内筛选",
    });
  const field = element("select", undefined, { "aria-label": "筛选字段" }),
    low = element("input", undefined, {
      "aria-label": "下界",
      placeholder: "下界（含）",
    }),
    high = element("input", undefined, {
      "aria-label": "上界",
      placeholder: "上界（含）",
    });
  field.append(element("option", "全部字段", { value: "" }));
  for (const c of columns)
    field.append(
      element(
        "option",
        evidence.fields[c].name || evidence.fields[c].field_id,
        { value: String(c) },
      ),
    );
  const previous = element("button", "上一页"),
    next = element("button", "下一页"),
    status = element("span"),
    table = element("table");
  controls.append(filter, field, low, high, previous, next, status);
  host.append(controls, table);
  const render = () => {
    setFeedback(status, "", "");
    if ((low.value || high.value) && field.value === "") {
      status.textContent = "应用范围前请选择筛选字段";
      return;
    }
    let rows = evidence.rows
      .map((row, index) => ({ row, rowIndex: evidence.source_row_indices?.[index] ?? index }))
      .filter(({ row }) => {
        const candidates = field.value === "" ? columns : [Number(field.value)];
        return candidates.some((c) => {
          const cell = row[c],
            text = formatCell(
              cell,
              fieldFormat(block, evidence.fields[c].field_id),
            );
          if (
            filter.value &&
            !text.toLocaleLowerCase().includes(filter.value.toLocaleLowerCase())
          )
            return false;
          if (low.value || high.value) {
            if (cell === null) return false;
            const typed = (value) => ({ type: cell.type, value });
            if (low.value && compareCells(cell, typed(low.value)) < 0)
              return false;
            if (high.value && compareCells(cell, typed(high.value)) > 0)
              return false;
          }
          return true;
        });
      });
    if (sortColumn !== null)
      rows.sort(
        (a, b) =>
          direction * compareCells(a.row[sortColumn], b.row[sortColumn]) ||
          a.rowIndex - b.rowIndex,
      );
    page = Math.min(page, Math.max(0, Math.ceil(rows.length / pageSize) - 1));
    table.replaceChildren();
    const head = element("thead"),
      header = element("tr");
    if (select) header.append(element("th", "选择"));
    for (const c of columns) {
      const th = element("th"),
        f = evidence.fields[c],
        button = element("button", f.name || f.field_id);
      button.onclick = () => {
        direction = sortColumn === c ? -direction : 1;
        sortColumn = c;
        render();
      };
      th.append(button);
      header.append(th);
    }
    head.append(header);
    table.append(head);
    const body = element("tbody");
    for (const item of rows.slice(page * pageSize, (page + 1) * pageSize)) {
      const tr = element("tr");
      if (select) {
        const td = element("td"),
          choose = element("button", "选择此行", {
            "data-row-index": item.rowIndex,
          });
        if (block.mapping?.row_id) {
          const index = evidence.fields.findIndex(f => f.field_id === block.mapping.row_id);
          choose.disabled = item.row[index] === null;
        }
        if (block.kind === "tree") choose.textContent = "查看成员";
        choose.onclick = () => select([item.rowIndex]);
        td.append(choose);
        tr.append(td);
      }
      for (const c of columns)
        tr.append(
          element(
            "td",
            formatCell(
              item.row[c],
              fieldFormat(block, evidence.fields[c].field_id),
            ),
          ),
        );
      body.append(tr);
    }
    table.append(body);
    status.textContent =
      `${rows.length} / ${evidence.rows.length} 行；第 ${page + 1} 页` +
      (filter.value || low.value || high.value ? "（仅展示筛选）" : "");
    previous.disabled = page === 0;
    next.disabled = (page + 1) * pageSize >= rows.length;
  };
  previous.onclick = () => {
    --page;
    render();
  };
  next.onclick = () => {
    ++page;
    render();
  };
  for (const input of [filter, low, high, field])
    input.oninput = () => {
      page = 0;
      try {
        render();
      } catch (error) {
        setFeedback(status, "筛选需要处理", error.message);
      }
    };
  render();
}
export function renderBlock(
  host,
  block,
  evidence,
  { onSelection = () => {}, showDataTable = true } = {},
) {
  if (block.controls?.length) {
    const controls = element("div", undefined, { class: "chart-controls" });
    const content = element("div"), values = {};
    let current;
    const draw = () => {
      current?.dispose(); content.replaceChildren();
      current = renderBlock(content, resolveView(block, values), evidence, { onSelection, showDataTable });
      host.artifactView = current;
    };
    for (const control of block.controls) if (control.options.length > 1) {
      const label = element("label", control.label),
        select = element("select", undefined, { "aria-label": control.label, "data-view-control": control.control_id });
      control.options.forEach((option, index) => select.append(element("option", option.label, { value: index })));
      select.value = String(control.default);
      select.onchange = () => { values[control.control_id] = Number(select.value); draw(); };
      label.append(select); controls.append(label);
    }
    host.append(controls, content); draw();
    return { get chart() { return current.chart; }, get model() { return current.model; }, dispose() { current.dispose(); } };
  }
  block = resolveView(block);
  const visible = evidence ? filteredEvidence(block, evidence) : null;
  const title = element("h2", block.title || block.kind);
  host.append(title);
  if (block.kind === "text") {
    host.append(element("p", block.text));
    return { dispose() {} };
  }
  const pick = (rows) =>
    onSelection({
      block_id: block.block_id,
      evidence_id: block.evidence_id,
      rows: [...new Set(rows)].sort((a, b) => a - b),
    });
  if (block.kind === "table") {
    dataTable(host, block, visible, pick);
    return { dispose() {} };
  }
  const model = buildModel(block, evidence),
    canvas = element("div", undefined, {
      class: "artifact-chart",
      "data-kind": block.kind,
    });
  const sample = block.options?.sample;
  const scope = element("p", sample ? `展示 ${sample.displayed}/${sample.total} · ${sample.method}` :
    `保存范围：${evidence.basis.scope} · ${visible.rows.length} 行`, { class: "scope-note" });
  scope.append(detailEntry("图表计算说明", model.note));
  host.append(scope, canvas);
  if (!visible.rows.length)
    host.append(
      element("p", "保存结果为空，无可绘制数据", { class: "empty-state" }),
    );
  const chart = echarts.init(canvas, null, { renderer: "svg" });
  chart.setOption({ ...model.option, graphic: [] });
  const applyAppearance = () => {
    const appearance = chartAppearance(
      model.option,
      document.documentElement.classList.contains("dark") || document.documentElement.dataset.theme === "dark",
    );
    model.option.textStyle.color = appearance.textStyle.color;
    chart.setOption(appearance);
  };
  applyAppearance();
  const themeObserver = new MutationObserver(applyAppearance);
  themeObserver.observe(document.documentElement, {
    attributes: true,
    attributeFilter: ["class", "data-theme"],
  });
  const controller = {
    chart,
    model,
    dispose() {
      observer.disconnect();
      themeObserver.disconnect();
      chart.dispose();
    },
  };
  host.artifactView = controller;
  chart.on("click", (event) => {
    if (block.kind !== "tree" && event.data?.selectable !== false && event.data?.rowIndex !== undefined)
      pick([event.data.rowIndex]);
  });
  chart.on("legendselectchanged", (event) => {
    const data = chart
      .getOption()
      .series.filter((s) => event.selected[s.name] !== false)
      .flatMap((s) => s.data || []);
    const rows = data.filter(v => v.selectable !== false).map((v) => v.rowIndex).filter((v) => v !== undefined);
    if (rows.length) pick(rows);
  });
  const tools = element("div", undefined, { class: "chart-controls" }),
    brush = element("button", "框选范围", { "aria-pressed": "false" });
  if (model.option.dataZoom?.length) {
    const clear = element("button", "重置缩放", { "data-action": "reset-zoom", hidden: "" });
    clear.onclick = () =>
      chart.dispatchAction({ type: "dataZoom", start: 0, end: 100 });
    chart.on("datazoom", () => {
      clear.hidden = !chart.getOption().dataZoom.some(zoom => zoom.start > 0 || zoom.end < 100);
    });
    tools.append(clear);
  }
  if (["line", "scatter", "stack", "heatmap"].includes(block.kind))
    tools.append(brush);
  const brushOverlay = element("div", undefined, {
      class: "brush-overlay",
      hidden: "",
    }),
    rectangle = element("div", undefined, { class: "brush-rectangle" });
  brushOverlay.append(rectangle);
  canvas.append(brushOverlay);
  let start;
  brush.onclick = () => {
    const active = brushOverlay.hidden;
    brushOverlay.hidden = !active;
    brush.setAttribute("aria-pressed", String(active));
  };
  brushOverlay.onpointerdown = (event) => {
    const bounds = canvas.getBoundingClientRect();
    start = [event.clientX - bounds.left, event.clientY - bounds.top];
    brushOverlay.setPointerCapture(event.pointerId);
    rectangle.style.cssText = `left:${start[0]}px;top:${start[1]}px;width:0;height:0`;
  };
  brushOverlay.onpointermove = (event) => {
    if (!start) return;
    const bounds = canvas.getBoundingClientRect(),
      end = [event.clientX - bounds.left, event.clientY - bounds.top];
    rectangle.style.cssText = `left:${Math.min(start[0], end[0])}px;top:${Math.min(start[1], end[1])}px;width:${Math.abs(end[0] - start[0])}px;height:${Math.abs(end[1] - start[1])}px`;
  };
  brushOverlay.onpointerup = (event) => {
    if (!start) return;
    const bounds = canvas.getBoundingClientRect(),
      end = [event.clientX - bounds.left, event.clientY - bounds.top],
      rows = [];
    for (const p of model.projections) {
      if (p.value.some((v) => v === null)) continue;
      const [x, y] = chart.convertToPixel(
        { seriesIndex: p.seriesIndex },
        p.value,
      );
      if (
        x >= Math.min(start[0], end[0]) &&
        x <= Math.max(start[0], end[0]) &&
        (block.kind === "line" ||
          block.kind === "stack" ||
          (y >= Math.min(start[1], end[1]) && y <= Math.max(start[1], end[1])))
      )
        rows.push(p.rowIndex);
    }
    start = null;
    brushOverlay.hidden = true;
    brush.setAttribute("aria-pressed", "false");
    if (rows.length) pick(rows);
  };
  const observer = new ResizeObserver(() => chart.resize());
  observer.observe(canvas);
  if (tools.childElementCount) host.append(tools);
  if (showDataTable || !["text", "table"].includes(block.kind)) {
    const data = element("div");
    dataTable(data, block, visible, pick);
    host.append(detailEntry(block.kind === "tree" ? "查看成员" :
      showDataTable ? "对应完整数据（分页）" : "选择图形记录", data));
  }
  return controller;
}
export async function renderReport(
  host,
  report,
  client,
  { onSelection = () => {} } = {},
) {
  host.replaceChildren();
  host.append(
    element("h1", report.title),
    element(
      "p",
      `历史报告 · 修订 ${report.revision} · ${report.context.purpose}`,
    ),
  );
  let disposed = false,
    operation;
  const exports = element("div", undefined, { class: "artifact-exports" }),
    exportStatus = element("p", "", {
      "data-export-status": "",
      "aria-live": "polite",
    }),
    cancel = element("button", "取消导出", { "data-export-cancel": "" }),
    exportInfo = element("pre", "尚未发起导出");
  cancel.disabled = true;
  const exportButtons = ["markdown", "pdf"].map((format) => {
    const button = element(
      "button",
      format === "pdf" ? "导出 PDF" : "导出 Markdown 包",
      { "data-export-format": format },
    );
    button.onclick = async () => {
      const request = crypto.randomUUID();
      operation = null;
      setFeedback(exportStatus, "", "");
      exportButtons.forEach((b) => (b.disabled = true));
      exportStatus.dataset.requestId = request;
      exportStatus.textContent = "正在提交导出";
      exportInfo.textContent = JSON.stringify({ request_id: request, report_id: report.report_id, revision: report.revision, format }, null, 2);
      try {
        operation = await client.call("export_report", {
          request_id: request,
          report_id: report.report_id,
          revision: report.revision,
          format,
        });
        while (
          ["queued", "running", "cancelling"].includes(operation.status) &&
          !disposed
        ) {
          const label = {
            queued: "排队中",
            running: "生成中",
            cancelling: "正在取消",
          }[operation.status];
          exportStatus.textContent = label;
          cancel.disabled = operation.status === "cancelling";
          await new Promise((resolve) => setTimeout(resolve, 300));
          if (disposed) return;
          operation = await client.call("get_artifact_operation", {
            request_id: request,
          });
        }
        cancel.disabled = true;
        if (disposed) return;
        exportInfo.textContent = JSON.stringify(operation, null, 2);
        if (operation.status === "cancelled") {
          exportStatus.textContent = "导出已取消";
          return;
        }
        if (operation.status !== "completed")
          throw Error(operation.error_code || operation.status);
        const downloaded = await client.downloadExport(operation, {
          onProgress: (bytes, total) => {
            exportStatus.textContent = `下载中 ${Math.round(bytes / total * 100)}%`;
          },
        });
        if (disposed) return;
        const url = URL.createObjectURL(downloaded.blob);
        const link = element("a", "", {
          href: url,
          download: downloaded.file_name,
        });
        link.click();
        setTimeout(() => URL.revokeObjectURL(url), 1000);
        exportStatus.textContent = `已开始下载 · 修订 ${report.revision}`;
      } catch (error) {
        setFeedback(exportStatus, "导出未完成", error.message, button.onclick);
      } finally {
        cancel.disabled = true;
        exportButtons.forEach((b) => (b.disabled = false));
      }
    };
    return button;
  });
  cancel.onclick = async () => {
    cancel.disabled = true;
    try {
      await client.call("cancel_artifact_export", {
        operation_id: operation.operation_id,
      });
    } catch (error) {
      setFeedback(exportStatus, "取消未完成", error.message, cancel.onclick);
    }
  };
  exports.append(...exportButtons, cancel, exportStatus, detailEntry("导出详情", exportInfo));
  host.append(exports);
  const cache = new Map(), overrides = new Map(), reloadBlocks = new Map(),
    controllers = new Set();
  const savedEvidence = async id => {
    if (!cache.has(id)) cache.set(id, await client.evidence(id));
    return cache.get(id);
  };
  for (const block of report.blocks) {
    const section = element("section", undefined, {
      "data-block-id": block.block_id,
    });
    host.append(section);
    let blockController;
    const loadBlock = async () => {
      if (disposed) return;
      if (blockController) { blockController.dispose(); controllers.delete(blockController); }
      section.replaceChildren();
      const feedback = element("p", "");
      try {
        if (block.kind === "text") {
          blockController = renderBlock(section, block, null);
          controllers.add(blockController);
          return;
        }
        await savedEvidence(block.evidence_id);
        if (disposed) return;
        const evidence = cache.get(block.evidence_id);
        const select = async (selection) => {
          setFeedback(feedback, "", "");
          if (selection.rows.length > 1000) {
            setFeedback(feedback, "选区过大", "选区超过 1,000 行，请缩小范围");
            return;
          }
          try {
            if (block.drilldown && selection.rows.length === 1) {
              const target = report.blocks.find(value => value.block_id === block.drilldown.view_id);
              const row = evidence.rows[selection.rows[0]];
              const axis = role => row[evidence.fields.findIndex(f => f.field_id === block.drilldown[role + "_field"])].value;
              const resolved = { ...target, mapping: { ...target.mapping }, options: { ...target.options },
                controls: target.controls?.map(control => ({ ...control })) };
              const data = await savedEvidence(target.evidence_id);
              for (const role of ["x", "y"]) {
                resolved.mapping[role] = axis(role);
                const control = resolved.controls?.find(value => value.kind === "mapping" && value.role === role);
                if (control) control.default = control.options.findIndex(option => option.value === axis(role));
                resolved.options[role + "_label"] = control?.options[control.default].label ||
                  data.fields.find(f => f.field_id === axis(role)).name;
              }
              overrides.set(target.block_id, resolved);
              await reloadBlocks.get(target.block_id)();
              host.querySelector(`[data-block-id="${target.block_id}"]`).scrollIntoView({ block: "start" });
            }
            let members;
            if (block.selection) {
              const declaration = block.selection;
              const intermediate = await savedEvidence(declaration.evidence_id);
              const final = declaration.lookup ? await savedEvidence(declaration.lookup.evidence_id) : intermediate;
              const indices = memberIndices(evidence, selection.rows, intermediate, declaration, final);
              members = { ...final, rows: indices.map(i => final.rows[i]) };
            }
            const saved = await client.call("save_selection", {
              request_id: crypto.randomUUID(),
              report_id: report.report_id,
              report_revision: report.revision,
              block_id: block.block_id,
              rows: selection.rows,
            });
            const exact = await client.call("get_selection", {
              selection_id: saved.selection_id,
            });
            await onSelection(exact, evidence);
            if (members) {
              const data = element("div");
              dataTable(data, { kind: "table", mapping: {} }, members, null);
              const entry = detailEntry(`成员明细 · ${members.rows.length} 行`, data);
              feedback.append(entry); entry.querySelector("button").click();
            }
          } catch (error) {
            setFeedback(feedback, "选区保存未完成", error.message, () => select(selection));
          }
        };
        blockController = renderBlock(section, overrides.get(block.block_id) || block, evidence, { onSelection: select });
        controllers.add(blockController);
        const provenance = element("div", undefined, {
          class: "evidence-provenance",
        });
        provenance.append(element("p", `证据 ${block.evidence_id} · ${evidence.total_rows} 行 · SHA256 ${evidence.content_sha256}`));
        for (const line of provenanceSummary(evidence.basis))
          provenance.append(element("p", line));
        provenance.append(
          element("pre", JSON.stringify(evidence.basis, null, 2)),
        );
        section.append(detailEntry("来源与字段依据", provenance));
        if (block.kind !== "table") {
          const download = element("button", "下载静态 SVG");
          download.onclick = async () => {
            download.disabled = true;
            try {
              const image = await client.call("get_artifact_image", {
                report_id: report.report_id,
                revision: report.revision,
                block_id: block.block_id,
              });
              const url = URL.createObjectURL(
                new Blob([image.svg], { type: image.mime_type }),
              );
              const link = element("a", "", {
                href: url,
                download: block.block_id + ".svg",
              });
              link.click();
              setTimeout(() => URL.revokeObjectURL(url), 1000);
            } catch (error) {
              setFeedback(feedback, "图形下载未完成", error.message, download.onclick);
            } finally {
              download.disabled = false;
            }
          };
          section.append(download);
        }
        section.append(feedback);
      } catch (error) {
        section.append(element("h2", block.title || block.kind), feedback);
        setFeedback(feedback, "内容读取未完成", error.message, loadBlock);
      }
    };
    reloadBlocks.set(block.block_id, loadBlock);
    await loadBlock();
  }
  const findings = element("section");
  host.append(findings);
  findings.append(element("h2", "观察与解释"));
  for (const finding of report.findings) {
    findings.append(element("h3", finding.observation));
    if (finding.explanation) findings.append(element("p", finding.explanation));
    if (finding.candidate_causes?.length) {
      findings.append(element("h4", "候选解释"));
      const causes = element("ul");
      for (const cause of finding.candidate_causes)
        causes.append(element("li", cause));
      findings.append(causes);
    }
    for (const [label, value] of [
      ["反证", finding.counter_evidence],
      ["缺口", finding.gaps],
      ["下一步", finding.recommendation],
    ]) {
      if (value) findings.append(element("h4", label), element("p", value));
    }
    for (const claim of finding.claims) {
      const value = element("p", `${claim.field_id} = ${formatCell(claim.value)}`);
      value.append(detailEntry("观察依据", `证据 ${claim.evidence_id}，行 ${claim.row}`));
      findings.append(value);
    }
  }
  return {
    dispose() {
      disposed = true;
      controllers.forEach((c) => c.dispose());
    },
  };
}
