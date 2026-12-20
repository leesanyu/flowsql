# 即时工作台

2026-12-20 · WIP=0 · [实时窗口通用化](archive/feat-stream-window-core.md) 已完成并归档。

- T1 至 T3 已通过。原生定向验收 10/10，8 项测试和 2 项环境检查，跳过及漏执行均为 0。运行前后源码与产物摘要一致，变更行格式与 git diff --check 通过。
- 使用独立受管项目验证双分区 Kafka。非 Kafka 测试通道通过真实任务入口对照水位、交付、背压、停止和取消。构建与验收证据保存在 `evidence/stream-window-core/`，未入库。
- [使用与摘要](../docs/sql-workflow.md#实时分区窗口)。无活动切片，后续窗口算子、写库和恢复任务未启动。保留需求池既有排序及 published-metrics-poll 差异。
