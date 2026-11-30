import {
  createArtifactClient,
  renderReport,
  selectionPrompt,
} from "./component.js";
const form = document.querySelector("form"),
  status = document.querySelector("[role=status]"),
  host = document.querySelector("main"),
  selection = document.querySelector("#selection");
const query = new URLSearchParams(location.search);
form.elements.report.value = query.get("report_id") || "";
form.elements.revision.value = query.get("revision") || "";
let view;
form.onsubmit = async (event) => {
  event.preventDefault();
  const token = form.elements.token.value;
  form.elements.token.value = "";
  status.textContent = "读取保存报告…";
  view?.dispose();
  host.replaceChildren();
  selection.textContent = "";
  try {
    const client = createArtifactClient({ token }),
      args = { report_id: form.elements.report.value };
    if (form.elements.revision.value)
      args.revision = Number(form.elements.revision.value);
    const report = await client.call("get_report", args);
    view = await renderReport(host, report, client, {
      onSelection: (value) => {
        selection.textContent = JSON.stringify(value, null, 2);
        selection.dataset.selectionId = value.selection_id;
      },
    });
    status.textContent = "报告已加载；选择将保存到当前主体的产物存储";
  } catch (error) {
    status.textContent = error.message;
  }
};
document.querySelector("#copy").onclick = async () => {
  if (!selection.dataset.selectionId || !selection.textContent) {
    status.textContent = "请先在报告中选择对象或范围";
    return;
  }
  try {
    const selected = JSON.parse(selection.textContent);
    const prompt = selectionPrompt(selected);
    await navigator.clipboard.writeText(prompt);
    status.textContent = "追问文本已复制，可粘贴到已连接 FlowSQL 的 Agent";
  } catch (error) {
    status.textContent = "复制失败：" + error.message;
  }
};
document.querySelector("#logout").onclick = () => {
  view?.dispose();
  view = null;
  host.replaceChildren();
  selection.textContent = "";
  status.textContent = "已清除本页凭证与内容";
  location.reload();
};
