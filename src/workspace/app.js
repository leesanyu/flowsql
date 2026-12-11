import {
  createArtifactClient,
  renderReport,
} from "../artifacts/src/component.js";
import { convertHandoff, sameLocator, SessionProjection } from "./context.js";
import { selectedContext, EventPresentation } from "./interaction.js";
import { mountReportEditor } from "./report.js";
import { openEvidenceExplorer } from "./explorer.js";
import { jsonRequest, loadSourceCatalog } from "./client.js";
import { ActivityProjection, stateLabel, toolLabel } from "./activity.js";
import { markdown } from "./markdown.js";
import { InvestigationDrafts } from "./state.js";
import { setFeedback } from "../webui/details.js";
const $ = (id) => document.getElementById(id);
const element = (tag, text) => {
  const node = document.createElement(tag);
  if (text !== undefined) node.textContent = text;
  return node;
};
const configuration = await (
  await fetch("./config.json", { cache: "no-store" })
).json();
const embedded =
  parent !== window &&
  new URLSearchParams(location.search).get("embed") === "1";
document.body.dataset.embedded = String(embedded);
function setTheme(theme) {
  document.documentElement.classList.toggle("dark", theme === "dark");
  $("theme").textContent = theme === "dark" ? "浅色模式" : "深色模式";
  $("theme").setAttribute("aria-pressed", String(theme === "dark"));
}
setTheme(
  embedded ? "light" : localStorage.getItem("diagnosis-theme") || "light",
);
$("theme").hidden = embedded;
$("theme").onclick = () => {
  const theme = document.documentElement.classList.contains("dark")
    ? "light"
    : "dark";
  localStorage.setItem("diagnosis-theme", theme);
  setTheme(theme);
};
let client,
  editor,
  identity = null,
  bootstrapState;
let sources = [],
  descriptor,
  context = null,
  incoming = null,
  selected = null,
  view,
  report;
let pending = null,
  controlPending = null;
let notebook = null,
  composeId = null;
const storageKey = (name) =>
  "diagnosis:" + encodeURIComponent(identity.id) + ":" + name;
const projection = new SessionProjection();
const presentation = new EventPresentation();
const activities = new ActivityProjection();
let polling = false,
  detailGeneration = 0,
  scopeEdited = false;
const evidenceCache = new Map(),
  timelineNodes = new Map();
const active = (s) =>
  ["queued", "running", "pausing", "cancelling"].includes(s?.state);
const error = (value) => {
  setFeedback($("error"), "操作未完成", value?.message || value || "");
};
function editableContext() {
  if (!context) return null;
  return {
    ...(context.domain_id ? { domain_id: context.domain_id } : {}),
    ...(context.focus ? { focus: structuredClone(context.focus) } : {}),
    ...(!projection.id && context.handoffs
      ? { handoffs: structuredClone(context.handoffs) }
      : {}),
  };
}
function rememberComposer() {
  if (notebook)
    notebook.update(composeId, {
      draft: $("prompt").value,
      selected,
      context: editableContext(),
      scopeEdited,
      pending,
      control: controlPending,
    });
}
function drawSelection() {
  $("selected").hidden = !selected;
  $("selected").querySelector("p").textContent = selected
    ? "已保存选区作为关注点；保留全部来源依据。"
    : "";
}
function restoreComposer(id) {
  composeId = id;
  const state = notebook.read(id);
  $("prompt").value = state.draft;
  selected = state.selected;
  pending = state.pending;
  controlPending = state.control;
  context = state.context;
  scopeEdited = state.scopeEdited;
  drawSelection();
  $("retry").hidden = !pending;
  $("retry-control").hidden = !controlPending;
  $("discard-request").hidden = true;
  error(pending ? "上一次发送结果未知，请按原请求重试。" : "");
}
$("prompt").addEventListener("input", rememberComposer);
async function api(path, body) {
  const owner = identity?.id,
    generation = connectionGeneration;
  try {
    return await jsonRequest(path, body);
  } catch (failure) {
    if (
      failure.code === "LOGIN_REQUIRED" &&
      identity?.id === owner &&
      generation === connectionGeneration
    )
      showAuthentication({ auth_state: "login_required" });
    throw failure;
  }
}
const agent = (path, body) => api("/agent" + path, body);
const sourceCall = (path, body) => api("/workspace/" + path, body);
let hostOrigin = location.origin;
const sendParent = (type, payload) => {
  const target = parent !== window ? parent : opener;
  if (!target) return;
  for (const origin of type === "diagnosis-ready"
    ? [location.origin, ...configuration.trusted_origins]
    : [hostOrigin])
    target.postMessage({ type, payload }, origin);
};
const connectionButtons = ["settings", "source-connect"].map($);
for (const button of connectionButtons) {
  button.onclick = () => $("connect-dialog").showModal();
}
$("close-connect").onclick = () => $("connect-dialog").close();
$("return").onclick = () => {
  sendParent("diagnosis-return", { session_id: projection.id || null });
  if (parent === window && opener) {
    opener.focus();
    return;
  }
  if (parent === window) location.href = configuration.exploration_url;
};
window.addEventListener("message", async (event) => {
  const origins = [location.origin, ...configuration.trusted_origins];
  if (
    !origins.includes(event.origin) ||
    ![parent !== window ? parent : null, opener].includes(event.source)
  )
    return;
  if (event.data?.type === "diagnosis-theme") {
    if (
      embedded &&
      event.source === parent &&
      ["light", "dark"].includes(event.data.payload?.theme)
    )
      setTheme(event.data.payload.theme);
    return;
  }
  if (event.data?.type !== "diagnosis-handoff") return;
  hostOrigin = event.origin;
  incoming = event.data.payload;
  if (client) await acceptHandoff().catch(error);
  else
    $("scope-description").textContent =
      "已接收探索上下文，请先连接服务以核对来源与权限。";
});
sendParent("diagnosis-ready");

let listGeneration = 0,
  connectionGeneration = 0;
let sourceCatalog = null,
  sessionCursor = "",
  reportOffset = 0;
function clearIdentity() {
  rememberComposer();
  notebook = null;
  composeId = null;
  ++listGeneration;
  ++reportGeneration;
  ++sourceChanged.generation;
  projection.select(null);
  presentation.reset();
  view?.dispose();
  editor?.dispose();
  activities.reset();
  evidenceCache.clear();
  timelineNodes.clear();
  ++detailGeneration;
  for (const id of ["detail-dialog", "report-dialog", "scope-dialog"])
    closeDialog(id);
  $("welcome").hidden = false;
  $("resume-draft").hidden = true;
  $("session-title").textContent = "新建调查";
  $("pending-question").hidden = true;
  $("report-button").disabled = true;
  view = report = client = editor = null;
  context = descriptor = selected = null;
  pending = controlPending = null;
  sources = [];
  sourceCatalog = null;
  $("source-options").open = false;
  $("more-sessions").hidden = $("more-reports").hidden = true;
  scopeEdited = false;
  $("scope-time").value = $("scope-entities").value = "";
  $("scope-button").disabled = false;
  $("scope-domain").replaceChildren();
  if (identity) $("prompt").value = "";
  identity = null;
  delete document.body.dataset.principal;
  for (const id of [
    "sessions",
    "reports",
    "messages",
    "progress",
    "streaming",
    "report-view",
    "report-editor",
    "canvas-tools",
    "handoff",
    "detail-body",
    "pending-question",
  ])
    $(id).replaceChildren();
  for (const id of ["run-status", "scope-details", "usage"])
    $(id).textContent = "";
  error("");
  $("selected").hidden =
    $("retry").hidden =
    $("retry-control").hidden =
    $("discard-request").hidden =
      true;
  $("pause").disabled = $("cancel").disabled = true;
  $("source").replaceChildren(element("option", "登录后可选择关注来源"));
  $("source").firstChild.value = "";
  $("source").disabled = true;
  $("run").replaceChildren(element("option", "请选择来源"));
  $("run").disabled = true;
  $("report-status").textContent = "";
  $("scope-description").textContent = "";
  $("scope-button").querySelector("span").textContent = "调查范围";
}
function showAuthentication(snapshot) {
  bootstrapState = snapshot;
  const authenticated = snapshot.auth_state === "authenticated";
  if (!authenticated) clearIdentity();
  $("connect").hidden = snapshot.auth_state !== "login_required";
  $("account").hidden = !authenticated;
  $("connection-title").textContent = authenticated
    ? "诊断连接"
    : snapshot.auth_state === "setup_required"
      ? "诊断尚未配置"
      : "登录诊断工作台";
  $("settings").textContent = authenticated
    ? snapshot.principal.display_name
    : "登录诊断";
  $("source-connect").textContent = authenticated ? "查看连接状态" : "登录诊断";
  if (!authenticated) {
    const text =
      snapshot.auth_state === "setup_required"
        ? "请管理员配置诊断登录后再使用。"
        : "登录后即可开始调查，刷新页面会自动恢复连接。";
    $("source-status").textContent = text;
    $("connection").textContent =
      snapshot.auth_state === "setup_required" ? "尚未配置" : "需要登录";
    $("connect-error").textContent =
      snapshot.auth_state === "setup_required" ? text : "";
    return;
  }
  $("account-name").textContent = snapshot.principal.display_name;
  const data = snapshot.services.data,
    agentService = snapshot.services.agent;
  const status =
    data.state !== "ready"
      ? data.state === "unauthorized"
        ? "数据授权失效，请管理员检查绑定"
        : "数据服务暂不可用"
      : agentService.state !== "ready"
        ? agentService.state === "unauthorized"
          ? "Agent 授权失效；已保存报告仍可阅读"
          : "Agent 不可用；已保存报告仍可阅读"
        : data.source_count === 0
          ? "当前账号没有获准的数据来源"
          : "诊断服务已连接";
  $("connection").textContent = $("account-status").textContent = status;
}
async function bootstrap() {
  const generation = ++connectionGeneration;
  for (const button of connectionButtons) button.disabled = true;
  try {
    const snapshot = await jsonRequest("/workspace/bootstrap");
    if (generation !== connectionGeneration) return;
    if (snapshot.auth_state !== "authenticated") {
      showAuthentication(snapshot);
      return;
    }
    const changed = identity?.id !== snapshot.principal.id;
    if (changed) {
      clearIdentity();
      identity = snapshot.principal;
      document.body.dataset.principal = identity.id;
      const owner = identity.id;
      client = createArtifactClient({
        transport: (name, args) =>
          api("/data-access/call", { name, arguments: args }),
      });
      const ownerClient = client;
      editor = mountReportEditor($("report-editor"), {
        client: () => ownerClient,
        storageKey: storageKey("draft"),
        onDraftChange: (exists) => {
          if (identity?.id === owner) $("resume-draft").hidden = !exists;
        },
        onSaved: async (saved, viewGeneration = projection.generation) => {
          if (identity?.id !== owner) return;
          if (viewGeneration === projection.generation)
            await openReport(saved.report_id, saved.revision, viewGeneration);
          await lists();
        },
        onError: (failure) => {
          if (identity?.id === owner) error(failure);
        },
        generation: () => projection.generation,
      });
      notebook = new InvestigationDrafts(sessionStorage, identity.id);
      restoreComposer(null);
    }
    showAuthentication(snapshot);
    sourceCatalog = null;
    $("scope-domain").replaceChildren(
      ...snapshot.domains.map((domain) => {
        const option = element("option", domain.label);
        option.value = domain.domain_id;
        return option;
      }),
    );
    $("scope-button").querySelector("span").textContent =
      snapshot.domains[0]?.label || "调查范围";
    const count = snapshot.services.data?.source_count || 0;
    $("source-status").textContent =
      snapshot.services.data?.state !== "ready"
        ? "数据服务当前不可用，可在连接状态中重新检查。"
        : count
          ? "可直接描述问题；Agent 会在授权范围内寻找相关来源。"
          : "当前账号没有获准的数据来源，请联系管理员配置。";
    $("scope-description").textContent =
      "选择具体来源是可选的；调查可以关联多个来源。";
    await lists();
    if (generation !== connectionGeneration || !identity) return;
    if (incoming) await acceptHandoff();
    else if (changed) {
      const sid =
        new URLSearchParams(location.search).get("session") ||
        sessionStorage.getItem(storageKey("session"));
      if (sid) await openSession(sid);
    }
  } finally {
    if (generation === connectionGeneration)
      for (const button of connectionButtons) button.disabled = false;
  }
}
function openDialog(id) {
  const dialog = $(id);
  if (!dialog.open) dialog.showModal();
}
function closeDialog(id) {
  const dialog = $(id);
  if (dialog.open) dialog.close();
}
function markdownNode(text) {
  const node = element("div");
  node.className = "markdown";
  node.innerHTML = markdown(text);
  node.querySelectorAll('a[href^="evidence:"]').forEach((link) => {
    const id = link.getAttribute("href").slice(9);
    if (
      !(projection.snapshot?.artifacts || []).some(
        (a) => a.kind === "evidence_id" && a.id === id,
      )
    ) {
      link.replaceWith(element("span", link.textContent));
      return;
    }
    link.onclick = (event) => {
      event.preventDefault();
      openEvidence(id).catch(error);
    };
  });
  node.querySelectorAll("code").forEach((code) => {
    const id = code.textContent;
    if (
      !(projection.snapshot?.artifacts || []).some(
        (a) => a.kind === "evidence_id" && a.id === id,
      )
    )
      return;
    const button = element("button", "查看证据 " + id.slice(0, 8));
    button.className = "reference-button";
    button.dataset.evidenceId = id;
    button.onclick = () => openEvidence(id).catch(error);
    code.replaceWith(button);
  });
  return node;
}
function technicalDetails(value, title = "执行与来源详情") {
  const detail = element("details");
  detail.append(
    element("summary", title),
    element("pre", JSON.stringify(value, null, 2)),
  );
  return detail;
}
function skillBody(content) {
  return content.replace(/^## SKILL\.md\s+---\r?\n[\s\S]*?\r?\n---\r?\n/, "");
}
function activityDetail(activity) {
  ++detailGeneration;
  const details = activity.details;
  $("detail-body").replaceChildren(element("p", activity.purpose));
  if (details.content || details.text)
    $("detail-body").append(
      markdownNode(
        activity.kind === "skill"
          ? skillBody(details.content)
          : details.content || details.text,
      ),
    );
  $("detail-body").append(technicalDetails(activity));
  $("detail-title").textContent = activity.title;
  $("detail-kicker").textContent =
    activity.kind === "skill" ? "实际采用的 Skill" : "调查活动";
  openDialog("detail-dialog");
}
function evidenceData(id) {
  if (!evidenceCache.has(id)) evidenceCache.set(id, evidencePage(id, 0));
  return evidenceCache.get(id);
}
async function evidencePage(id, offset) {
  let limit = 50;
  for (;;) {
    try {
      return await client.call("get_evidence", {
        evidence_id: id,
        offset,
        limit,
      });
    } catch (failure) {
      if (failure.code !== "RESULT_PAGE_LIMIT" || limit === 1) throw failure;
      limit = Math.max(1, Math.floor(limit / 2));
    }
  }
}
function evidenceTable(data, maxRows, offset = null) {
  const wrap = element("div");
  wrap.className = "table-wrap";
  const table = element("table"),
    head = element("tr");
  for (const field of data.fields)
    head.append(element("th", field.label || field.name));
  if (offset !== null) head.append(element("th", "关注点"));
  const thead = element("thead");
  thead.append(head);
  table.append(thead);
  const body = element("tbody");
  for (const [index, row] of data.rows.slice(0, maxRows).entries()) {
    const tr = element("tr");
    for (const value of row)
      tr.append(element("td", value === null ? "NULL" : String(value.value)));
    if (offset !== null) {
      const cell = element("td"),
        button = element("button", "关注此行");
      button.dataset.selectEvidenceRow = offset + index;
      const owner = identity.id,
        generation = projection.generation,
        request = {
          request_id: crypto.randomUUID(),
          evidence_id: data.evidence_id,
          rows: [offset + index],
        };
      button.onclick = async () => {
        button.disabled = true;
        try {
          const saved = await client.call("save_selection", request);
          const binding = await sourceCall("selection", {
            selection_id: saved.selection_id,
          });
          if (owner !== identity?.id || generation !== projection.generation)
            return;
          selected = binding;
          drawSelection();
          rememberComposer();
          closeDialog("detail-dialog");
          $("prompt").focus();
        } catch (failure) {
          if (owner !== identity?.id || generation !== projection.generation)
            return;
          button.textContent = "按原请求重试";
          button.title = failure.message;
          error(failure);
        } finally {
          button.disabled = false;
        }
      };
      cell.append(button);
      tr.append(cell);
    }
    body.append(tr);
  }
  table.append(body);
  wrap.append(table);
  return wrap;
}
async function openEvidence(id) {
  const generation = ++detailGeneration,
    owner = identity.id;
  $("detail-title").textContent = "证据详情";
  $("detail-kicker").textContent = "已保存的调查依据";
  $("detail-body").replaceChildren(element("p", "读取证据…"));
  openDialog("detail-dialog");
  const data = await evidenceData(id);
  if (generation !== detailGeneration || owner !== identity?.id) return;
  $("detail-body").replaceChildren(
    element("h3", data.title || "保存数据"),
    element(
      "p",
      `共 ${data.total_rows} 行 · 当前展示 ${data.rows.length} 行 · NULL 保留为未知`,
    ),
  );
  if (data.fields?.length) {
    const pageHost = element("div"),
      controls = element("div"),
      previous = element("button", "上一页"),
      next = element("button", "下一页"),
      label = element("span");
    controls.className = "table-controls";
    controls.append(previous, label, next);
    $("detail-body").append(pageHost, controls);
    let offset = 0,
      current = data;
    const history = [];
    const draw = () => {
      pageHost.replaceChildren(
        evidenceTable(current, current.rows.length, offset),
      );
      label.textContent = current.rows.length
        ? `${offset + 1}–${offset + current.rows.length} / ${current.total_rows}`
        : "没有数据行";
      previous.disabled = history.length === 0;
      next.disabled = !current.has_more;
    };
    const load = async (back) => {
      previous.disabled = next.disabled = true;
      const nextOffset = back ? history.at(-1) : offset + current.rows.length;
      try {
        const page = await evidencePage(id, nextOffset);
        if (generation !== detailGeneration || owner !== identity?.id) return;
        if (back) history.pop();
        else history.push(offset);
        current = page;
        offset = nextOffset;
        draw();
      } catch (failure) {
        if (generation === detailGeneration && owner === identity?.id) {
          error(failure);
          draw();
        }
      }
    };
    previous.onclick = () => load(true);
    next.onclick = () => load(false);
    draw();
  }
  $("detail-body").append(
    technicalDetails(data.basis, "来源、查询、关联与覆盖范围"),
    technicalDetails(
      {
        evidence_id: id,
        saved_at_ms: data.saved_at_ms,
        content_sha256: data.content_sha256,
        field_lineage: data.field_lineage,
      },
      "保存时间与证据身份",
    ),
  );
  const explore = element("button", "探索这份证据");
  explore.onclick = () =>
    openEvidenceExplorer(
      id,
      client,
      (body) => sourceCall("evidence/compute", body),
      {},
    ).catch(error);
  $("detail-body").append(explore);
}
function referenceButton(reference) {
  const button = element(
    "button",
    reference.kind === "report_id" ? "打开已保存报告" : "查看证据",
  );
  button.className = "reference-button";
  button.dataset[reference.kind === "report_id" ? "reportId" : "evidenceId"] =
    reference.id;
  if (reference.revision) button.dataset.revision = reference.revision;
  button.onclick = () =>
    (reference.kind === "report_id"
      ? openReport(reference.id, reference.revision)
      : openEvidence(reference.id)
    ).catch(error);
  return button;
}
function activityNode(activity) {
  const node = element("article");
  node.className = "activity";
  node.dataset.activityId = activity.activity_id;
  node.dataset.kind = activity.kind;
  if (activity.kind === "control")
    node.dataset.applicationStatus = activity.details.application_status || "";
  node.dataset.state = activity.status;
  const details = activity.details,
    heading = element("div");
  heading.className = "activity-heading";
  heading.append(
    element("strong", toolLabel[details.tool] || activity.title),
    element(
      "small",
      (stateLabel[activity.status] || activity.status) +
        (activity.duration_ms
          ? " · " + (activity.duration_ms / 1000).toFixed(1) + "s"
          : ""),
    ),
  );
  node.append(heading);
  if (activity.kind !== "tool" && activity.purpose)
    node.append(element("p", activity.purpose));
  const publicText =
    activity.kind === "control" && details.message_id
      ? projection.snapshot.messages.find(
          (m) => m.message_id === details.message_id,
        )?.text
      : details.text;
  if (publicText) node.append(markdownNode(publicText));
  if (details.failure_code)
    node.append(element("p", "执行失败：" + details.failure_code));
  if (activity.kind === "skill") {
    const chip = element("button", "查看 " + activity.title + " · 已采用");
    chip.className = "skill-chip";
    chip.onclick = () => activityDetail(activity);
    node.append(chip);
  } else {
    const button = element("button", "查看步骤详情");
    button.className = "text-button";
    button.onclick = () => activityDetail(activity);
    node.append(button);
  }
  for (const reference of activity.references.filter((ref) =>
    ["evidence_id", "report_id"].includes(ref.kind),
  )) {
    node.append(referenceButton(reference));
    if (activity.kind !== "evidence" || reference.kind !== "evidence_id")
      continue;
    const preview = element("div");
    preview.className = "evidence-preview";
    preview.dataset.evidenceId = reference.id;
    preview.append(element("p", "读取已保存证据…"));
    node.append(preview);
    const generation = projection.generation;
    evidenceData(reference.id)
      .then((data) => {
        if (generation !== projection.generation) return;
        preview.replaceChildren(
          element("h3", data.title || "数据证据"),
          element(
            "p",
            `共 ${data.total_rows} 行 · 预览前 ${Math.min(5, data.rows.length)} 行`,
          ),
        );
        if (data.fields) preview.append(evidenceTable(data, 5));
      })
      .catch((failure) => {
        if (generation === projection.generation)
          preview.replaceChildren(
            element("p", "证据读取失败：" + failure.message),
          );
      });
  }
  return node;
}
function syncTimeline(session) {
  const nodes = [],
    keys = new Set();
  const add = (key, stamp, make) => {
    keys.add(key);
    let record = timelineNodes.get(key);
    if (!record || record.stamp !== stamp) {
      record = { stamp, node: make() };
      timelineNodes.set(key, record);
    }
    nodes.push(record.node);
  };
  const items = activities.items,
    controlled = new Set(
      items
        .filter((a) => a.kind === "control")
        .map((a) => a.details.message_id),
    );
  const runs = [...new Set(session.messages.map((message) => message.run_id))];
  for (const run of runs) {
    const messages = session.messages.filter(
      (message) => message.run_id === run,
    );
    for (const message of messages.filter(
      (message) => !controlled.has(message.message_id),
    )) {
      add("message:" + message.message_id, JSON.stringify(message), () => {
        const node = element("article");
        node.className = "message user";
        node.append(
          element(
            "small",
            message.application_status === "accepted"
              ? "你的补充 · 待应用"
              : message.application_status === "rejected"
                ? "你的补充 · 未应用"
                : "你的问题",
          ),
          element("div", message.text),
        );
        return node;
      });
    }
    const answers = messages.filter((message) => message.answer);
    for (const activity of items.filter((item) => item.run_id === run)) {
      if (
        activity.details.category === "public_output" &&
        answers.some((m) => m.answer.trim() === activity.details.text.trim())
      )
        continue;
      add("activity:" + activity.activity_id, JSON.stringify(activity), () =>
        activityNode(activity),
      );
    }
    for (const message of answers)
      add("answer:" + message.message_id, message.answer, () => {
        const node = element("article");
        node.className = "message agent-answer";
        node.append(
          element("small", "诊断 Agent"),
          markdownNode(message.answer),
        );
        return node;
      });
  }
  for (const artifact of session.artifacts.filter(
    (a) => a.kind === "report_id",
  ))
    add("report:" + artifact.id + ":" + artifact.revision, "", () =>
      referenceButton(artifact),
    );
  const visible = [];
  for (let i = 0; i < nodes.length;) {
    if (nodes[i].dataset.kind !== "tool") {
      visible.push(nodes[i++]);
      continue;
    }
    const steps = [];
    while (i < nodes.length && nodes[i].dataset.kind === "tool")
      steps.push(nodes[i++]);
    const key = "group:" + steps[0].dataset.activityId;
    keys.add(key);
    let group = timelineNodes.get(key)?.node;
    if (!group) {
      group = element("details");
      group.className = "tool-group";
      group.append(element("summary"), element("div"));
      timelineNodes.set(key, { node: group });
    }
    const unfinished = steps.find((n) =>
      ["running", "queued"].includes(n.dataset.state),
    );
    const failed = steps.find((n) =>
      ["failed", "interrupted", "cancelled"].includes(n.dataset.state),
    );
    const summary = group.firstChild;
    summary.textContent =
      (unfinished || failed || steps[0]).querySelector("strong").textContent +
      ` · ${steps.length} 个数据操作 · ` +
      (unfinished
        ? stateLabel[unfinished.dataset.state]
        : failed
          ? stateLabel[failed.dataset.state]
          : "已完成");
    const body = group.lastChild;
    for (let j = 0; j < steps.length; j++)
      if (body.children[j] !== steps[j])
        body.insertBefore(steps[j], body.children[j] || null);
    while (body.children.length > steps.length) body.lastChild.remove();
    visible.push(group);
  }
  const host = $("messages");
  for (let i = 0; i < visible.length; i++)
    if (host.children[i] !== visible[i])
      host.insertBefore(visible[i], host.children[i] || null);
  while (host.children.length > visible.length) host.lastChild.remove();
  for (const key of timelineNodes.keys())
    if (!keys.has(key)) timelineNodes.delete(key);
}
async function loadActivities(generation) {
  const sid = projection.id;
  let after = 0;
  const loaded = [];
  do {
    const page = await agent(
      `/sessions/${sid}/activities?after=${after}&limit=100`,
    );
    if (generation !== projection.generation) return;
    loaded.push(...page.items);
    after = page.next_cursor;
  } while (after !== null);
  activities.merge(loaded);
}
async function loadReports(generation) {
  const more = $("more-reports");
  more.disabled = true;
  try {
    const page = await client.call("list_artifacts", {
      kind: "report",
      offset: reportOffset,
      limit: 20,
    });
    if (generation !== listGeneration) return;
    for (const item of page.items) {
      const button = element("button");
      button.dataset.reportId = item.report_id;
      button.dataset.revision = item.revision;
      button.append(
        element("span", item.title),
        element(
          "small",
          `修订 ${item.revision} · ${new Date(item.saved_at_ms).toLocaleString()}`,
        ),
      );
      button.title = `${item.title} · 修订 ${item.revision}`;
      button.onclick = () =>
        openReport(item.report_id, item.revision).catch(error);
      $("reports").append(button);
    }
    reportOffset += page.items.length;
    more.hidden = !page.has_more;
  } catch (failure) {
    if (generation === listGeneration)
      error("报告列表读取失败：" + failure.message);
  } finally {
    if (generation === listGeneration) more.disabled = false;
  }
}
async function loadSessions(generation) {
  const more = $("more-sessions");
  more.disabled = true;
  try {
    const page = await agent(
      `/sessions?limit=20&after=${encodeURIComponent(sessionCursor)}`,
    );
    if (generation !== listGeneration) return;
    for (const session of page.items) {
      const title = session.messages[0]?.text || "调查";
      const button = element("button");
      button.dataset.sessionId = session.session_id;
      button.append(
        element("span", title),
        element(
          "small",
          (stateLabel[session.state] || session.state) +
            " · " +
            new Date(session.created_at * 1000).toLocaleString(),
        ),
      );
      button.title = title;
      button.setAttribute(
        "aria-current",
        String(session.session_id === projection.id),
      );
      button.onclick = () => openSession(session.session_id).catch(error);
      $("sessions").append(button);
    }
    sessionCursor = page.next_cursor;
    more.hidden = sessionCursor === null;
  } catch (failure) {
    if (generation === listGeneration)
      $("sessions").append(element("p", "Agent 不可用；已保存报告仍可阅读。"));
  } finally {
    if (generation === listGeneration) more.disabled = false;
  }
}
async function lists() {
  if (!client) return;
  const generation = ++listGeneration;
  reportOffset = 0;
  sessionCursor = "";
  $("reports").replaceChildren();
  $("sessions").replaceChildren();
  $("more-reports").hidden = $("more-sessions").hidden = true;
  await Promise.all([loadReports(generation), loadSessions(generation)]);
}
$("more-reports").onclick = () => loadReports(listGeneration);
$("more-sessions").onclick = () => loadSessions(listGeneration);
async function ensureSourceCatalog() {
  if (sourceCatalog) return sourceCatalog;
  const generation = connectionGeneration;
  sourceCatalog = (async () => {
    try {
      const loaded = await loadSourceCatalog((args) =>
        sourceCall("sources", args),
      );
      if (generation !== connectionGeneration) return;
      sources = loaded;
      $("source").replaceChildren(
        element("option", "可直接提问，或选择关注来源"),
      );
      $("source").firstChild.value = "";
      for (const source of sources) {
        if (!["database_table", "dataframe"].includes(source.kind)) continue;
        const option = element(
          "option",
          source.locator?.table
            ? `${source.locator.name} · ${source.locator.table}`
            : source.name,
        );
        option.value = source.source_ref.source_id;
        $("source").append(option);
      }
      $("source").value =
        projection.snapshot?.context.source_bindings[0]?.source_ref.source_id ||
        "";
      $("source").disabled = sources.length === 0 || !!projection.id;
    } catch (failure) {
      if (generation === connectionGeneration) sourceCatalog = null;
      throw failure;
    }
  })();
  return sourceCatalog;
}
$("source-options").addEventListener("toggle", () => {
  if ($("source-options").open && client) ensureSourceCatalog().catch(error);
});
$("refresh").onclick = () => lists().catch(error);
$("connect").onsubmit = async (event) => {
  event.preventDefault();
  const form = event.target.elements;
  const submit = $("connect").querySelector("button.primary");
  submit.disabled = true;
  submit.textContent = "正在登录…";
  for (const button of connectionButtons) button.disabled = true;
  $("connect-error").textContent = "";
  try {
    await jsonRequest("/workspace/login", {
      principal: form.principal.value,
      secret: form.secret.value,
    });
    form.secret.value = "";
    await bootstrap();
    $("connect-dialog").close();
  } catch (e) {
    $("connect-error").textContent = e.message;
  } finally {
    form.secret.value = "";
    submit.disabled = false;
    submit.textContent = "登录";
    for (const button of connectionButtons) button.disabled = false;
  }
};
$("refresh-connection").onclick = () =>
  bootstrap().catch((failure) => {
    $("connect-error").textContent = failure.message;
  });
$("logout").onclick = async () => {
  try {
    await jsonRequest("/workspace/logout", {});
    ++connectionGeneration;
    incoming = null;
    showAuthentication({ auth_state: "login_required" });
    $("connect-dialog").close();
  } catch (failure) {
    $("connect-error").textContent = failure.message;
  }
};

async function sourceChanged() {
  context = context
    ? {
        ...(context.domain_id ? { domain_id: context.domain_id } : {}),
        ...(context.focus ? { focus: context.focus } : {}),
      }
    : null;
  descriptor = null;
  selected = null;
  $("selected").hidden = true;
  const generation = ++sourceChanged.generation;
  $("run").replaceChildren(element("option", "请选择来源"));
  $("run").firstChild.value = "";
  $("run").disabled = true;
  const value = $("source").value;
  const choice = sources.find((s) => s.source_ref.source_id === value);
  if (!choice) {
    rememberComposer();
    return;
  }
  const observed = await sourceCall("describe", {
    source_ref: choice.source_ref,
  });
  if (generation !== sourceChanged.generation) return;
  descriptor = observed;
  $("run").replaceChildren();
  const runField = descriptor.description.fields?.find(
    (f) => f.name === "__npm_run_id",
  );
  if (!runField) {
    buildContext();
    return;
  }
  const data = await sourceCall("runs", { source_ref: choice.source_ref });
  if (generation !== sourceChanged.generation) return;
  for (const row of data.rows) {
    const option = element("option", row[0]?.value || "NULL");
    option.value = row[0]?.value || "";
    $("run").append(option);
  }
  $("run").disabled = data.rows.length === 0;
  buildContext();
}
sourceChanged.generation = 0;
$("source").onchange = () => sourceChanged().catch(error);
$("run").onchange = () => buildContext();
function buildContext(filters = [], useRun = true) {
  if (!descriptor) {
    context = null;
    return;
  }
  const runField = descriptor.description.fields?.find(
    (f) => f.name === "__npm_run_id",
  );
  const constraints = structuredClone(filters);
  if (useRun && runField && $("run").value)
    constraints.push({
      fid: runField.field_id,
      rule: { type: "comparison", op: "eq", value: $("run").value },
    });
  context = {
    ...context,
    handoffs: [
      {
        source_ref: descriptor.source_ref,
        role: "focus",
        filters: constraints,
      },
    ],
  };
  rememberComposer();
  $("scope-details").textContent = JSON.stringify(context.handoffs, null, 2);
  $("scope-description").textContent =
    `${descriptor.locator?.table || descriptor.name}${useRun && runField && $("run").value ? " · 运行 " + $("run").value : ""} · ${constraints.length} 个固定筛选；调查仍可发现相关来源。`;
}
async function acceptHandoff() {
  await ensureSourceCatalog();
  if (active(projection.snapshot)) {
    $("handoff").replaceChildren(
      element("p", "当前调查仍在执行；请取消或等待完成，再核对探索范围。"),
    );
    const retry = element("button", "重新核对探索上下文");
    retry.onclick = () => acceptHandoff().catch(error);
    $("handoff").append(retry);
    return;
  }
  const match = sources.filter((s) =>
    sameLocator(s.locator, incoming.source.access_locator),
  );
  if (match.length !== 1)
    throw Error("探索来源不在当前授权内，或身份不唯一；原上下文已保留");
  $("source").value = match[0].source_ref.source_id;
  const verified = await sourceCall("handoff", {
    source_id: incoming.source.source_id,
    schema_revision: incoming.source.schema_revision,
    source_ref: match[0].source_ref,
  });
  incoming = { ...incoming, source: verified.source };
  await sourceChanged();
  const conversion = convertHandoff(incoming, descriptor);
  const box = $("handoff");
  box.replaceChildren();
  box.append(
    element(
      "p",
      "探索图形与筛选已核对。此结果尚未作为可信证据保存，开始调查将生成新观测。",
    ),
  );
  const detail = element("details");
  detail.append(
    element("summary", "核对交接范围"),
    element("pre", JSON.stringify(conversion.workflow, null, 2)),
  );
  box.append(detail);
  const confirm = element("button", "确认范围并生成新观测");
  confirm.type = "button";
  confirm.onclick = () => {
    buildContext(conversion.filters, false);
    Object.assign(context.handoffs[0], {
      revision: conversion.handoff_revision,
      workflow: conversion.workflow,
      limit: conversion.limit,
      offset: conversion.offset,
      chart: conversion.chart,
    });
    rememberComposer();
    confirm.disabled = true;
    confirm.textContent = "已确认；请输入诊断问题";
    closeDialog("scope-dialog");
    $("prompt").focus();
  };
  box.append(confirm);
  context = null;
  $("scope-dialog").querySelector("details").open = true;
  openDialog("scope-dialog");
}

function drawSession(session) {
  if (!scopeEdited) context = session.context;
  const focus = session.context.focus;
  $("scope-button").querySelector("span").textContent =
    [
      focus.time?.description,
      ...focus.entities.map((entity) => entity.description || entity.name),
    ]
      .filter(Boolean)
      .join(" · ") ||
    bootstrapState.domains.find(
      (d) => d.domain_id === session.context.domain_id,
    )?.label ||
    "调查范围";
  $("welcome").hidden = true;
  $("session-title").textContent = session.messages[0]?.text || "调查";
  $("source").disabled = true;
  $("run").disabled = true;
  syncTimeline(session);
  $("run-status").textContent = stateLabel[session.state] || session.state;
  $("run-status").dataset.state = session.state;
  $("cancel").disabled =
    !active(session) && !["paused", "waiting_input"].includes(session.state);
  $("pause").disabled =
    !["queued", "running", "paused"].includes(session.state) ||
    !!session.pending_input;
  $("pause").textContent =
    session.state === "paused"
      ? "继续调查"
      : session.state === "pausing"
        ? "正在暂停"
        : "暂停";
  $("send").disabled = session.state === "cancelling";
  $("send").textContent = ["interrupted", "authorization_required"].includes(
    session.state,
  )
    ? "明确继续"
    : active(session)
      ? "补充线索"
      : "发送";
  $("report-button").disabled =
    !bootstrapState.capabilities.includes("investigate") || active(session);
  $("skill-count").textContent = Object.keys(
    session.adopted_skills || {},
  ).length;
  $("usage").textContent =
    `${session.usage.tool_calls || 0} 次工具调用 · ${session.usage.estimated_usd == null ? "费用待核对" : "估算 $" + session.usage.estimated_usd.toFixed(4)}`;
  if (session.error) error(session.error);
  const pendingQuestion = $("pending-question");
  pendingQuestion.hidden = !session.pending_input;
  if (session.pending_input) {
    const question = session.pending_input;
    if (pendingQuestion.dataset.question !== question.question_id) {
      pendingQuestion.dataset.question = question.question_id;
      pendingQuestion.replaceChildren(
        element("strong", question.text),
        element("p", question.reason),
      );
      for (const option of question.options) {
        const button = element("button", option);
        button.onclick = () => {
          $("prompt").value = option;
          rememberComposer();
          $("prompt").focus();
        };
        pendingQuestion.append(button);
      }
    }
  }
}
async function openSession(id) {
  rememberComposer();
  for (const dialog of ["detail-dialog", "report-dialog", "scope-dialog"])
    closeDialog(dialog);
  ++detailGeneration;
  $("history-backdrop").hidden = true;
  document.body.classList.remove("sidebar-open");
  ++sourceChanged.generation;
  const generation = projection.select(id);
  $("send").disabled = $("pause").disabled = $("cancel").disabled = true;
  $("scope-button").disabled = $("report-button").disabled = true;
  delete $("run-status").dataset.state;
  $("run-status").textContent = "正在读取调查…";
  presentation.reset();
  activities.reset();
  timelineNodes.clear();
  restoreComposer(id);
  sessionStorage.setItem(storageKey("session"), id);
  sendParent("diagnosis-session", { session_id: id });
  let snapshot;
  try {
    snapshot = await agent("/sessions/" + id);
  } catch (failure) {
    if (generation === projection.generation) {
      $("run-status").textContent = "读取调查失败，请重新选择历史记录";
      error(failure);
    }
    return;
  }
  if (!projection.apply({ snapshot }, generation)) return;
  const creating = notebook.read(null).pending;
  if (
    creating?.path === "/sessions" &&
    snapshot.messages[0]?.request_id === creating.body.request_id
  ) {
    notebook.acknowledge(null, creating, id);
    restoreComposer(id);
  }
  await loadActivities(generation);
  if (generation !== projection.generation) return;
  $("scope-button").disabled = false;
  if (!scopeEdited) context = snapshot.context;
  else context = { ...snapshot.context, ...context };
  drawSession(snapshot);
  const bindings = context.source_bindings;
  $("source").value = bindings[0]?.source_ref.source_id || "";
  $("run").replaceChildren();
  $("scope-description").textContent = bindings.length
    ? bindings
        .map((binding) => {
          const source = sources.find(
            (s) => s.source_ref.source_id === binding.source_ref.source_id,
          );
          return `${source?.locator?.table || "会话保存的来源"} · ${binding.role} · ${binding.constraints.length} 个固定筛选`;
        })
        .join("；")
    : "从问题出发，调查当前授权数据域。";
  $("scope-details").textContent = JSON.stringify(bindings, null, 2);
  poll(generation);
}
let reportGeneration = 0;
async function poll(generation) {
  if (polling === generation) return;
  polling = generation;
  try {
    while (generation === projection.generation && projection.id) {
      try {
        let page;
        try {
          page = await agent(
            `/sessions/${projection.id}/events?after=${projection.cursor}`,
          );
        } catch (e) {
          if (e.code !== "RESYNC_REQUIRED") throw e;
          presentation.reset();
          activities.reset();
          await loadActivities(generation);
          page = { snapshot: e.snapshot, events: [] };
        }
        if (!projection.apply(page, generation)) return;
        presentation.apply(page);
        activities.apply(page.events || []);
        $("streaming").textContent = presentation.partial;
        $("progress").replaceChildren(
          ...presentation.tools.map((text) => element("li", text)),
        );
        if ($("run-status").dataset.connection === "retrying") error("");
        delete $("run-status").dataset.connection;
        drawSession(page.snapshot);
        if (!active(page.snapshot)) {
          await lists();
          return;
        }
      } catch (e) {
        if (generation !== projection.generation) return;
        if (e.status >= 400 && e.status < 500) {
          $("run-status").textContent = "调查暂不可访问，请重新选择历史记录";
          $("send").disabled =
            $("pause").disabled =
            $("cancel").disabled =
              true;
          error(e);
          return;
        }
        $("run-status").textContent = "连接中断，正在重连";
        $("run-status").dataset.connection = "retrying";
        error(e);
      }
      await new Promise((r) => setTimeout(r, 700));
    }
  } finally {
    if (polling === generation) polling = false;
  }
}
$("new").onclick = () => {
  rememberComposer();
  for (const dialog of ["detail-dialog", "report-dialog", "scope-dialog"])
    closeDialog(dialog);
  ++detailGeneration;
  ++sourceChanged.generation;
  projection.select(null);
  incoming = null;
  $("scope-button").disabled = false;
  presentation.reset();
  activities.reset();
  $("streaming").textContent = "";
  $("progress").replaceChildren();
  ++reportGeneration;
  view?.dispose();
  view = null;
  report = null;
  $("report-view").replaceChildren();
  $("canvas-tools").replaceChildren();
  if (identity) sessionStorage.removeItem(storageKey("session"));
  timelineNodes.clear();
  $("welcome").hidden = false;
  $("session-title").textContent = "新建调查";
  $("skill-count").textContent = "0";
  $("report-button").disabled = true;
  $("pending-question").hidden = true;
  $("messages").replaceChildren();
  $("run-status").textContent = "";
  delete $("run-status").dataset.state;
  $("usage").textContent = "调查过程中可以随时补充信息";
  $("pause").disabled = $("cancel").disabled = true;
  $("send").disabled = false;
  $("send").textContent = "开始调查";
  $("source").disabled = $("source").options.length <= 1;
  if (notebook) restoreComposer(null);
  else {
    selected = context = null;
    $("prompt").value = "";
    drawSelection();
  }
  $("source").value = "";
  $("run").replaceChildren(element("option", "按需选择关注来源"));
  $("run").disabled = true;
  $("scope-button").querySelector("span").textContent =
    bootstrapState?.domains[0]?.label || "调查范围";
  $("history-backdrop").hidden = true;
  document.body.classList.remove("sidebar-open");
  $("prompt").focus();
};
document.querySelectorAll("[data-starter]").forEach((button) => {
  button.onclick = () => {
    $("prompt").value = button.dataset.starter;
    rememberComposer();
    $("prompt").focus();
  };
});
function toggleHistory() {
  if (matchMedia("(max-width:760px)").matches) {
    document.body.classList.toggle("sidebar-open");
    $("history-backdrop").hidden =
      !document.body.classList.contains("sidebar-open");
  } else document.body.classList.toggle("sidebar-collapsed");
  $("sidebar-toggle").setAttribute(
    "aria-expanded",
    String(
      matchMedia("(max-width:760px)").matches
        ? document.body.classList.contains("sidebar-open")
        : !document.body.classList.contains("sidebar-collapsed"),
    ),
  );
}
$("sidebar-toggle").onclick = toggleHistory;
$("history-backdrop").onclick = toggleHistory;
async function openSkills() {
  if (!client) return openDialog("connect-dialog");
  const generation = ++detailGeneration,
    owner = identity.id,
    sid = projection.id;
  const query = sid ? "?session_id=" + encodeURIComponent(sid) : "";
  $("detail-title").textContent = "Skill 库";
  $("detail-kicker").textContent = "已安装的调查方法";
  $("detail-body").replaceChildren(element("p", "读取方法目录…"));
  openDialog("detail-dialog");
  const result = await agent("/skills" + query);
  if (generation !== detailGeneration || owner !== identity?.id) return;
  $("detail-body").replaceChildren();
  for (const skill of result.items) {
    const card = element("button");
    card.className = "skill-card";
    card.dataset.skillId = skill.skill_id;
    const status = !skill.available
      ? "缺少所需能力"
      : skill.applicability_state === "ready"
        ? "适用于当前范围"
        : skill.applicability_state === "needs_description"
          ? "待发现并核对相关来源"
          : "不适用于当前范围";
    card.append(
      element("strong", skill.name),
      element("p", skill.description),
      element("small", status),
    );
    card.onclick = async () => {
      try {
        const detail = await agent(
          "/skills/" + encodeURIComponent(skill.skill_id) + query,
        );
        if (generation !== detailGeneration || owner !== identity?.id) return;
        $("detail-title").textContent = detail.name;
        $("detail-body").replaceChildren(
          element("p", status),
          markdownNode(skillBody(detail.content)),
        );
      } catch (failure) {
        error(failure);
      }
    };
    $("detail-body").append(card);
  }
}
$("skills-button").onclick = $("skills-library").onclick = () =>
  openSkills().catch(error);
$("scope-button").onclick = () => {
  if (!identity) return openDialog("connect-dialog");
  $("scope-domain").disabled = !!projection.id;
  if (context?.domain_id) $("scope-domain").value = context.domain_id;
  $("scope-time").value = context?.focus?.time?.description || "";
  $("scope-entities").value = (context?.focus?.entities || [])
    .map((entity) => entity.description || entity.name)
    .join("；");
  openDialog("scope-dialog");
};
$("scope-close").onclick = () => closeDialog("scope-dialog");
$("scope-apply").onclick = () => {
  const domain = $("scope-domain").value,
    time = $("scope-time").value.trim(),
    entity = $("scope-entities").value.trim();
  const focus = {
    ...(context?.focus || {}),
    time: time ? { description: time } : null,
    entities: entity ? [{ description: entity }] : [],
  };
  context = {
    ...(projection.id ? { domain_id: context.domain_id } : context || {}),
    ...(domain ? { domain_id: domain } : {}),
    focus,
  };
  scopeEdited = true;
  rememberComposer();
  $("scope-button").querySelector("span").textContent =
    [time, entity].filter(Boolean).join(" · ") ||
    $("scope-domain").selectedOptions[0]?.textContent ||
    "调查范围";
  closeDialog("scope-dialog");
  if (projection.id)
    submitQuestion(
      "调整关注范围：" +
        ([time, entity].filter(Boolean).join("；") || "清除时间与对象关注点"),
    ).catch(error);
};
$("detail-close").onclick = () => closeDialog("detail-dialog");
$("detail-dialog").addEventListener("close", () => {
  ++detailGeneration;
});
$("report-close").onclick = () => closeDialog("report-dialog");
$("resume-draft").onclick = () => {
  openDialog("report-dialog");
  $("report-editor").scrollIntoView({ block: "start" });
};
$("report-button").onclick = () =>
  submitQuestion(
    "请根据当前调查和已保存证据生成报告，区分事实、候选解释、反证和信息缺口。",
  ).catch(error);
$("prompt").addEventListener("keydown", (event) => {
  if (event.key === "Enter" && !event.shiftKey && !event.isComposing) {
    event.preventDefault();
    $("question").requestSubmit();
  }
});
async function submitPending() {
  if (!identity) return openDialog("connect-dialog");
  rememberComposer();
  const owner = identity.id,
    request = pending,
    book = notebook,
    sid = composeId,
    generation = projection.generation,
    connection = connectionGeneration;
  $("retry").hidden = true;
  try {
    const result = await agent(request.path, request.body);
    const accepted = book.acknowledge(sid, request, result.session.session_id);
    if (identity?.id !== owner || connection !== connectionGeneration) return;
    if (accepted && generation === projection.generation) {
      restoreComposer(result.session.session_id);
      await openSession(result.session.session_id);
    }
    await lists();
  } catch (failure) {
    if (
      identity?.id !== owner ||
      connection !== connectionGeneration ||
      generation !== projection.generation
    )
      return;
    error(failure);
    $("retry").hidden = false;
    $("discard-request").hidden = !(
      failure.status >= 400 &&
      failure.status < 500 &&
      !["REQUEST_CONFLICT", "SESSION_BUSY"].includes(failure.code)
    );
  }
}
$("retry").onclick = submitPending;
$("discard-request").onclick = () => {
  pending = null;
  rememberComposer();
  $("retry").hidden = true;
  $("discard-request").hidden = true;
  error("已明确放弃被拒绝的请求，请修正后重新发送。");
};
$("question").onsubmit = async (event) => {
  event.preventDefault();
  await submitQuestion($("prompt").value);
};
async function submitQuestion(text) {
  text = text.trim();
  if (!text) return;
  if (!client) {
    $("connect-dialog").showModal();
    return;
  }
  if (!bootstrapState.capabilities.includes("investigate")) {
    error("Agent 当前不可用，请在连接状态中重新检查。已保存报告仍可阅读。");
    return;
  }
  if (pending) {
    error("存在发送结果未知的请求，请先按原请求重试。");
    return;
  }
  if (projection.id && !projection.snapshot) {
    error("请等待当前调查读取完成后再发送。");
    return;
  }
  if (incoming && !context) {
    error("请先确认探索交接范围。");
    return;
  }
  const state = projection.snapshot?.state;
  const action =
    ["interrupted", "authorization_required"].includes(state) ||
    (state === "paused" && projection.snapshot.pending_input)
      ? "continue"
      : "messages";
  let requestContext;
  try {
    requestContext = selected
      ? {
          ...(!projection.id ? context : {}),
          ...selectedContext(context, selected),
        }
      : projection.id && !scopeEdited
        ? undefined
        : context || {};
  } catch (e) {
    error(e);
    return;
  }
  const body = {
    request_id: crypto.randomUUID(),
    text,
    context: requestContext,
    ...(projection.id
      ? { expected_context_revision: projection.snapshot.context_revision }
      : {}),
    ...(projection.snapshot?.pending_input
      ? { reply_to_question_id: projection.snapshot.pending_input.question_id }
      : {}),
  };
  pending = {
    path: projection.id ? `/sessions/${projection.id}/${action}` : "/sessions",
    body,
    inputText: text === $("prompt").value.trim() ? $("prompt").value : null,
    contextDraft: editableContext(),
  };
  rememberComposer();
  await submitPending();
}
async function sendControl(action) {
  const owner = identity.id,
    generation = projection.generation,
    connection = connectionGeneration,
    book = notebook,
    sid = composeId;
  try {
    if (controlPending && action && controlPending.action !== action)
      throw Error("请先重试未确认的控制请求。");
    if (!controlPending) {
      controlPending = {
        sid,
        action,
        body: {
          request_id: crypto.randomUUID(),
          expected_context_revision: projection.snapshot.context_revision,
          ...(action === "continue" ? { text: "继续调查" } : {}),
        },
      };
      rememberComposer();
    }
    const request = controlPending;
    await agent(`/sessions/${sid}/${request.action}`, request.body);
    if (book.read(sid).control?.body.request_id === request.body.request_id)
      book.update(sid, { control: null });
    if (
      identity?.id !== owner ||
      connection !== connectionGeneration ||
      generation !== projection.generation
    )
      return;
    controlPending = null;
    $("retry-control").hidden = true;
    // Opening the returned snapshot also advances the generation so a terminal
    // poll finishing its list refresh cannot suppress the resumed run's poll.
    await openSession(sid);
  } catch (failure) {
    if (
      identity?.id !== owner ||
      connection !== connectionGeneration ||
      generation !== projection.generation
    )
      return;
    error(failure);
    $("retry-control").hidden = !controlPending;
  }
}
$("retry-control").hidden = !controlPending;
$("retry-control").onclick = () => sendControl();
$("cancel").onclick = () => sendControl("cancel");
$("pause").onclick = () =>
  sendControl(projection.snapshot.state === "paused" ? "continue" : "pause");
$("clear-selection").onclick = () => {
  selected = null;
  drawSelection();
  rememberComposer();
};
async function openReport(id, revision, generation = projection.generation) {
  openDialog("report-dialog");
  const request = ++reportGeneration;
  const loaded = await client.call("get_report", {
    report_id: id,
    ...(revision ? { revision } : {}),
  });
  if (generation !== projection.generation || request !== reportGeneration)
    return;
  const canvas = element("div");
  canvas.style.width = Math.max(320, $("report-view").clientWidth) + "px";
  const rendered = await renderReport(canvas, loaded, client, {
    onSelection: async (selection, evidence) => {
      const binding = await sourceCall("selection", {
        selection_id: selection.selection_id,
      });
      if (generation !== projection.generation || request !== reportGeneration)
        return;
      selected = binding;
      rememberComposer();
      $("selected").hidden = false;
      $("selected").querySelector("p").textContent =
        `${selection.rows.length} 个对象 · 证据 ${evidence.evidence_id} · 选区 ${selection.selection_id}；作为后续调查关注点；保留全部来源依据。`;
      closeDialog("report-dialog");
      $("prompt").focus();
    },
  });
  if (generation !== projection.generation || request !== reportGeneration) {
    rendered.dispose();
    return;
  }
  view?.dispose();
  report = loaded;
  view = rendered;
  $("report-view").replaceChildren(canvas);
  $("report-view").dataset.reportId = loaded.report_id;
  $("report-view").dataset.revision = loaded.revision;
  $("report-title").textContent = loaded.title;
  canvas.style.width = "";
  $("canvas-tools").replaceChildren();
  const edit = element("button", "编排报告 / 编辑结论");
  edit.dataset.editReport = "";
  edit.onclick = () => editor.edit(loaded);
  $("canvas-tools").append(edit);
  for (const section of canvas.querySelectorAll("[data-block-id]")) {
    const block = loaded.blocks.find(
      (b) => b.block_id === section.dataset.blockId,
    );
    const pin = element("button", "固定此内容到报告草稿");
    pin.dataset.pinBlock = block.block_id;
    pin.onclick = () => editor.pin(loaded, block);
    section.prepend(pin);
  }
  for (const id of loaded.evidence_ids) {
    const button = element("button", "探索证据 " + id.slice(0, 8));
    button.dataset.exploreEvidence = id;
    button.onclick = () =>
      openEvidenceExplorer(
        id,
        client,
        (body) => sourceCall("evidence/compute", body),
        loaded.blocks.find((b) => b.evidence_id === id && b.formats)?.formats ||
          {},
      ).catch(error);
    $("canvas-tools").append(button);
  }
  $("report-status").textContent =
    `已保存报告 · 修订 ${report.revision} · Agent 离线时仍可阅读`;
}

await bootstrap().catch((failure) => {
  $("connection").textContent = "连接检查失败";
  error(failure);
});
