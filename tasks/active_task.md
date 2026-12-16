# 即时工作台

2026-12-16，WIP=0。[数据集发布进度契约](archive/feat-published-dataset-progress.md) T1～T3 已验收并归档。未进入非网络指标生产者接入。

- 原生定向验收 29/29 通过，含 17 个业务用例及 12 个环境或夹具检查，零跳过。覆盖四种数据库来源、三种事务目标、NPM IPv4/IPv6、独立插件、恢复、取消和普通快照。未运行全仓回归。
- 运行前后源码和产物摘要一致。独立插件接入前后 407 份公共和生产源码摘要一致。各轮边界、命令和结果见本地 `evidence/published-dataset-progress/execution.md` 和 `evidence/test-environment/20261216T131904Z-87213f68/summary.json`，未入库。
