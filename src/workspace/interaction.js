// Selection identity is supplied by the authenticated workspace adapter, never chart text.
export function selectedContext(context, binding) {
  const matches = Object.entries(context.scopes || {}).filter(([, scope]) =>
    scope.source_ref.source_id === binding.source_ref.source_id &&
    scope.source_ref.source_revision === binding.source_ref.source_revision);
  if (matches.length !== 1) throw Error('此选区与当前调查范围无法唯一绑定，请新建准确的单一来源调查');
  const [name, scope] = matches[0];
  const copy = structuredClone(context);
  copy.scopes = { [name]: { ...structuredClone(scope), filters: [...structuredClone(scope.filters || []), ...structuredClone(binding.filters)] } };
  for (const key of ['selection_id', 'evidence_id', 'report_id']) copy[key + 's'] = [...new Set([...(copy[key + 's'] || []), binding[key]])];
  copy.selection_note = '后续查询仅限原调查范围与已保存选区的交集；保留历史证据。';
  return copy;
}
export class EventPresentation {
  reset() { this.sequence = 0; this.run = null; this.partial = ''; this.tools = []; }
  constructor() { this.reset(); }
  apply(page) {
    if (this.run !== page.snapshot.run_id) { this.reset(); this.run = page.snapshot.run_id; }
    for (const event of page.events || []) {
      if (event.sequence <= this.sequence || event.run_id !== this.run) continue;
      this.sequence = event.sequence;
      if (event.type === 'TEXT_MESSAGE_CONTENT') this.partial += event.data.delta;
      if (event.type === 'TOOL_CALL_START' || event.type === 'TOOL_CALL_END') {
        this.tools.push(`${event.type === 'TOOL_CALL_START' ? '执行' : '完成'}：${event.data.tool}`);
        this.tools = this.tools.slice(-12);
      }
    }
    if (!['queued', 'running', 'cancelling'].includes(page.snapshot.state)) this.partial = '';
  }
}
