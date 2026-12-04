// Selection identity is supplied by the authenticated workspace adapter, never chart text.
export function selectedContext(context, binding) {
  const result = {
    focus: {
      ...structuredClone(context?.focus || {}),
      selection_refs: [
        ...new Set([
          ...(context?.focus?.selection_refs || []),
          binding.selection_id,
        ]),
      ],
    },
  };
  if (context?.domain_id) result.domain_id = context.domain_id;
  return result;
}
export class EventPresentation {
  reset() {
    this.sequence = 0;
    this.run = null;
    this.partial = "";
    this.tools = [];
  }
  constructor() {
    this.reset();
  }
  apply(page) {
    if (this.run !== page.snapshot.run_id) {
      this.reset();
      this.run = page.snapshot.run_id;
    }
    for (const event of page.events || []) {
      if (event.sequence <= this.sequence || event.run_id !== this.run)
        continue;
      this.sequence = event.sequence;
      if (event.type === "TEXT_MESSAGE_CONTENT")
        this.partial += event.data.delta;
      if (event.type === "TOOL_CALL_START" || event.type === "TOOL_CALL_END") {
        this.tools.push(
          `${event.type === "TOOL_CALL_START" ? "执行" : "完成"}：${event.data.tool}`,
        );
        this.tools = this.tools.slice(-12);
      }
    }
    if (
      !["queued", "running", "pausing", "cancelling"].includes(
        page.snapshot.state,
      )
    )
      this.partial = "";
  }
}
