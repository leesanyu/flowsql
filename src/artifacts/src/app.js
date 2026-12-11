import {
  createArtifactClient,
  renderReport,
  selectionPrompt,
} from "./component.js";
import { detailEntry, setFeedback } from "../../webui/details.js";
const form = document.querySelector("form"),
  status = document.querySelector("[role=status]"),
  host = document.querySelector("main"),
  selection = document.querySelector("#selection");
selection.hidden = false;
document.querySelector('#selection-entry').append(detailEntry('选区详情', selection));
document.querySelector('#reader-help').append(detailEntry('报告阅读说明', '读取历史证据；筛选、缩放与选择仅作用于保存范围。选择对象或范围后，可复制追问继续调查。'));
const selectionActions = document.querySelector('#selection-actions');
const setTheme = theme => {
  document.documentElement.classList.toggle('dark', theme === 'dark');
  document.querySelector('#theme').textContent = theme === 'dark' ? '浅色模式' : '深色模式';
};
setTheme(localStorage.getItem('theme') || 'light');
document.querySelector('#theme').onclick = () => {
  const theme = document.documentElement.classList.contains('dark') ? 'light' : 'dark';
  localStorage.setItem('theme', theme);
  setTheme(theme);
};
const query = new URLSearchParams(location.search);
form.elements.report.value = query.get("report_id") || "";
form.elements.revision.value = query.get("revision") || "";
let view;
form.onsubmit = async (event) => {
  event.preventDefault();
  const token = form.elements.token.value;
  form.elements.token.value = "";
  setFeedback(status, '', '');
  status.textContent = "读取保存报告…";
  view?.dispose();
  host.replaceChildren();
  selection.textContent = "";
  delete selection.dataset.selectionId;
  selectionActions.hidden = true;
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
        document.querySelector('#selection-summary').textContent = `已保存选区 · ${value.rows.length} 行`;
        selectionActions.hidden = false;
      },
    });
    status.textContent = "报告已加载；选择将保存到当前主体的产物存储";
  } catch (error) {
    setFeedback(status, '报告读取未完成', error.message);
  }
};
document.querySelector("#copy").onclick = async () => {
  if (!selection.dataset.selectionId || !selection.textContent) {
    status.textContent = "请先在报告中选择对象或范围";
    return;
  }
  setFeedback(status, '', '');
  try {
    const selected = JSON.parse(selection.textContent);
    const prompt = selectionPrompt(selected);
    await navigator.clipboard.writeText(prompt);
    status.textContent = "追问已复制";
  } catch (error) {
    setFeedback(status, '复制未完成', error.message, document.querySelector('#copy').onclick);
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
