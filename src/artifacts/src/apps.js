import { App, applyDocumentTheme } from "@modelcontextprotocol/ext-apps";
import { detailEntry, setFeedback } from "../../webui/details.js";
import {
  createArtifactClient,
  renderReport,
  selectionModelContext,
} from "./component.js";

const app = new App({ name: "FlowSQL report", version: "0.1.0" }, {});
const status = document.querySelector("[role=status]"),
  host = document.querySelector("main"),
  selected = document.querySelector("#selection"),
  follow = document.querySelector("#continue");
selected.hidden = false;
document.querySelector('#selection-entry').append(detailEntry('选区详情', selected));
const selectionActions = document.querySelector('#selection-actions');
app.onhostcontextchanged = context => { if (context.theme) applyDocumentTheme(context.theme); };
let view, continuation, currentReport;
const client = createArtifactClient({
  transport: async (name, args) => {
    const result = await app.callServerTool({ name, arguments: args });
    const body = result.structuredContent;
    if (result.isError || body?.error) {
      const error = Error(body?.error?.message || "宿主工具调用失败");
      error.code = body?.error?.code;
      throw error;
    }
    if (!body) throw Error("宿主未返回结构化工具结果");
    return body;
  },
});
app.ontoolresult = async (result) => {
  setFeedback(status, '', '');
  try {
    if (result.isError || result.structuredContent?.error)
      throw Error(result.structuredContent?.error?.message || "读取报告失败");
    const report = result.structuredContent;
    if (!report?.report_id) throw Error("工具结果缺少已保存报告");
    if (
      currentReport?.report_id === report.report_id &&
      currentReport.revision === report.revision
    )
      return;
    view?.dispose();
    follow.disabled = true;
    continuation = null;
    selected.textContent = "";
    delete selected.dataset.selectionId;
    selectionActions.hidden = true;
    view = await renderReport(host, report, client, {
      onSelection: async (value, evidence) => {
        setFeedback(status, '', '');
        selected.textContent = JSON.stringify(value, null, 2);
        selected.dataset.selectionId = value.selection_id;
        selectionActions.hidden = false;
        document.querySelector('#selection-summary').textContent = `已保存选区 · ${value.rows.length} 行`;
        follow.disabled = true;
        try {
          const context = selectionModelContext(value, evidence);
          await app.updateModelContext(context);
          continuation = JSON.parse(context.content[0].text).instruction;
          follow.disabled = !app.getHostCapabilities()?.message;
          status.textContent = follow.disabled
            ? "选区已保存并更新上下文；此宿主不支持发送追问"
            : "选区已保存并更新上下文，可继续调查";
        } catch (error) {
          setFeedback(status, '选区已保存，上下文更新未完成', error.message);
        }
      },
    });
    currentReport = report;
    status.textContent = "报告已加载；选择对象或范围后继续调查";
  } catch (error) {
    setFeedback(status, '报告读取未完成', error.message);
  }
};
follow.onclick = async () => {
  follow.disabled = true;
  setFeedback(status, '', '');
  try {
    const result = await app.sendMessage({
      role: "user",
      content: [{ type: "text", text: continuation }],
    });
    if (result.isError) throw Error("宿主拒绝追问消息");
    status.textContent = "追问已发送；可在宿主中查看调查结果";
  } catch (error) {
    setFeedback(status, '追问发送未完成', error.message, follow.onclick);
  } finally {
    follow.disabled = false;
  }
};
app.onerror = (error) => {
  setFeedback(status, '宿主连接未完成', error.message);
};
await app.connect();
const context = app.getHostContext();
if (context?.theme) applyDocumentTheme(context.theme);
