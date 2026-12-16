# Feature · 数据库普通聚合源端执行

标识 `database-aggregate-routing`，P1，`[x]` 已完成。前置为[原生查询边界](feat-database-native-query.md)和[SQLite 结果类型](feat-sqlite-result-types.md)。

## Non-Goals

不实现成本优化器、跨库聚合、表达式翻译或自动试错。保留 DataFrame 基础计算和统一时间窗口。原生结果复用既有数据库到算子的通道适配，有限本地结果的直接组合由[有限聚合直连算子](../specs/feat-finite-aggregate-pipeline.md)交付。

## 业务意图

单库分组查询让源库完成过滤和统计，FlowSQL 接收汇总结果。用户能预期计算位置和指标口径，不必添加无意义的 `HAVING` 来改变执行路径。

## 契约

| 查询意图 | 语义和执行依据 |
| --- | --- |
| 已登记数据库普通 SELECT，含单表 `WHERE`、分组、聚合和库内 `HAVING` | 走 `native_sql / source`。数据库决定分组相等性、NULL、排序、精度、溢出和返回类型。传输查询结果，不在本地再聚合。 |
| 有限 DataFrame 上聚合 | 走 `finite_aggregation / local`，保留[统一数据契约](feat-sql-aggregation-windows.md#共同数据契约)。需要同口径比较时，可先明确选择列并发布到 DataFrame，再聚合。 |
| 显式 `WINDOW TUMBLING` | 继续走统一窗口契约，保持时间单位、桶边界、状态列和预算。Kafka 实时窗口沿用其独立入口。 |

这是对已归档的按语句形状分流策略的有意调整。普通数据库聚合不再按列数、函数名或附加 `HAVING` 切换口径。同步调整查询分析、结果依据、使用说明和原先假定数据库执行统一语义的断言，不保留两套默认策略。

沿用结果中的 `query_mode`、`execution_location`，已有 `source_sql` 按结果访问权限保留。数据库原生类型如 Decimal 遵守驱动映射，不能无损交付时明确失败。所有位置均禁止错误后换路径再算。

## 主链路

1. 根据已绑定来源和显式窗口确定计算契约，普通单库查询整体下发，记录实际送入 FlowSQL 的结果批次和行数作为测试依据。
2. 按该契约绑定结果结构，沿原任务和目标通道发布。保留类型、执行位置和失败阶段供下游核对。

## Feature Tasks

- [x] **T1** 让普通数据库查询与统一计算具有唯一可预测的选择规则，添加恒真分组条件不改变计算位置。
- [x] **T2** 让四类数据库在源端完成普通汇总，FlowSQL 仅接收汇总行并准确交付原生结果类型。
- [x] **T3** 让用户从结果依据与示例分辨原生口径和统一口径，并能复核显式窗口和本地聚合仍满足原契约。

## 验收

- [报告样例](../midterm-assessment.md)中两条均值查询都保留 `WHERE` 和 `GROUP BY`，每次只取回一行。分别断言 `native_sql / source`，真实 SQLite 验证后续 `SUM=15.0`，单独 `COUNT(*)=5` 也在源端执行。
- SQLite、MySQL、PostgreSQL、ClickHouse 使用同一逻辑样本，分别对照各自直接查询的分组、空集、NULL、大小写、尾空格、数值精度和错误。记录读回批次行数，不能只比较最终行数或执行标签。
- 同一份明细显式发布到 DataFrame 再聚合，断言 `finite_aggregation / local`，复核 `AVG → SUM` 的类型、分组、空集和溢出。数据库固定窗口与 DataFrame 对照边界和类型。源库报错不读取明细重算。
- 在同一后端、同一稳定样本和相同过滤条件下，将数据库探索的原始分组统计与直接查询、FlowSQL 原生查询对照。用 `[10,NULL,20]` 核对计行 3、非空 2、和 30、均值 15、最小 10 和最大 20。隔离 SQLite 必测，其他后端按实际受影响的探索路径选择。

## 完成证据

2026-12-16 完成 T1～T3。用户可按[计算位置说明](../../docs/sql-workflow.md#选择聚合的计算位置)选择源库或统一计算并核对结果依据。

- SQLite、MySQL、PostgreSQL、ClickHouse 使用同一逻辑样本。测试在 IPC 和原生 Arrow 批次读取处记录 56 条直接输出或接透传算子的观测。两条均值 SQL 均保留过滤和分组，分别一次提交、一批一行。COUNT(*) 的一行结果为 5。错误查询只提交一次，未读明细重算。
- 对照每个数据库直查的分组、空集、NULL、大小写、尾空格和大整数。该夹具下 MySQL 得到 2 组，其余三库 3 组。MySQL 和 PostgreSQL 的 Decimal 在现有 double 映射下无法精确交付时返回带列名的错误。SQLite 补充验证动态存储类型、空集声明、引用名称及通配符后的聚合列。
- 真实任务依据核对 native_sql/source 与 finite_aggregation/local。SQLite 两条 AVG 及显式明细 DataFrame 的 AVG 接 SUM 均为 double 15.0。四库固定窗口与 DataFrame 的桶边界、状态列、类型和值一致。空集和溢出覆盖源库及本地两条路径。
- 在同一份 SQLite 表筛选 app=a 后，对 [10,NULL,20] 的直查、FlowSQL 原生查询和数据库探索均得到计行 3、非空 2、和 30、均值 15、最小 10、最大 20。其他库的探索使用独立参数化路径，本次未改动或复测。
- 原生验收 `20261216T091025Z-46993932` 通过 22 项业务测试和 14 项环境检查，无跳过或漏跑。前后 1440 份源码、276 份产物摘要一致。清单与选择依据见工作台。日志、批次和摘要在本地 `evidence/database-aggregate-routing/` 及 `evidence/test-environment/20261216T091025Z-46993932/`，未入库。未执行仓库全量、真实 Kafka、浏览器或部署矩阵。
