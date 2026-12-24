# Feature · 窗口后算子组合

标识 `stream-window-pipeline`，P2，`[x]` 已完成。前置为[实时窗口通用化](feat-stream-window-core.md)。

## Non-Goals

不重新实现窗口、水位、来源分配和位点策略。不支持有跨批状态、依赖完整表、改变行数或产生多实体的算子，不承诺 Baseliner 直接在线建模、数据库写入或算子状态恢复。

## 业务意图

用户将每五分钟的汇总直接交给一个相容的逐批算子，再发布至 Kafka。无需中间 Topic，结果能追溯到原窗口和已确认的来源批次。

## 契约

`USING` 位于窗口和可选 `WATERMARK` 之后。省略时沿用窗口直接交付路径。

```sql
SELECT app, window_start, window_end, window_status, COUNT(*) AS n
FROM kafka.requests GROUP BY app
WINDOW TUMBLING (ts UNIT unix_ms, INTERVAL 5 MINUTE)
USING builtin.passthrough INTO kafka.app_5min
```

| 边界 | 保证 |
| --- | --- |
| 绑定 | 首期只接一个显式声明单批完成、无跨批状态、保序且输入输出一一对应的变换。以窗口结构绑定算子，以变换后的结构绑定出口。现有直通算子自行声明能力，禁止按名称推断。 |
| 变换 | 向算子交付已封窗行及正常停止的尾窗行。输出保留分组键、起止时间、`window_status` 和原行序，附加指标符合声明。实际结构、行数或窗口身份与约定不符时在交付前失败。 |
| 交付 | 变换与出口共享在途预算。仅在变换成功且所有应发结果得到确认后才按原策略确认来源。阻塞期间不拉取新批次，失败可区分变换和出口阶段，部分确认保留实际范围。 |

## 主链路

1. 绑定聚合、变换与出口结构，在消费前拒绝缺少声明或已知不相容的算子。
2. 窗口产出后逐批变换，核对窗口身份和实际结构，向出口交付并回传确认。无封窗结果时不调用算子。

## Feature Tasks

- [x] **T1** 让用户在消费前识别可直接接收窗口结果的算子，不相容时能定位缺失的能力或字段。
- [x] **T2** 让正常封窗和停止尾窗都能直接完成逐批变换，保留窗口身份并交付新增指标。
- [x] **T3** 让变换失败、慢出口和部分确认下的运行摘要能核对失败阶段、已发范围和来源位置。

## 验收

- 在受控窗口输入和事件出口上，用 `builtin.passthrough` 对照无算子结果，核对行序、跨分区同键、`watermark` 与 `stopped`，以及空闲和无输出批次不调用变换。
- 缺少声明和已知结构冲突时零消费；窗口执行覆盖出口阻塞、部分确认、取消、变换输出结构/行数/原列改变等失败，核对实际位点、拉取和释放次数、交付范围及错误阶段。
- [窗口直接写库](feat-window-database-sink.md)的数据库出口单测覆盖事务提交、回滚、未知结果、取消和尾窗；窗口变换输出按同一结构绑定契约，数据库表需显式包含变换后的全部列。

## 完成证据

- 2026-12-24：新增 `IWindowBatchOperator` 能力声明；`builtin.passthrough` 通过 block-transform 会话逐批转发窗口结果。消费前拒绝缺失声明、跨批状态、改行数、多输出和结构冲突；窗口身份字段及原列值在交付前逐列核对。
- 2026-12-24：定向端到端测试覆盖无算子基线、`watermark` 封窗、`stopped` 尾窗、空闲批次、出口阻塞、部分确认、取消、算子前置能力拒绝和 `builtin.passthrough` 窗口组合；`test_task_result_execution` 通过。
- 2026-12-24：窗口执行单测 `test_kafka_execution`、数据库出口单测 `test_window_database_sink`、共享框架 `test_framework` 与任务插件 `test_task` 全部通过。构建目标为 `flowsql_builtin`、`flowsql_scheduler`、`test_task_result_execution` 及上述测试目标；`clang-format --dry-run -Werror` 和 `git diff --check` 通过。
