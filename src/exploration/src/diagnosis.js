let workspace;
let handoff;
window.addEventListener('message', (event) => {
  if (event.origin !== location.origin || event.source !== workspace) return;
  if (event.data?.type === 'diagnosis-ready' && handoff)
    workspace.postMessage({ type: 'diagnosis-handoff', payload: handoff }, location.origin);
});
export function diagnose(page, result, chart, selection) {
  if (!result?.request_workflow) throw Error('请先绘图，再诊断当前数据');
  handoff = {
    context_revision: crypto.randomUUID(), source: page.source,
    workflow: result.request_workflow, chart: structuredClone(chart), selection,
    ...(page.snapshot ? { snapshot_id: page.snapshot.snapshot_id } : {}),
  };
  if (window.parent !== window) {
    parent.postMessage({ type: 'diagnosis-handoff', payload: handoff }, location.origin);
  } else {
    workspace = window.open('/diagnosis/', 'flowsql-diagnosis');
    if (!workspace) throw Error('请允许打开诊断工作台窗口');
    workspace.postMessage({ type: 'diagnosis-handoff', payload: handoff }, location.origin);
  }
}
