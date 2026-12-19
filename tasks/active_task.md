# 即时工作台

2026-12-19 WIP=0，[数据流执行前预览](archive/feat-flow-execution-preview.md) 已完成并归档。T1 至 T3 全部通过。

- 原生环境执行筛选后的 11 个用例和 10 项依赖检查，21/21 通过，零跳过。前端执行方式 6/6 通过。已复核明暗主题 1440、390 像素下的预览与交互、C++ 改动格式、响应 Schema、源码及产物摘要。
- 本地证据见 `evidence/flow-execution-preview/` 和 `evidence/test-environment/20261219T065654Z-c25e03b2/`，未入库。使用临时 SQLite、内存 Kafka 夹具、实际 Python Worker、Web 代理和 Chromium，未验证外部数据库和 Kafka 服务。
