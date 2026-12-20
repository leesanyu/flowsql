# 即时工作台

2026-12-20 · WIP=0 · [有限聚合直连算子](archive/feat-finite-aggregate-pipeline.md) 已完成并归档。

- T1 至 T4 已验收。常规构建通过，原生定向回归 12/12，跳过 0 项。另有 Release 探针验证运行时契约、资源释放与十组性能对照。
- [使用与性能](../docs/sql-workflow.md#将汇总结果交给算子)包含复测入口和限制。本地证据保存在 `evidence/finite-aggregate-pipeline/`，未入库。
- 本轮结束，无活动切片。未修改既有 `feat-published-metrics-poll.md` 差异。
