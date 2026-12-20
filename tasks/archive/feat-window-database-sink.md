# Feature · 实时窗口直接写库

标识 `window-database-sink`，P2，`[x]` 已完成。前置为[实时窗口通用化](feat-stream-window-core.md)。

## Non-Goals

不要求新增 Topic，不自动建表、改表或执行主键覆盖。不承诺跨 Kafka 与数据库的原子提交，不做自动重投或历史去重。没有事务确认能力的目标不纳入本项。不要求窗口后算子，不提供完整时间桶的发布证明或持续基线接入。

## 业务意图

使用结构化 Kafka 事件计算五分钟指标的用户，可直接把已完成窗口和正常停止尾窗写入现有数据库表，能够区分已提交、已回滚、未发送和结果未知。

## 契约

```sql
SELECT app, window_start, window_end, window_status, COUNT(*) AS n
FROM kafka.requests GROUP BY app
WINDOW TUMBLING (ts UNIT unix_ms, INTERVAL 5 MINUTE)
INTO sqlite.work.app_5min
```

- 目标必须明确到表，支持隔离 SQLite 及已有事务能力的 MySQL、PostgreSQL。用既有[结果出口](../../src/framework/interfaces/iresult_sink.h)承接窗口批次，用[数据库原子会话](../../src/framework/interfaces/idatabase_atomic_target.h)核验提交。非事务目标、两段托管目标和无限 DataFrame 在消费前拒绝。
- 按名称绑定明确的目标列，检查可空性、类型和数值范围。保留键、窗口起止、`window_status` 和指标，沿用原时间精度与时区。若经过逐批算子，以其实际声明的最终结构为准。禁止悄悄丢列、降精度或把空值写成零。
- 每个输出批次使用一个事务。按出口收到的窗口行核对 `input_rows = confirmed_rows + rolled_back_rows + not_sent_rows + unknown_rows`。沿用[数据库搬运的交付口径](feat-database-batch-transfer.md#契约)，分别统计确认提交、已发送且确认回滚、未交给目标、已发送但提交结果未知。未知即停。该口径可独立实现，不依赖搬运功能上线。多个批次可能仅部分完成，摘要记录目标、失败阶段、来源批次和对应窗口范围。
- 同一输入批的全部应发输出确认后，才按原策略确认来源。目标已提交而 Kafka 确认失败时保留已写事实和重复风险。无封窗批仍遵守原输入策略，不能据此声称活动状态已持久化。
- 一个时间桶可能跨多个事务。单批提交、`watermark` 或 `stopped` 均不能单独证明所有分组已完整发布。[持续消费](feat-published-dataset-progress.md)仍需生产者的独立证明。

## 主链路

1. 核验实际目标表和结构后订阅输入。封窗、分批写入并核实提交结果，再确认来源。等待目标期间停止拉取。
2. 正常停止排空 `stopped` 窗口，取消不强制补发。失败保留已提交批次、未知行和来源位置，释放任务独占会话。

## Feature Tasks

- [x] **T1** 让用户以明确表名选择相容的数据库出口，不相容配置在消费前得到可定位的错误。
- [x] **T2** 让窗口结果按目标事务确认写入，保持时间边界、指标类型和尾窗状态。
- [x] **T3** 让目标写入、来源确认或停止期间的中断留下可复核的交付范围，避免未知提交被自动重发。

## 验收

- 不附加算子，用受管 Kafka 输入跨窗数据，分别核对 SQLite、MySQL、PostgreSQL 目标表的真实行、计数、NULL、起止时间和状态，与 Kafka 事件出口的业务值对照。普通 Kafka 出口保持可用。
- 表缺列、窄类型、无事务能力或不支持的目标零消费。慢目标下在途批次数有上限。正常停止末窗只有 `stopped`，取消不伪造封窗。
- 同一窗口跨两批写入，注入发送前取消、第二批回滚、提交响应丢失及已提交后 Kafka 确认失败。对照四类计数、实际表和位点。本次运行零自动重投，人工重提保留重复风险提示，部分成功不能标为整窗已发布。
- 与[窗口后算子组合](../specs/feat-stream-window-pipeline.md)均可用时，由后交付的一项联测“窗口 → 添加指标列 → 数据库”，核对新增列、窗口身份、尾窗及提交范围。

## 完成证据

- 2026-12-20，原生定向验收 15/15 通过，含 12 项测试和 3 项环境检查，跳过及漏执行均为 0。运行前后源码与制品摘要一致。运行编号 `20261220T055327Z-861e5916`。构建、测试清单和摘要保存在本地 `evidence/window-database-sink/`，未入库。变更行 clang-format 与 git diff --check 通过。
- 受管双分区 Kafka 输入分别交付 Kafka 事件、SQLite 文件库、MySQL InnoDB 和 PostgreSQL。核对两行封窗与一行正常停止尾窗、分组、计数、NULL、窗口边界和消费位点。缺表、缺列、窄列与 MyISAM 被拒绝，任务夹具确认绑定失败时未创建读取器。
- 真实 Kafka 和 SQLite 触发器回滚、锁等待后取消均保留未完成批次位点，取消不补发尾窗。独立 SQLite 以 257 个分组跨两批，第二批回滚时可见 256 行，模拟提交响应丢失时可见 257 行且仅确认 256 行。另注入发送前取消、来源确认超时、尾窗提交结果未知，核对四类计数、最近交付范围和来源位置，未自动重发。
- 窗口后算子尚未实施。由[窗口后算子组合](../specs/feat-stream-window-pipeline.md)验收新增指标列写库。
