export class ActivityProjection {
  constructor() {
    this.reset();
  }
  reset() {
    this.records = new Map();
  }
  merge(items) {
    for (const activity of items) {
      const old = this.records.get(activity.activity_id);
      if (!old || old.updated_at <= activity.updated_at)
        this.records.set(activity.activity_id, activity);
    }
  }
  apply(events) {
    this.merge(
      events
        .filter((event) => event.type === "ACTIVITY_UPDATED")
        .map((event) => event.data.activity),
    );
  }
  get items() {
    return [...this.records.values()].sort((a, b) => a.sequence - b.sequence);
  }
}
export const stateLabel = {
  queued: "排队中",
  running: "调查中",
  pausing: "正在暂停",
  paused: "已暂停",
  cancelling: "正在取消",
  cancelled: "已取消",
  completed: "已完成",
  failed: "执行失败",
  interrupted: "执行中断",
  waiting_input: "等待补充",
  authorization_required: "需要授权",
};
export const toolLabel = {
  list_access_domains: "核对数据域",
  list_sources: "发现相关来源",
  describe_source: "核对来源与字段",
  query: "查询数据",
  query_evidence: "查询并保存证据",
  get_operation: "核对执行结果",
  correlate_results: "关联多来源结果",
  derive_result: "计算保存结果",
  get_result: "读取结果",
  read_result: "读取查询结果",
  save_evidence: "保存证据",
  get_evidence: "复核已保存证据",
  get_selection: "核对关注选区",
  save_report: "保存报告",
  get_report: "读取报告",
};
