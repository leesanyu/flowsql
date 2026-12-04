export function createDraft(report) {
  return {
    base: structuredClone(report),
    title: report.title,
    conclusion: "",
    sources: [{ report_id: report.report_id, revision: report.revision }],
    blocks: report.blocks.map((block) => ({
      key: report.report_id + ":" + report.revision + ":" + block.block_id,
      selected: true,
      block: structuredClone(block),
    })),
    findings: structuredClone(report.findings),
    evidence_ids: [...report.evidence_ids],
    pending: null,
  };
}
export function pinBlock(draft, report, block) {
  const key = report.report_id + ":" + report.revision + ":" + block.block_id;
  const existing = draft.blocks.find((item) => item.key === key);
  if (existing) {
    existing.selected = true;
    return;
  }
  let index = draft.sources.findIndex(
    (source) =>
      source.report_id === report.report_id &&
      source.revision === report.revision,
  );
  if (index < 0) {
    index = draft.sources.length;
    draft.sources.push({
      report_id: report.report_id,
      revision: report.revision,
    });
    draft.findings.push(
      ...report.findings.map((finding) => ({
        ...structuredClone(finding),
        finding_id: "pin." + index + "." + crypto.randomUUID(),
      })),
    );
    draft.evidence_ids = [
      ...new Set([...draft.evidence_ids, ...report.evidence_ids]),
    ];
  }
  draft.blocks.push({
    key,
    selected: true,
    block: {
      ...structuredClone(block),
      block_id: "pin." + index + "." + crypto.randomUUID(),
    },
  });
}
export function buildEditedReport(draft) {
  const blocks = draft.blocks
    .filter((item) => item.selected)
    .map((item) => structuredClone(item.block));
  if (draft.conclusion.trim())
    blocks.push({
      block_id: "human.conclusion." + crypto.randomUUID(),
      kind: "text",
      text: "人工结论 / 备注：" + draft.conclusion,
      evidence_ids: [...draft.evidence_ids],
    });
  const basis = draft.sources
    .map((source) => `${source.report_id} 修订 ${source.revision}`)
    .join("；");
  return {
    title: draft.title,
    context: {
      ...structuredClone(draft.base.context),
      revision: crypto.randomUUID(),
      observation: "historical",
      scope_note:
        (draft.base.context.scope_note || "") + "\n人工编排依据：" + basis,
    },
    evidence_ids: [...draft.evidence_ids],
    blocks,
    findings: structuredClone(draft.findings),
    author: { kind: "human", label: "人工编辑；依据 " + basis },
  };
}
const el = (tag, text) => {
  const node = document.createElement(tag);
  if (text !== undefined) node.textContent = text;
  return node;
};
export function mountReportEditor(
  host,
  { client, storageKey, onSaved, onError, onDraftChange, generation = () => 0 },
) {
  let draft = JSON.parse(sessionStorage.getItem(storageKey) || "null"),
    busy = false,
    disposed = false;
  const remember = () => {
    if (draft) sessionStorage.setItem(storageKey, JSON.stringify(draft));
    else sessionStorage.removeItem(storageKey);
  };
  const status = el("p");
  status.setAttribute("role", "status");
  async function save(copy = false) {
    if (busy) return;
    if (draft.pending && copy) {
      status.textContent = "存在保存结果未知的请求，请先核对原请求。";
      return;
    }
    if (!draft.pending) {
      draft.pending = {
        request_id: crypto.randomUUID(),
        expected_revision: copy ? 0 : draft.base.revision,
        report: buildEditedReport(draft),
      };
      if (!copy) draft.pending.report_id = draft.base.report_id;
      remember();
    }
    const submittedGeneration = generation();
    let saved;
    busy = true;
    render();
    status.textContent = "正在保存固定报告…";
    try {
      let operation;
      try {
        operation = await client().call("get_artifact_operation", {
          request_id: draft.pending.request_id,
        });
      } catch (error) {
        if (error.code !== "NOT_FOUND") throw error;
        try {
          operation = await client().call("save_report", draft.pending);
        } catch (writeError) {
          writeError.definitive =
            !!writeError.code &&
            (writeError.code.startsWith("INVALID_") ||
              [
                "REVISION_CONFLICT",
                "REPORT_CONFLICT",
                "ARTIFACT_LIMIT",
                "FORBIDDEN",
                "NOT_FOUND",
              ].includes(writeError.code));
          throw writeError;
        }
      }
      const deadline = Date.now() + 65000;
      while (["queued", "running"].includes(operation.status)) {
        if (Date.now() > deadline) throw Error("保存仍在执行，请核对原请求");
        await new Promise((resolve) => setTimeout(resolve, 250));
        operation = await client().call("get_artifact_operation", {
          request_id: draft.pending.request_id,
        });
      }
      if (operation.status !== "completed")
        throw Error(operation.error_code || operation.status);
      saved = await client().call("get_report", {
        report_id: operation.report_id,
        revision: operation.revision,
      });
      draft = null;
      remember();
      status.textContent = "已保存人工编排报告 · 修订 " + saved.revision;
    } catch (error) {
      if (["REVISION_CONFLICT", "REPORT_CONFLICT"].includes(error.code)) {
        draft.pending = null;
        remember();
        status.textContent =
          "修订冲突：本地草稿已保留。请查看服务端版本后，选择另存副本，或明确以当前版本作为新编辑依据。";
        try {
          const current = await client().call("get_report", {
            report_id: draft.base.report_id,
          });
          status.textContent += " 服务端当前修订 " + current.revision + "。";
          const read = el("button", "查看服务端版本（保留草稿）");
          read.type = "button";
          read.onclick = () => Promise.resolve(onSaved(current)).catch(onError);
          status.append(read);
          const rebase = el("button", "以当前修订为依据保留草稿");
          rebase.type = "button";
          rebase.dataset.draftRebase = "";
          rebase.onclick = () => {
            draft.base = current;
            draft.sources.push({
              report_id: current.report_id,
              revision: current.revision,
            });
            remember();
            render();
            status.textContent =
              "已明确采用当前修订为保存依据；草稿内容保留，请核对后保存。";
          };
          status.append(rebase);
        } catch (readError) {
          status.textContent += " 当前版本读取失败：" + readError.message;
        }
      } else if (error.definitive) {
        draft.pending = null;
        remember();
        status.textContent =
          "保存被拒绝：" + error.message + "。本地草稿已保留，请修正后再保存。";
      } else {
        status.textContent =
          "保存结果需核对：" +
          error.message +
          "。草稿及原请求已保留，请点击“按原请求核对保存”。";
        onError(error);
      }
    } finally {
      busy = false;
      render();
    }
    if (saved) {
      try {
        await onSaved(saved, submittedGeneration);
      } catch (readError) {
        onError(readError);
        status.textContent +=
          "；保存已完成，报告读取失败，请从历史列表重新打开。";
      }
    }
  }
  function render() {
    if (disposed) return;
    onDraftChange(!!draft);
    host.replaceChildren();
    if (!draft) {
      host.append(status);
      return;
    }
    host.className = "draft-controls";
    host.dataset.baseRevision = String(draft.base.revision);
    host.append(
      el("h3", "报告编排"),
      el(
        "p",
        `编辑依据：修订 ${draft.base.revision}。原始证据及其数值保持不变；人工结论会单独标记。`,
      ),
    );
    const title = el("label", "报告标题"),
      input = el("input");
    input.value = draft.title;
    input.maxLength = 256;
    input.setAttribute("aria-label", "编辑报告标题");
    input.disabled = busy || !!draft.pending;
    input.oninput = () => {
      draft.title = input.value;
      remember();
    };
    title.append(input);
    host.append(title);
    const list = el("ol");
    draft.blocks.forEach((item, index) => {
      const row = el("li"),
        label = el("label"),
        check = el("input");
      check.type = "checkbox";
      check.checked = item.selected;
      check.disabled = busy || !!draft.pending;
      check.setAttribute("aria-label", "保留内容 " + item.block.block_id);
      check.onchange = () => {
        item.selected = check.checked;
        remember();
      };
      label.append(
        check,
        document.createTextNode(
          item.block.title || item.block.kind + " · " + item.block.block_id,
        ),
      );
      row.append(label);
      for (const [offset, text] of [
        [-1, "上移"],
        [1, "下移"],
      ]) {
        const move = el("button", text);
        move.type = "button";
        move.disabled =
          busy ||
          !!draft.pending ||
          index + offset < 0 ||
          index + offset >= draft.blocks.length;
        move.setAttribute("aria-label", text + " " + item.block.block_id);
        move.onclick = () => {
          [draft.blocks[index], draft.blocks[index + offset]] = [
            draft.blocks[index + offset],
            draft.blocks[index],
          ];
          remember();
          render();
        };
        row.append(move);
      }
      list.append(row);
    });
    host.append(list);
    const label = el("label", "人工结论 / 备注"),
      conclusion = el("textarea");
    conclusion.value = draft.conclusion;
    conclusion.maxLength = 16000;
    conclusion.setAttribute("aria-label", "人工结论");
    conclusion.disabled = busy || !!draft.pending;
    conclusion.oninput = () => {
      draft.conclusion = conclusion.value;
      remember();
    };
    label.append(conclusion);
    host.append(label);
    const update = el(
      "button",
      draft.pending ? "按原请求核对保存" : "保存报告修订",
    );
    update.type = "button";
    update.dataset.draftSave = "";
    update.disabled = busy;
    update.onclick = () => save();
    const copy = el("button", "另存报告副本");
    copy.type = "button";
    copy.dataset.draftCopy = "";
    copy.disabled = busy || !!draft.pending;
    copy.onclick = () => save(true);
    const discard = el("button", "放弃本地草稿");
    discard.type = "button";
    discard.disabled = busy || !!draft.pending;
    discard.onclick = () => {
      draft = null;
      remember();
      host.className = "";
      render();
    };
    host.append(update, copy, discard, status);
  }
  render();
  return {
    dispose() {
      disposed = true;
      host.replaceChildren();
      host.className = "";
    },
    edit(report) {
      if (!draft) {
        draft = createDraft(report);
        remember();
      }
      render();
      host.scrollIntoView({ block: "start" });
    },
    pin(report, block) {
      if (!draft) draft = createDraft(report);
      if (draft.pending) {
        onError(Error("请先核对待保存请求，再固定新内容"));
        return;
      }
      pinBlock(draft, report, block);
      remember();
      render();
    },
    hasDraft: () => !!draft,
  };
}
