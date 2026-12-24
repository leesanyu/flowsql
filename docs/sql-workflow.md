# SQL 查询与任务结果

一条查询可以算出各门店的平均订单金额。把汇总表发布到通道，下一条查询就能[比较门店之间的分布](framework.md#多层数据萃取)。选择查询方式时，先看输入是否有终点，再看结果要留在任务里、供下一条 SQL 读取，还是交给外部系统。

[执行预览](#执行预览) · [语句结构](#语句结构与结果出口) · [数据库原生查询](#数据库原生查询) · [过滤能力](#各阶段的过滤能力) · [分组与窗口](#有限数据聚合与时间窗口) · [任务类型](#任务类型与结束方式) · [共享消费](#共享消费与运行观测) · [失败处理](#停止取消与失败处理) · [结果与图表](#任务结果与图表) · [读取接口](#通过接口读取结果) · [示例](#查询示例)

## 执行预览

在 SQL 工作台输入一条或多条查询，点击“执行预览”。查看单条查询时，也可以在开头加 `EXPLAIN`，然后点击“执行”。例如，假设已登记的 MySQL 通道 `work` 有订单表 `orders`。

```sql
EXPLAIN SELECT city, SUM(amount) AS total
FROM mysql.work.orders
GROUP BY city;
```

在计划中，读取和分组都在 MySQL 完成，FlowSQL 只接收汇总行。若使用[显式固定窗口](#统一聚合与固定窗口)，FlowSQL 会读取必要的明细列并在本地维护窗口状态。各阶段的搬运方式描述交给下游的数据。整表加载指该阶段需要完整输入或结果。即使只搬运汇总或按批读取，也无法据此推断整个任务的内存上限。

点击字段数量查看名称、类型和已知单位。惰性输入或动态算子可能要到运行时才能确定字段。中断恢复说明只列可用机制和前提。按 Esc 关闭，修改 SQL 后需重新预览。失败时可查看详情、重试或继续编辑。

预览只读取绑定和可用元数据，不执行源库业务查询、不消费消息、不创建任务或写入目标。编辑和普通提交不会自动生成计划。正式运行时移除 `EXPLAIN`，提交会重新核对通道与算子。只读命令须单独使用，不能与其他语句混排，也不支持 `EXPLAIN ANALYZE`。

通过 `POST /api/tasks/sql/analyze` 提交 JSON，`sql_text` 填入上面的完整命令，或填入普通 SQL 并设置 `include_plan` 为 `true`。显式传 `false` 时只做分类。返回的 `plans` 按语句排序，`statement_index` 和阶段的 `inputs` 索引从零开始。每份计划给出异步要求、阶段和恢复限制。原生数据库的返回类型以实际驱动结果为准。

## 语句结构与结果出口

下面是结构示意，尖括号和花括号不是可复制的 SQL。

```text
SELECT <projection> FROM <source> [WHERE <source-filter>]
  [USING <operator> [WITH <params>] [WHERE <operator-filter>]
    {THEN <operator> [WITH <params>] [WHERE <operator-filter>]}]
  [INTO <destination>]
```

| 子句 | 作用 | 示例 |
| --- | --- | --- |
| `FROM` | 读取已登记的来源。可用 `DESC CHANNEL` 查看字段和单位 | `dataframe.requests`、`sqlite.work.requests` |
| `WHERE` | 过滤紧邻的来源或算子输出。有限聚合先过滤再分组 | `WHERE ms >= 0` |
| `USING`、`THEN` | 使用已激活的算子，按顺序连接相互兼容的输出与输入 | `USING builtin.passthrough THEN builtin.passthrough` |
| `WITH` | 为紧邻的算子提供参数。JSON 作为完整字符串传入，字符串内单引号写两次 | `WITH features='basic,session'` |
| `INTO` | 指定与本次结果相容的目标。普通有限查询可省略 | `INTO dataframe.summary` |

两段数据库名称 `sqlite.work` 表示通道，三段名称 `sqlite.work.requests` 才指定表。[NPM](npm.md) 向两段数据库目标写入多个实体。若要在下一项任务中做[基线分析](baseliner.md)，需读取已发布的结果。`npm.basic` 与 `explore.baseliner` 不能直接用 `THEN` 串联。

多条语句用分号分隔。任务提交时所有来源都要已登记。下一条查询需要使用本次新建的通道时，应在通道发布后另行提交。通道发现、`DESC` 与算子输入检查见[通道与算子管理](data-semantics.md)。

## 数据库原生查询

已登记的数据库通道可以把单库查询结果直接交给后续算子。假设 `work` 通道上的 `requests` 表有整数列 `ms`，值为 1、2、3。激活 `builtin.passthrough` 后执行以下查询。

```sql
SELECT CASE WHEN ms > 0 THEN abs((ms + 1)) ELSE 0 END AS adjusted,
       'FROM a; INTO b' AS label
FROM mysql.work.requests
WHERE ms <= 3
ORDER BY ms
USING builtin.passthrough WHERE adjusted > 2
INTO dataframe.result;
```

MySQL 收到的查询从 `SELECT` 到 `ORDER BY ms`，其中表名为 `requests`。数据库计算出 2、3、4，算子后的过滤保留 3 和 4，两行的 `label` 都是 `FROM a; INTO b`。删去整行 `USING` 即可直接写入三行。`ms+1`、`ms + 1` 和跨行写法都保留原文。

| 数据库 | 引用表名 | 引用与关键字同名的列别名 |
| --- | --- | --- |
| MySQL | `` mysql.work.`requests` `` | `` ms AS `FROM` `` |
| PostgreSQL | `postgres.work."requests"` | `ms AS "FROM"` |
| ClickHouse | `` clickhouse.work.`requests` `` | `` ms AS `FROM` `` |
| SQLite | `sqlite.work."requests"` | `ms AS "FROM"` |

只给库内标识符加引号，通道前缀保持原样。字符串用单引号，内容中的单引号写两次。分句与阶段识别会跳过引号内的文字、`--` 行注释和 `/* … */` 块注释。行注释后的算子或目标要另起一行。

- 同库的 `JOIN items USING (ms)` 由数据库执行，后面仍可接 `USING builtin.passthrough`。库内关联、子查询及集合查询中需要写通道前缀时，使用与主表相同的前缀。
- `HAVING`、`ORDER BY`、`LIMIT` 和 `WINDOW w AS (ORDER BY ms)` 按源库能力执行。`WINDOW TUMBLING` 使用[统一时间窗口](#有限数据聚合与时间窗口)。普通分组和全局统计遵循[源库的计算规则](#选择聚合的计算位置)。
- 每条原生查询只下发一次。跨通道、未登记的来源、含糊的来源或残缺的阶段会在下发前报错。源库拒绝列名或表达式时，执行阶段返回错误，不会改成本地计算。算子过滤所用的列要以算子实际输出为准。
- 入口只接受能绑定到一个已登记数据库的原生 `SELECT`。不支持跨库关联、以 `WITH` 开头的查询、建表或写入脚本。多条查询仍按分号分句，分别执行。

## 数据库间批量传输

当来源和目标都是已登记的 SQLite、MySQL、PostgreSQL 或 ClickHouse 表，且 SQL 没有算子、聚合和连接条件时，可以直接按批传输。

```sql
SELECT id, value
FROM postgres.work.orders
INTO mysql.work.orders_copy
WITH result='snapshot';
```

传输绑定一次源表结构和目标表结构。默认批次上限为 128 KiB，总在途预算为 4 MiB。源端驱动缓冲、Arrow 转换、IPC、目标写入参数和快照暂存都计入预算。目标变慢时源端停止取数，超过单行上限会失败。目标是 SQLite、MySQL 或 PostgreSQL 时，每批以事务提交作为确认。ClickHouse 以同步 `INSERT` 响应作为确认，不承诺回滚。

`result='summary'` 只保留结构和交付摘要。 `result='snapshot'` 保留完整明细，快照逐批写入临时文件并受任务结果配额限制。未确认的写入会分别记录为未发送或未知，任务不会自动重投。结果中的 `read_rows` 必须等于 `confirmed_rows`、`rolled_back_rows`、`not_sent_rows` 和 `unknown_rows` 之和。SQLite 同一物理文件的同表写入会拒绝，MySQL 目标表必须使用 InnoDB。无法无损映射的类型也会在绑定阶段拒绝。

性能指标中的驱动峰值、转换峰值、IPC 峰值、目标参数峰值和快照峰值是 FlowSQL 客户端可核算的受管缓冲。数据库服务端内存和进程 RSS 单独测量，不能将历史样本当作容量保证。

## 各阶段的过滤能力

每个阶段最多写一个 `WHERE`。`FROM` 后过滤原始输入，`USING` 或 `THEN` 后过滤该算子产生的行。条件只能引用该阶段已有的字段。多来源查询不能共用一个来源 `WHERE`。

例如，已登记 `pcapfile.capture` 且已激活 `npm.basic` 时，下面先保留 UDP 包，再从生成的 IPv4 会话记录中选择累计字节数达到 1,024 的记录。把两个条件对调会引用该阶段不存在的字段。使用 [E03 的小型 DNS 抓包](#e03固定-pcap-的-basicsession-与-dns)时，将通道名改为 `dns_capture`。该文件里没有达到阈值的会话，将阈值改为 1 字节即可看到一行。

```sql
SELECT * FROM pcapfile.capture
WHERE transport_protocol = 17
USING npm.basic WITH observing='basic_ipv4'
WHERE wire_bytes_total >= 1024
INTO dataframe.large_udp;
```

| 执行路径 | 可以怎样过滤 |
| --- | --- |
| DataFrame 明细、字段投影、转发和算子输入 | 按来源表的完整结构执行类型化过滤。筛选字段可以不出现在 `SELECT` 中，算子接收命中行的全部字段 |
| 统一聚合、实时窗口 | 分组前执行类型化过滤。过滤掉的事件不推进窗口水位 |
| 支持过滤的单个块来源 | 按来源结构绑定类型。可精确下推的条件交给来源执行，其余在本地过滤，保留相同的行和顺序 |
| 提供可绑定输出结构的块转换算子 | 可在每个支持的算子后使用类型化条件。普通表算子和终端流算子没有这项通用能力 |
| 数据库原生 SQL | 按数据库方言执行，函数、空值及比较规则由源库决定 |
| Stream 通道 | 取决于通道过滤能力。多个任务共享输入还须满足[过滤一致性](#共享消费与运行观测) |

### 类型化表达式

| 条件 | 示例 | 规则 |
| --- | --- | --- |
| 逻辑 | `NOT (a = 1 OR b = 2) AND enabled` | 逻辑运算按 `NOT`、`AND`、`OR` 的顺序结合，括号优先。单独使用的字段必须是布尔值 |
| 比较 | `amount >= 100` | 支持 `=`、`!=`、`<`、`<=`、`>`、`>=`，两侧类型须可比较 |
| 集合 | `store IN ('A','B')`、`code NOT IN (1,2)` | 非空、同类型的字面量列表 |
| 范围 | `amount BETWEEN 10 AND 20`、`ms NOT BETWEEN 0 AND 5` | 两端都包含在范围内 |
| 空值 | `amount IS NULL`、`amount IS NOT NULL` | 不能用 `= NULL` 检查缺失 |
| 字面量 | `-1`、`1.5`、`1e6`、`TRUE`、`'Tom''s'` | 文本用单引号，内部单引号写两次 |
| 领域条件 | `timestamp_ns >= TIMESTAMP '2026-09-08T01:30:00Z'`、`port(443)` | 仅限注册了相应类型或布尔函数的来源，见 [PCAP 过滤](npm.md#pcap-离线过滤) |

只有结果为真的行会通过，假和未知值都被排除。未知字段、未知函数、无效字面量和不兼容类型会报错。通用类型化表达式不支持 `LIKE`、正则、算术、位运算、数组下标、子查询或连续比较。区间可写为 `amount >= 10 AND amount < 20`。

### 判断 DataFrame 过滤结果

例如，表 `dataframe.samples` 有 `name` 和 `value` 两列，`value` 依次为 `1`、`2`、`3`、`NULL`。下面的查询只返回第二行的名称。将 `name` 换成 `COUNT(*) AS n`，在同一份输入上会得到 `1`。

```sql
SELECT name FROM dataframe.samples
WHERE value >= 2 AND value < 3
INTO dataframe.matched;
```

提交后用 `task_id` 向 `POST /api/tasks/result` 查询任务状态。即使来源表为空，系统也会检查完整条件和字段类型。

- **零命中**时，明细任务的 `status` 为 `completed`，`rows` 为 `0`，结果保留所选字段和类型。无分组的 `COUNT(*)` 会返回一行，计数为 `0`。
- **普通 DataFrame 来源过滤失败**时，`status` 为 `failed`，`error_stage` 为 `source_filter`，`error_code` 为 `SOURCE_FILTER_FAILED`。该语句不会写入出口、创建目标表或替换已有结果。可根据 `error` 中的提示定位原因。

| 错误提示 | 如何处理 |
| --- | --- |
| `syntax failed` | 检查多余文本或缺少的条件。例如 `value >= 2 garbage` 和末尾悬空的 `AND` 都会失败 |
| `binding failed` | 核对来源字段名和类型。数值比较用 `value = 2`，文本比较用 `name = 'A AND B'` |
| `execution failed` | 条件已通过检查，实际计算失败。查看错误中的字段类型和计算原因，核对来源表结构与数据 |

DataFrame 聚合和统一窗口使用 `aggregate_parse`、`aggregate_bind`、`aggregate_filter` 等阶段提示。数据库原生查询的列名错误、源库溢出或读取失败可在 `execute` 阶段查看原因。

## 有限数据聚合与时间窗口

### 选择聚合的计算位置

在「查看结果」中打开「计算与执行依据」，或通过 [`describe` 读取结果](#通过接口读取结果)，核对 `basis` 中的计算方式和位置。

| 查询 | `query_mode` | `execution_location` | FlowSQL 收到的数据 |
| --- | --- | --- | --- |
| 已登记数据库的普通查询，包括 `COUNT(*)`、分组和 `HAVING` | `native_sql` | `source` | 源库执行完整查询后返回的结果行 |
| DataFrame 上的分组或全局汇总 | `finite_aggregation` | `local` | 读取本地 DataFrame |
| 数据库单表或 DataFrame 的 `WINDOW TUMBLING` | `finite_aggregation` | `local` | 读取数据库必要的明细列或本地 DataFrame |

表中是直接查询的结果依据。数据库读取的 `source_sql` 显示去掉通道前缀后的实际查询。接入算子时，可在各阶段查看对应的计算依据。

数据库普通查询的过滤、分组相等性、NULL、排序、数值精度、溢出和返回类型由源库决定。不同库可能对大小写或尾部空格分组不同。需要用相同规则比较时，先选择所需的明细列并发布到 DataFrame，再单独提交聚合查询。这样会传输所选明细。

```sql
SELECT app, ms FROM sqlite.work.requests INTO dataframe.details;
SELECT app, AVG(ms) AS latency FROM dataframe.details WHERE ms >= 10 GROUP BY app;
```

原生结果沿用驱动的类型映射。MySQL 和 PostgreSQL 的某些 `SUM` 或 `AVG` 会返回 Decimal。驱动将其映射为双精度浮点数时，如果无法精确表示，例如 `9007199254740995`，查询会失败并指出列名。需要保留十进制原文时，可以在数据库查询中按该库的语法显式转为文本。源库或读取器报错后不会改用其他路径重算。

### 统一聚合与固定窗口

以下查询可以直接使用[快速开始的 CSV](../README.md#查询第一份-csv)，按门店统计每五分钟的订单数和平均订单金额。`ts` 为 Unix 毫秒，`amount` 为以元计的数值。相同的统计也适用于 SQLite、MySQL、PostgreSQL 或 ClickHouse 单表。

```sql
SELECT store, window_start, window_end, window_status,
       COUNT(*) AS n, AVG(amount) AS avg_amount
FROM dataframe.orders
WHERE amount >= 0
GROUP BY store
WINDOW TUMBLING (ts UNIT unix_ms, INTERVAL 5 MINUTE)
INTO dataframe.store_5min;
```

五分钟等于 300,000 毫秒。第一窗 `[0, 300000)` 包含门店 A 和 B 各一笔订单。门店 A 的第二笔订单时间为 `300000`，恰好落在下一窗起点，因此会单独成行。

| 关注点 | 计算口径 |
| --- | --- |
| 范围 | 在 DataFrame 上省略 `WINDOW` 和三个窗口字段可按门店汇总。再省略 `GROUP BY` 和分组列即为全局汇总。至少选择一个聚合函数。 |
| 计数与缺失 | `COUNT(*)` 计行，`COUNT(amount)` 只计非空值。`SUM`、`AVG`、`MIN`、`MAX` 处理整数和有限浮点数，忽略 NULL，全空返回 NULL。空输入的全局统计仍有一行，计数为 0。 |
| 分组 | 键可以是布尔、整数或 UTF-8 文本。NULL 单独成组，文本区分大小写和尾部空格。每个键在 `SELECT` 中出现一次，输出名称唯一，行序不固定。 |
| 时间 | 支持带时区的 Arrow 时间戳，或带 `unix_s`、`unix_ms`、`unix_us`、`unix_ns` 单位的 int64。过滤后时间不能为空，单位须与元数据一致。 |
| 窗口 | 按 UTC Unix 纪元对齐，宽度为正整数个秒、分钟或小时。左闭右开，只输出非空窗口。三个固定窗口字段须显式列出，边界以 Unix 毫秒表示。 |
| 完成状态 | `input_end` 表示已读完有限输入，首尾窗口可能只覆盖部分时段。持续来源的 `watermark` 与 `stopped` 见 [Kafka 流窗口](kafka.md#结构化流时间窗口)。 |

`WHERE` 只保留条件为真的记录。示例会排除金额为空或为负数的订单。要保留金额为空的订单，可用 `WHERE amount IS NULL OR amount >= 0`。统计按输入行计算，不会自动去重或将累计量转成增量。CSV 推断为文本的数字不能直接参与数值聚合。

统一聚合的结果依据包含过滤、分组和窗口规则。固定窗口不能和数据库原生扩展混用，有限输入不接受 `WATERMARK DELAY`。

### 实时分区窗口

要持续汇总事件，选择能独占全部分区、提供逐行分区信息的来源，在 `WINDOW TUMBLING (...)` 后指定 `INTO` 出口并异步执行。出口需要逐批返回交付结果。执行预览中的 `stream_window` 表示实时窗口。[结构化 Kafka 输入](kafka.md#结构化流时间窗口)可发布到 Kafka 事件出口或[直接写入已有数据库表](#实时窗口直接写库)。

窗口结果可以在出口前交给一个显式声明为“单批完成、无跨批状态、保序且输入输出一一对应”的算子：

```sql
SELECT app, window_start, window_end, window_status, COUNT(*) AS n
FROM kafka.requests GROUP BY app
WINDOW TUMBLING (ts UNIT unix_ms, INTERVAL 5 MINUTE)
USING builtin.passthrough INTO kafka.app_5min
```

算子必须保留分组键、窗口起止、`window_status` 和原行序，可在此基础上增加指标列。算子在消费前完成能力和结构绑定；封窗行及正常停止的尾窗逐批变换，只有变换成功且出口全部确认后才确认来源。变换或出口失败时，`result.window.transform`、`result.publication` 和错误阶段用于核对已发范围与未确认来源位置。首期不支持跨批状态、多实体或改变行数的算子，也不恢复算子自身状态。

同一分组跨分区合并。每个分区都出现通过过滤的事件后，最小的分区进度减去 `WATERMARK DELAY` 即为水位，省略延迟时按零计算。水位到达窗口右端时输出 `watermark`，右端点的记录计入下一窗。正常停止会排空尚未封闭的窗口并标为 `stopped`，取消不会补发。

任务详情中的 `result.window` 与 `result.publication` 分别记录输入和交付进度。核对时注意输入记录和输出分组的数量可能不同。

| 字段 | 含义 |
| --- | --- |
| `source_batches`、`acknowledged_batches` | 已取到的数据批数和按来源策略确认成功的批数。没有产生输出的批次也可确认。 |
| `unacknowledged_rows` | 当前未确认批次的输入行数，包含过滤掉的行。确认超时时需向来源核对实际进度。 |
| `watermark_ms`、`partitions_without_progress` | 当前水位和仍缺少有效事件的分区数。水位未知时为 NULL。 |
| `active_groups`、`state_bytes` | 活动分组数和聚合状态占用的预算字节数。 |
| `closed_rows`、`stopped_rows` | 按水位封窗和正常停止时分别确认的输出行数。 |
| `acknowledged_offsets`、`pending_offsets` | 各分区最近处理成功和当前待确认的下一位置。Kafka 的 `commit_policy=none` 只记录处理进度，不提交位点。 |
| `last_delivery` | 最近一次交付的窗口起止、状态、当时已读取的来源批次序号 `source_batch`、本次运行从 1 开始的输出起始行号 `first_row`、批次行数和已确认行数。尾窗排空不会另取来源批次。 |
| `publication` 的四类计数 | `confirmed_rows` 已确认、`rolled_back_rows` 已发送且确认回滚、`not_sent_rows` 未发送、`unknown_rows` 结果未知。 |

出口变慢时暂停取数。某一批输出只得到部分确认、分区归属变化或任务取消时，未完成的输入批次不会继续确认。已经写出的结果可能仍然可见。

### 活动窗口检查点恢复

把固定事件时间窗口保存为[长期任务](durable-tasks.md#核对恢复结果)，开启「服务重启后自动启动」并手动启动一次。输入须为独占消费组的结构化 Kafka 通道，设置 `commit_policy=after_success`，输出须为 Kafka 事件，中间不加算子。保留任务库、通道配置及调度器的持久化 `result_dir`，其中 `window-checkpoints.sqlite` 保存未封窗状态。单份序列化快照上限为 64 MiB。

例如五分钟窗口已收到 `10、NULL、20`，尚未封窗时中断。重启核验通过后再收到 `30、40`，水位越过边界时输出这一窗的 5 行输入、4 个有效值、总和 100 和均值 25。

在长期任务的恢复详情或 `POST /api/tasks/jobs/list` 返回的 `items[].recovery.evidence` 中核对进度。任务记录保留快照引用和摘要。

| 字段 | 核对方法 |
| --- | --- |
| `restored_generation`、`actual_starts` | 本次自动恢复使用的代次和各分区起点。例如分区 0 从 2 续读，分区 1 从 1 续读。 |
| `manifest.generation`、`starts`、`positions` | 当前批次的代次、各分区起点及下一位置。只有 `checkpoint_state=published` 表示已核实全部提交。 |
| `manifest.output`、`publication_id`、`confirmed_rows` | `none` 表示本批无输出，`confirmed` 表示输出已确认，`unknown` 表示交付情况待查。可用发布标识和 `page` 中的窗口、行号查对出口。 |
| `manifest.watermark_ms`、`active_groups`、`state_bytes` | 水位、活动分组数和序列化快照大小。水位未建立时没有该水位值。 |

每批先记录处理意图，再交付封窗结果，持久化活动状态后才确认输入。即使本批没有输出也保存状态。若中断时处于 `candidate`，只有摘要、输出依据、任务修订、计算计划、通道、集群、消费组、完整分区及全部有效提交位点都匹配，才能在取得独占分配并复核实际起点后续算。

看到「待核对」时，先根据 `recovery.reason` 检查持久目录、通道和消费组，再对照出口记录。无法核实的批次不会自动重发，也不会回退到更早代次或重置位点。手动新开运行前应评估缺失和重复风险。正常停止已交付的 `stopped` 尾窗不会重新打开。跨系统交付不保证端到端恰好一次。

### 实时窗口直接写库

要把每个应用的五分钟请求数写入数据库，先登记可写的数据库通道并在目标库中建表。以下是可在 SQLite 文件库、MySQL InnoDB 或 PostgreSQL 的 `public` 模式中使用的表结构。建表语句在数据库客户端执行。

```sql
CREATE TABLE app_5min (
    app TEXT,
    window_start BIGINT NOT NULL,
    window_end BIGINT NOT NULL,
    window_status TEXT NOT NULL,
    n BIGINT NOT NULL
);
```

假设结构化来源 `kafka.requests` 提供文本列 `app` 和 Unix 毫秒整数列 `ts`，SQLite 通道名为 `work`。在 FlowSQL 中异步提交以下查询。使用另外两种数据库时，分别改用 `mysql.work.app_5min` 或 `postgres.work.app_5min`。

```sql
SELECT app, window_start, window_end, window_status, COUNT(*) AS n
FROM kafka.requests GROUP BY app
WINDOW TUMBLING (ts UNIT unix_ms, INTERVAL 5 MINUTE)
INTO sqlite.work.app_5min;
```

- 使用三段表名。任务在订阅前按列名核对整张表，允许列顺序不同。缺列、多列、类型不匹配或可空输出对应非空列都会失败。可在 `result.publication.detail` 查看结构冲突。任务只追加行，不建表、改表或覆盖主键。
- 窗口边界保持 UTC Unix 毫秒。计数和有符号整数用 `BIGINT`，SQLite 也可用 `INTEGER`。均值使用 SQLite `REAL`、MySQL `DOUBLE` 或 PostgreSQL `DOUBLE PRECISION`，允许 NULL。文本可用 `TEXT`，MySQL 长文本可用 `LONGTEXT`。无符号 64 位结果仅支持 MySQL `BIGINT UNSIGNED`。
- 每个输出批次最多 256 个分组，一次只提交一个事务。核对 `result.publication.input_rows` 是否等于四类计数之和。一个窗口可能跨多个事务，单批提交或 `watermark`、`stopped` 标记都不能证明整桶已完整发布。
- 提交结果未知时任务停止，不自动重投。若失败在 `source_ack`，数据库可能已提交，Kafka 位点仍待核对。重提前按最近窗口范围查询目标表，核对分组键和实际消费位点。两端没有共同事务，重放可能重复写入。

### 将汇总结果交给算子

要比较门店的平均订单金额，可以一次提交下面的语句。需启用 `builtin.passthrough` 和 Python Worker 的 `statistic.hist`。如果只需要直方图，可将两行算子调用改成一行 `USING statistic.hist WITH value_column='mean_amount', edges='[0,100,200]'`。

```sql
SELECT store, AVG(amount) AS mean_amount
FROM dataframe.orders WHERE amount >= 0 GROUP BY store
USING builtin.passthrough
THEN statistic.hist WITH value_column='mean_amount', edges='[0,100,200]'
INTO dataframe.distribution;
```

例如两家门店各有金额为 `20、60` 和 `120、160` 的订单。汇总表有两行，均值分别为 40 和 140，直方图每个区间各有一家门店。算子引用汇总后的 `mean_amount`，原始 `amount` 已经不在表中。

- 单个 DataFrame 的全局汇总、分组汇总，以及 DataFrame 或数据库单表的有限固定窗口都能接收这种写法。窗口语句把 `USING` 放在 `WINDOW TUMBLING (...)` 之后。只支持能接收有限表的算子，持续流窗口和托管多实体输出不适用。
- `FROM` 后的过滤先筛选订单。算子后的 `WHERE` 只筛选该级主表。完成全部聚合后才调用首个算子，下一级只收到上一级主表。仅 `INTO` 指定的最终主表会注册为通道。要在其他任务里复用汇总，请单独发布汇总表。
- 在[任务结果](#任务结果与图表)中依次核对 `sql.aggregate`、各算子与 `sql.final`。聚合状态和输出分别受聚合预算约束。汇总、算子主表及附属表、最终快照和清单共同占用本次任务额度，也受实例额度约束。分两次提交时分别计算任务额度。
- 已知的列名或类型错误会在读取明细前报告，运行时才能确定的类型在调用对应算子前检查。聚合或算子失败、取消、快照超限时保留原目标。已保存的阶段结果仍可查阅。

### 直连与分步执行的性能

2026-12-20 在 WSL2 的 Ubuntu 24.04、Core i9-13900H（20 个逻辑 CPU，约 23.5 GiB 内存）上测量。使用 GCC 13.3 Release、Arrow 22 和本地临时目录。表中“直连”一次提交，“分步”先发布具名汇总表，再自动查询这张表并运行相同算子。两组均发布最终 DataFrame，保留所有快照、清单和附属表，使用默认额度。具名表注册包含 CSV 持久化。

- 每种方式各自启动进程，准备好输入与所需服务后，计时从首次调用 Scheduler 的同步执行接口到最终响应。排除构造输入、进程启动、Web、外层任务调度和清理时间。冷指进程内首轮，兼作预热，热取随后 5 轮。每轮使用独立目标并清理历史快照。
- 输入为 3 列 int64。行号 `i` 从 0 开始，金额为 `i % 197`，门店为 `i % 门店数`，时间为 `(i // 100 % 288) * 300000` 毫秒。计算平均金额。普通分组和并发场景接单级透传，三级连续透传接 1 万组。直方图使用真实 Python Worker 和分界点 `[0,100,200]`。窗口按 100 家门店、288 个五分钟窗口汇总后接直方图。
- 延迟按完整链取最近秩。单链场景冷样本只有一次，热样本的 P95 是五次中的最大值。并发吞吐为各轮完成链数之和除以各轮首个提交至最后响应的时间之和。不同机器、文件系统和后台负载都会影响结果。

直连省去一次提交和中间表注册，值得优先用于无需复用汇总的分析。本次 10 万组的热运行中位耗时减少 248 ms，全局聚合增加 45 ms，直方图只差约 2 ms。并发从 1 升到 8 时，两种方式的吞吐都下降。单机小样本受运行顺序和负载影响，不能据此保证提速或生产容量。

前七组各 1,000 万行，后三组各 100 万行。下表给出热运行结果，斜线两侧依次为直连和分步。

| 负载 | P50（ms） | P95（ms） | 峰值 RSS（Scheduler，MiB） | 吞吐（链/秒） |
| --- | ---: | ---: | ---: | ---: |
| 全局 1 行 | 506 / 461 | 535 / 475 | 280 / 282 | 1.97 / 2.16 |
| 100 组 | 1000 / 1112 | 1036 / 1207 | 277 / 279 | 0.99 / 0.89 |
| 1 万组 | 1551 / 1571 | 1711 / 1804 | 281 / 283 | 0.64 / 0.62 |
| 10 万组 | 1950 / 2198 | 2012 / 2389 | 314 / 316 | 0.52 / 0.46 |
| 1 万组直方图 | 3554 / 3556 | 3649 / 3633 | 284 / 286 | 0.28 / 0.28 |
| 1 万组三级透传 | 1539 / 1542 | 1752 / 1596 | 283 / 285 | 0.63 / 0.64 |
| 28,800 组窗口直方图 | 4240 / 4208 | 4350 / 4469 | 301 / 302 | 0.24 / 0.24 |
| 1,000 组 × 1 并发 | 204 / 228 | 210 / 272 | 71 / 73 | 4.90 / 4.27 |
| 1,000 组 × 4 并发 | 997 / 986 | 1155 / 1237 | 76 / 79 | 3.81 / 3.80 |
| 1,000 组 × 8 并发 | 2550 / 2669 | 2716 / 2876 | 82 / 86 | 3.06 / 2.93 |

<details>
<summary>查看冷、热运行的阶段耗时、快照字节和内存</summary>

阶段列是每条链的聚合计算、算子执行和快照发布耗时中位数（ms）。算子执行包括 Python 跨进程调用。端到端还包含绑定、调度和目标发布等开销。快照列按任务额度统计每条链实际写入的字节中位数。每约 10 ms 采样一次进程 RSS，取各轮峰值中的最大值。Worker 含子进程，共享页可能重复计入，短暂峰值也可能漏采。“—”表示未使用 Worker。

| 负载 | 方式 | 轮次 | P50 / P95（ms） | 聚合 / 算子 / 快照 | 快照字节 | Scheduler / Worker（MiB） | 链/秒 |
| --- | --- | --- | ---: | ---: | ---: | ---: | ---: |
| 全局 1 行 | 直连 | 冷 | 546 / 546 | 403.1 / 0.009 / 45.8 | 8057 | 279.8 / — | 1.83 |
| 全局 1 行 | 分步 | 冷 | 534 / 534 | 376.0 / 0.010 / 43.6 | 13266 | 281.6 / — | 1.87 |
| 全局 1 行 | 直连 | 热 | 506 / 535 | 420.7 / 0.002 / 46.2 | 8057 | 280.0 / — | 1.97 |
| 全局 1 行 | 分步 | 热 | 461 / 475 | 366.1 / 0.002 / 45.5 | 13266 | 281.8 / — | 2.16 |
| 100 组 | 直连 | 冷 | 1131 / 1131 | 985.5 / 0.012 / 42.7 | 14765 | 279.8 / — | 0.88 |
| 100 组 | 分步 | 冷 | 1234 / 1234 | 1065.5 / 0.013 / 51.3 | 21671 | 281.7 / — | 0.81 |
| 100 组 | 直连 | 热 | 1000 / 1036 | 916.0 / 0.002 / 48.7 | 14765 | 277.1 / — | 0.99 |
| 100 组 | 分步 | 热 | 1112 / 1207 | 1021.3 / 0.003 / 46.1 | 21671 | 278.9 / — | 0.89 |
| 1 万组 | 直连 | 冷 | 1549 / 1549 | 1374.3 / 0.010 / 57.4 | 489973 | 278.9 / — | 0.65 |
| 1 万组 | 分步 | 冷 | 1813 / 1813 | 1634.6 / 0.012 / 48.7 | 496879 | 280.7 / — | 0.55 |
| 1 万组 | 直连 | 热 | 1551 / 1711 | 1455.7 / 0.002 / 46.9 | 489973 | 281.4 / — | 0.64 |
| 1 万组 | 分步 | 热 | 1571 / 1804 | 1464.2 / 0.003 / 51.1 | 496879 | 283.0 / — | 0.62 |
| 10 万组 | 直连 | 冷 | 1980 / 1980 | 1780.5 / 0.009 / 70.5 | 4809977 | 310.1 / — | 0.51 |
| 10 万组 | 分步 | 冷 | 2266 / 2266 | 2017.5 / 0.010 / 56.8 | 4816883 | 309.3 / — | 0.44 |
| 10 万组 | 直连 | 热 | 1950 / 2012 | 1814.3 / 0.003 / 58.1 | 4809977 | 314.3 / — | 0.52 |
| 10 万组 | 分步 | 热 | 2198 / 2389 | 2016.0 / 0.003 / 57.7 | 4816883 | 316.0 / — | 0.46 |
| 1 万组直方图 | 直连 | 冷 | 3567 / 3567 | 1447.7 / 1852.350 / 59.3 | 382249 | 281.1 / 340.4 | 0.28 |
| 1 万组直方图 | 分步 | 冷 | 3662 / 3662 | 1401.7 / 2049.680 / 60.6 | 401304 | 282.8 / 340.4 | 0.27 |
| 1 万组直方图 | 直连 | 热 | 3554 / 3649 | 1415.5 / 1949.480 / 64.6 | 382249 | 284.1 / 340.9 | 0.28 |
| 1 万组直方图 | 分步 | 热 | 3556 / 3633 | 1448.1 / 2000.880 / 61.6 | 401304 | 285.8 / 340.7 | 0.28 |
| 1 万组三级透传 | 直连 | 冷 | 1583 / 1583 | 1369.3 / 0.017 / 76.9 | 823417 | 279.2 / — | 0.63 |
| 1 万组三级透传 | 分步 | 冷 | 1604 / 1604 | 1340.3 / 0.023 / 86.1 | 830343 | 280.6 / — | 0.62 |
| 1 万组三级透传 | 直连 | 热 | 1539 / 1752 | 1371.6 / 0.009 / 82.6 | 823417 | 283.4 / — | 0.63 |
| 1 万组三级透传 | 分步 | 热 | 1542 / 1596 | 1375.0 / 0.010 / 80.8 | 830343 | 284.8 / — | 0.64 |
| 28,800 组窗口直方图 | 直连 | 冷 | 4279 / 4279 | 2069.5 / 1930.670 / 68.8 | 1896491 | 295.7 / 346.1 | 0.23 |
| 28,800 组窗口直方图 | 分步 | 冷 | 4703 / 4703 | 2184.9 / 2292.360 / 77.4 | 1915453 | 294.9 / 347.5 | 0.21 |
| 28,800 组窗口直方图 | 直连 | 热 | 4240 / 4350 | 2027.1 / 1960.980 / 68.9 | 1896491 | 300.5 / 345.4 | 0.24 |
| 28,800 组窗口直方图 | 分步 | 热 | 4208 / 4469 | 2221.4 / 1887.030 / 68.3 | 1915453 | 302.2 / 347.7 | 0.24 |
| 1,000 组 × 1 并发 | 直连 | 冷 | 292 / 292 | 135.8 / 0.009 / 46.0 | 57969 | 70.7 / — | 3.43 |
| 1,000 组 × 1 并发 | 分步 | 冷 | 295 / 295 | 126.6 / 0.010 / 41.4 | 64875 | 72.5 / — | 3.39 |
| 1,000 组 × 1 并发 | 直连 | 热 | 204 / 210 | 116.2 / 0.002 / 44.4 | 57969 | 71.4 / — | 4.90 |
| 1,000 组 × 1 并发 | 分步 | 热 | 228 / 272 | 130.0 / 0.003 / 48.3 | 64875 | 73.2 / — | 4.27 |
| 1,000 组 × 4 并发 | 直连 | 冷 | 1144 / 1174 | 845.2 / 0.003 / 158.3 | 57969 | 73.5 / — | 3.41 |
| 1,000 组 × 4 并发 | 分步 | 冷 | 1066 / 1066 | 709.2 / 0.003 / 88.0 | 64875 | 75.3 / — | 3.75 |
| 1,000 组 × 4 并发 | 直连 | 热 | 997 / 1155 | 721.5 / 0.003 / 181.2 | 57969 | 76.4 / — | 3.81 |
| 1,000 组 × 4 并发 | 分步 | 热 | 986 / 1237 | 693.6 / 0.004 / 99.6 | 64875 | 78.9 / — | 3.80 |
| 1,000 组 × 8 并发 | 直连 | 冷 | 2527 / 2556 | 1957.3 / 0.004 / 368.4 | 57969 | 76.5 / — | 3.13 |
| 1,000 组 × 8 并发 | 分步 | 冷 | 2725 / 2745 | 2079.4 / 0.004 / 148.3 | 64875 | 79.3 / — | 2.91 |
| 1,000 组 × 8 并发 | 直连 | 热 | 2550 / 2716 | 2047.9 / 0.003 / 372.7 | 57969 | 82.5 / — | 3.06 |
| 1,000 组 × 8 并发 | 分步 | 热 | 2669 / 2876 | 2088.6 / 0.005 / 176.0 | 64875 | 86.2 / — | 2.93 |

</details>

每条链只读一次明细、聚合一次。相同场景的最终结构和数据摘要一致，直连没有具名中间表，清理后均无额外通道。本次成功对照无超限或执行失败。单独的额度测试中，两次提交各自能保存的快照合并到一个任务后，可能在算子或最终快照处超限。请按整条链估算额度，进程内存还包括明细、聚合状态和 Worker 的计算开销。

在已准备构建依赖、Worker Python 环境及 `psutil`、`httpx` 的 Linux 仓库根目录，可通过[基准脚本](../tools/benchmark_finite_aggregate.py)复测。测试构建额外记录耗时、调用次数和共享缓冲，仅用于对照。输出包括每条链的样本和汇总表。

```bash
E=evidence/finite-aggregate-pipeline
cmake -B "$E/release" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_FLAGS=-DFLOWSQL_AGGREGATE_PROBE src
cmake --build "$E/release" -j8 --target test_operator_contract_python
python3 tools/benchmark_finite_aggregate.py "$E/release/output/test_operator_contract_python" "$E/matrix"
```

### SQLite 查询结果的类型

使用 [E02 的示例数据](#e02sqlite-整数求和与跨来源窗口对照)，以下两条语句可依次单独提交。第一条由 SQLite 过滤并按应用求均值，只返回一行。第二条在 DataFrame 上求和，两次结果都是浮点数 `15.0`。

```sql
SELECT app, AVG(ms) AS latency FROM sqlite.work.requests
WHERE ms >= 10 GROUP BY app INTO dataframe.source_mean;
SELECT SUM(latency) AS total FROM dataframe.source_mean;
```

在第一条的 `GROUP BY app` 后加上 `HAVING COUNT(*) > 0`，计算位置和结果都不变。单独执行 `SELECT COUNT(*) FROM sqlite.work.requests` 也由 SQLite 计算，返回一行，值为 5。

已有声明、托管结构或已绑定的计算列在零行时仍保留类型。例如，已绑定的 `COUNT` 是非空整数，`AVG` 是可空浮点数。简单单表的 `SUM`、`MIN`、`MAX` 优先按非空返回值确定类型。零行或全 NULL 时，使用可确认的输入列声明。其他未绑定表达式按首个非 NULL 值确定类型。整数保留 64 位精度，实数使用双精度，文本 `'001'` 保留前导零，二进制保留原始字节。超出浏览器安全整数范围的值可在任务明细核对，不能用于定量绘图。

如果报错，按提示中的列序号（从 1 开始）和列名检查查询。

| 读取提示 | 处理方式 |
| --- | --- |
| `empty result` 或 `all NULL` | 未知类型的表达式没有返回行或没有非空值。检查筛选条件和空值，或改为读取有明确声明的字段。 |
| `probe limit exceeded` | 在前 4096 行、累计 4 MiB 的探测范围内无法确定所有列。已知列也计入字节数，可先缩小投影或调整行序。 |
| `storage type conflict` | 同一列出现与已确定类型不符的值。检查源数据，必要时在 SQLite 表达式中显式统一非空值的类型。 |

## 任务类型与结束方式

先用 [SQL 任务能力矩阵](../README.md#sql-任务能力矩阵)确认来源、持续性和长期任务资格。工作台自动选择入口。程序通过 Web 发送 JSON，以下接口均用 `POST`。

| 操作 | 路径 | 请求和返回要点 |
| --- | --- | --- |
| 分类单条语句 | `/api/tasks/sql/classify` | 请求字段为 `sql`，返回 `command_kind`、`task_kind`、`requires_async` |
| 分析一段 SQL | `/api/tasks/sql/analyze` | 请求字段为 `sql_text`，执行语句还返回 `statement_count`、`statements`、`statement_kinds`，批流组合的 `task_kind` 为 `mixed` |
| 批执行 | `/api/tasks/batch/execute` | `sql_text`、可选 `mode` 和 `timeout_s`。默认 `async`。若任一句要求异步，整批都不能选 `sync` |
| 单条流式执行 | `/api/tasks/stream/execute` | `sql_text`、`execution_kind=single`、可选 `timeout_s`。恰好一条，显式指定一个流式算子和 `INTO` |
| 流式或混合任务组 | `/api/tasks/stream/execute` | `sql_text`、`execution_kind=group`、`group_mode=dag`，可设置运行和共享就绪超时 |

分类按实际 `FROM` 来源进行。它不会验证所有参数、字段、凭证或出口写权限。`DESC` 交给[说明接口](data-semantics.md#程序接口)，不要与执行语句一起提交。多语句用分号分隔，换行不拆句，字符串或注释中的分号保留，避免 `;;` 空语句。

例如，导入[订单 CSV](../README.md#查询第一份-csv) 后，可向 `/api/tasks/batch/execute` 发送下面的请求。两条语句均从已存在的表读取，第二条在第一条成功后执行。任一句失败，后续语句停止，已完成的外部写入不会统一回滚。

```json
{
  "mode": "async",
  "timeout_s": 120,
  "sql_text": "SELECT COUNT(*) AS orders FROM dataframe.orders; SELECT store, AVG(amount) AS mean_amount FROM dataframe.orders GROUP BY store;"
}
```

### 任务组与流式通道

按上游在前、下游在后的顺序书写。调度器用前面语句的 `INTO` 与后面语句的 `FROM` 建立依赖。组内 Stream 节点可省略 `USING`，此时使用 `builtin.passthrough_stream`。单条 Stream 仍须显式写出算子。不要在请求中另传节点表或共享组定义。[单条示例](#e05单条流式查询与正常停止)和[两类 DAG 示例](#e06流式与混合任务的依赖关系)包含创建通道、提交和停止请求。

- 每组 2～64 条语句，合计 SQL 文本最多 256 KiB，最多 256 条依赖边、16 组同源共享。单条语句分类上限为 64 KiB。
- 多个节点写入同一 Stream 通道时，通道须支持多写者且生产者额度足够。组内同一非 Stream 目标只允许一个写者。Stream 写数据库时要指定到表，不能只写数据库通道名。
- `timeout_s` 是非负整数秒，0 表示不设任务时限。任务组另可给出正整数 `share_set_ready_timeout_s`，默认 30 秒，若总时限更短则按总时限计算。单条执行不接受这个组参数。

通道管理使用 `/api/channels/stream/` 下的 `definitions/query` 查看可创建类型，`query` 查看实例，`add`、`modify` 维护 `type`、`name`、`role` 和 `options`。先停止占用通道的任务。`reset` 用原配置重建运行态，内存队列中的数据和结束标记会清空。`remove` 删除通道定义。文件和持续采集来源另有各自的持久化与占用规则。

### 共享消费与运行观测

多个独立的单条 Stream 任务可以共享同一组实际来源。后加入的任务只收到加入后的批次。停止一个订阅不会停止其他订阅。任务组内自动建立的固定广播组则要等待成员就绪。Kafka 消费组的分区分配另见 [Kafka 通道](kafka.md#结构化事件)。

同源任务必须使用一致的来源 `WHERE`。系统去掉首尾空白后比较条件文本，不推断两种写法是否逻辑等价。需要不同条件时，应先确定能否拆成独立输入或在下游分别处理。

向 `/api/tasks/stream/status` 提交 `task_id` 查看单次运行，或向 `/api/tasks/stream/list` 提交 `{}` 查看列表。共享时可核对 `shared_hub_id`、`shared_source_keys` 和 `subscriber_count`。`subscriber_stats` 中的 `lag` 表示当前队列积压，`dropped_batches` 和 `dropped_rows` 记录丢弃。慢订阅者的队列满时可能丢失批次，积压回到零也不能证明数据完整。

### 停止、取消与失败处理

| 标识 | 何时使用 |
| --- | --- |
| `task_id` | 一次执行的 Web 标识。向 `/api/tasks/result` 查结果，向 `/api/tasks/stream/status`、`/api/tasks/stream/stop` 查或停单条 Stream 和整组任务 |
| `runtime_task_id` | 调度器运行实例。内部 Batch 状态与停止使用它，不能替代 Web 请求中的 `task_id` |
| `job_id` | 长期任务定义。每次启动产生独立 `task_id`，启停与修订检查见[长期任务接口](durable-tasks.md#http-接口) |
| `run_id` | 一次 NPM 托管分析。查询数据库时用 `__npm_run_id` 限定该次运行 |

**正常停止**会排空已接收的数据。对长期任务使用「停止」。内部持续 Batch 可向 Scheduler 的 `/scheduler/batch/stop` 提交 `runtime_task_id` 和 `mode=stop`。**立即取消**只保留已交付的数据，不保证补发尾窗或会话终态。普通异步 Batch 的 Web 接口 `/api/tasks/cancel` 使用 `task_id` 请求取消。单条 Stream 使用停止接口，不支持强制取消。请求已受理后仍需等到终态，并核对出口确认。

Batch 执行的 Web 代理等待上游读取的时限为 30 秒，与 `timeout_s` 独立。耗时查询优先异步提交。同步请求遇到 `service unreachable` 或响应丢失时，先按任务 ID 或 SQL [查找原任务](#查找任务)，核对数据库、Kafka 等出口后再决定是否重提，避免重复写入。

| 常见错误码 | 处理方式 |
| --- | --- |
| `STREAM_SQL_USE_STREAM_API`、`BATCH_SQL_USE_BATCH_API` | 重新分类，按整段 SQL 的类型选择入口 |
| `ASYNC_EXECUTION_REQUIRED` | 检查持续来源和轮询算子，改用异步 Batch |
| `STREAM_GROUP_SQL_TEXT_INVALID` | 检查语句数、分号、空语句及是否误传组参数 |
| `STREAM_GROUP_SOURCE_MISMATCH`、`SHARED_SOURCE_WHERE_MISMATCH` | 分别核对实际来源集合和来源过滤文本 |
| `STREAM_GROUP_SINK_CAPABILITY_MISMATCH`、`STREAM_GROUP_NON_STREAM_SINK_MULTI_WRITER` | 检查目标的多写能力，必要时拆分出口 |
| `STREAM_GROUP_SHARE_SET_READY_TIMEOUT`、`STREAM_GROUP_TIMEOUT` | 分别检查同源成员就绪情况和整个任务组仍在等待的节点 |
| `RESULT_CAPTURE_FAILED` | 快照保存失败，先核对已经确认的外部写入 |

## 查找任务

SQL 工作台在编辑器下方提供「任务历史 / 长期任务」两个页签。任务历史可按任务 ID 或完整 SQL 的部分文字搜索；长期任务按名称搜索。点击「搜索」或按回车应用条件，清空搜索框恢复全部记录。搜索覆盖全部保留记录，再按每页 20 条分页；切换页签保留 SQL 草稿及两个列表各自的搜索条件、页码。

程序查询历史使用 `POST /api/tasks/list`，请求字段为 `page`、`page_size`、`status` 和 `search`。`search` 为可选字符串，按任务 ID 或完整 SQL 做字面子串匹配，ASCII 大小写不敏感，可与状态条件合用；返回的 `total` 是匹配总数。长期任务的保存和启停详见[长期任务](durable-tasks.md)。

## 任务结果与图表

有限表结果保存为不可变快照。「查看结果」可以按语句、阶段和数据集切换，历史结果保留当时的数据与依据。覆盖同名 DataFrame、变更说明或停用算子都不会改写快照。算子阶段的快照记录该算子 `WHERE` 之前的输出，过滤后的结果可从下游或最终输出查看。

- **数据**包含主表和算子发布的附属表。每页 100 行，NULL 单独标识，大整数保留精确值。列头说明按位置区分同名字段。
- **图表**优先展示算子预设的视图，也可从普通查询的已有字段绘制柱状图、折线图或散点图。自选坐标只改变当前视图。图表随选区联动，完整记录可在数据页查看。[统计分析](exploration.md#标准统计与探索算子)会标明展示样本和完整计算范围。
- **快照保存期限**由 Scheduler 管理。默认每任务 64 MiB、实例 1 GiB、保留 7 天。过期不会自动重查。若外部写入已成功而快照失败，`RESULT_CAPTURE_FAILED` 会附已确认的写入信息，重提之前应先核对出口。
- **保存报告**需要登录诊断工作台并具备报告写权限。报告复制数据集、依据和预设视图，每表最多 65,536 行，合计最多 64 MiB。保存成功后独立于任务的删除和过期。详见[证据与报告](diagnosis.md#证据与报告)。

[实时窗口](#实时分区窗口)把分组结果写入指定出口，任务中保留水位、活动分组数和发布确认摘要。持续 NPM 则通过[托管结果](npm.md#保存所有实体并查询)查询各实体。

### 通过接口读取结果

先向 `POST /api/tasks/result` 提交 `task_id`，从 `results` 选择语句和阶段的 `result_id`。以下操作均在 `POST /api/tasks/results/` 下，请求都含这两个标识。完整字段见[结果接口 Schema](../config/task-results/api.schema.json)。

| 操作 | 其他请求字段 | 用途 |
| --- | --- | --- |
| `describe` | 无 | 查看可用状态、数据集、字段、依据与图形。主表标识为 `primary` |
| `read` | `dataset_id`，可选 `offset`、`limit`、`lease_id` | 按零基偏移读页，默认 100 行，最多 1,000 行 |
| `select` | 在 `read` 基础上可带 `row_indices`、`view_id`、`conditions` | 最多 5,000 个行号、8 个条件。视图按声明映射追查成员，条件使用 `field_id`、`op` 和 `value`，支持 `eq`、`gte`、`lte` |
| `lease` | `action=acquire` 和 `ttl_ms`，或 `action=release` 和 `lease_id` | 跨页读取前申请最长 300,000 毫秒的租约，读完释放。结果到期后已有租约可用到租期结束 |

例如，向 `/api/tasks/results/read` 发送以下内容，先替换两个示例标识。

```json
{"task_id":"task_example","result_id":"result_example","dataset_id":"primary","offset":0,"limit":100}
```

按 `fields` 的位置解释 `rows`，保留 NULL 和带类型的精确文本。根据 `has_more` 继续读取，用本页实际行数增加 `offset`。每次响应最多 1 MiB，遇到 `RESULT_PAGE_LIMIT` 时减小 `limit` 并从相同偏移重试。单行仍超限时应报告失败，不能跳过该行。`RESULT_EXPIRED` 表示结果或租约已过期，服务不会自动重跑查询。

## 查询示例

以下示例按输入类型分组。每个请求记录包含 `method`、`path` 和 `body`，向 Web 地址提交时只发送 `body`。示例中的内置算子需已激活，E03 和 E04 还分别需要 NPM 和 Baseliner。示例中的通道名称用于独立示例环境，避免覆盖同名业务数据。

<details>
<summary>示例输入与所需通道</summary>

`FLOWSQL_EXAMPLE_DIR` 指向空的专用目录。下方 Python 示例生成 CSV、SQLite 和一份 DNS 抓包。Catalog 的 `data_dir` 对应目录内的 `dataframes/`，SQLite 通道 `work` 对应 `work.db`。`${EXAMPLE_DIR}` 是 Scheduler 可读的目录绝对路径。

<!-- workflow:SETUP -->
```python
import os, socket, sqlite3, struct
from pathlib import Path

root = Path(os.environ['FLOWSQL_EXAMPLE_DIR'])
(root / 'dataframes').mkdir(parents=True, exist_ok=True)
(root / 'dataframes/samples.csv').write_text('name,value\nalpha,1\nbeta,2\ngamma,3\n')
requests = [(0, 'a', 10), (1000, 'a', 20), (299999, 'b', 8), (300000, 'a', 7), (300000, 'a', 5)]
(root / 'dataframes/requests.csv').write_text('ts,app,ms\n' + ''.join(f'{t},{app},{ms}\n' for t, app, ms in requests))
(root / 'dataframes/series.csv').write_text('id,t,v\n' + ''.join(f'1,{t},{100 + t % 3}.0\n' for t in range(40)))
with sqlite3.connect(root / 'work.db') as db:
    db.execute('CREATE TABLE requests(ts INTEGER, app TEXT, ms INTEGER)')
    db.executemany('INSERT INTO requests VALUES(?,?,?)', requests)
    db.execute('CREATE TABLE samples(name TEXT, value INTEGER)')
    db.executemany('INSERT INTO samples VALUES(?,?)', [('alpha', 1), ('beta', 2), ('gamma', 3)])

# 固定 Ethernet/IPv4/UDP DNS，一问一答，采集时间相差 10 ms。
question = b'\x07example\x03com\x00' + struct.pack('!HH', 1, 1)
query = struct.pack('!6H', 0x1234, 0x0100, 1, 0, 0, 0) + question
answer = struct.pack('!6H', 0x1234, 0x8180, 1, 1, 0, 0) + question
answer += b'\xc0\x0c' + struct.pack('!HHIH', 1, 1, 60, 4) + socket.inet_aton('192.0.2.20')
def packet(src, dst, sport, dport, payload):
    udp = struct.pack('!4H', sport, dport, 8 + len(payload), 0) + payload
    ip = struct.pack('!BBHHHBBH4s4s', 0x45, 0, 20 + len(udp), 1, 0, 64, 17, 0,
                     socket.inet_aton(src), socket.inet_aton(dst))
    checksum = sum(struct.unpack('!10H', ip))
    checksum = (checksum & 65535) + (checksum >> 16)
    checksum = (checksum & 65535) + (checksum >> 16)
    ip = ip[:10] + struct.pack('!H', (~checksum) & 65535) + ip[12:]
    return bytes.fromhex('0200000000020200000000010800') + ip + udp
with (root / 'dns.pcap').open('wb') as capture:
    capture.write(struct.pack('<IHHIIII', 0xa1b2c3d4, 2, 4, 0, 0, 65535, 1))
    for micros, frame in [(0, packet('10.0.0.1', '8.8.8.8', 53000, 53, query)),
                          (10000, packet('8.8.8.8', '10.0.0.1', 53, 53000, answer))]:
        capture.write(struct.pack('<IIII', 1, micros, len(frame), len(frame)) + frame)
```

</details>

### E01：CSV 注册与独立参数链

两个 `builtin.passthrough` 各自绑定 `WITH` 参数。`csv_copy` 保留输入中的三行 `name`、`value` 数据。

<details>
<summary>双算子查询请求</summary>

<!-- workflow:E01 -->
```json
{"method":"POST","path":"/api/tasks/batch/execute","body":{"mode":"sync","sql_text":"SELECT * FROM dataframe.samples USING builtin.passthrough WITH delay_ms=1 THEN builtin.passthrough WITH delay_ms=0 INTO dataframe.csv_copy"}}
```

</details>

### E02：SQLite 整数求和与跨来源窗口对照

同一份输入按 `value >= 2` 过滤后，两个整数的和为 5。对请求记录做相同的窗口查询，CSV 和 SQLite 各得到三组统计。

<details>
<summary>求和与窗口查询请求</summary>

<!-- workflow:E02 -->
```json
{"method":"POST","path":"/api/tasks/batch/execute","body":{"mode":"sync","sql_text":"SELECT SUM(value) FROM sqlite.work.samples WHERE value >= 2 INTO dataframe.sqlite_total"}}
```

<!-- workflow:E02-WINDOW -->
```json
{"method":"POST","path":"/api/tasks/batch/execute","body":{"mode":"sync","sql_text":"SELECT app, window_start, window_end, window_status, COUNT(*) AS n, AVG(ms) AS avg_ms FROM dataframe.requests WHERE ms >= 0 GROUP BY app WINDOW TUMBLING (ts UNIT unix_ms, INTERVAL 5 MINUTE) INTO dataframe.app_5min"}}
```

<!-- workflow:E02-RECHECK -->
```json
{"method":"POST","path":"/api/tasks/batch/execute","body":{"mode":"sync","sql_text":"SELECT app, window_start, window_end, window_status, COUNT(*) AS n, AVG(ms) AS avg_ms FROM sqlite.work.requests WHERE ms >= 0 GROUP BY app WINDOW TUMBLING (ts UNIT unix_ms, INTERVAL 5 MINUTE) INTO dataframe.db_5min"}}
```

</details>

| app | window_start | window_end | window_status | n | avg_ms |
| --- | ---: | ---: | --- | ---: | ---: |
| a | 0 | 300000 | input_end | 2 | 15 |
| a | 300000 | 600000 | input_end | 2 | 6 |
| b | 0 | 300000 | input_end | 1 | 8 |

### E03：固定 PCAP 的 Basic、Session 与 DNS

一问一答的抓包产生一个 IPv4 UDP 会话和一条成功响应的 DNS 事务。`observing` 选择前台结果，两段目标 `sqlite.work` 另存所有启用实体。详见 [NPM 流量标签](npm.md#流量标签)。

<details>
<summary>文件通道、标签规则与结果查询</summary>

`${LABELS_B64}` 代表下方 YAML 的 UTF-8 Base64 编码，`${LABEL_REF}` 取发布响应中的 `exact_reference`。`${RUN_ID}` 取 `dns_runs` 中本次运行的 `run_id`，与 Web 任务标识分开。

<!-- workflow:E03-SOURCE -->
```json
{"method":"POST","path":"/api/channels/stream/add","body":{"type":"pcapfile","name":"dns_capture","role":"source","options":{"path":"${EXAMPLE_DIR}/dns.pcap","format":"pcap"}}}
```

<!-- workflow:DNS-LABELS -->
```yaml
api_version: flowsql.io/flow-labeling
kind: FlowLabelingSet
metadata:
  name: workflow-dns
spec:
  engine:
    type: dpdk-acl
    categories: 1
    algorithm: default
    numa_socket_id: any
    max_runtime_bytes: 33554432
    limits:
      max_labels: 10
      max_logical_rules: 10
      max_compiled_rules: 20
      max_expanded_fields: 64
      reject_duplicate_label_priorities: true
  labels:
    - id: 1002
      priority: 100
      name: dns
  rules:
    - id: dns-udp
      label_id: 1002
      direction: bidirectional
      matches:
        - field: transport_protocol
          value: 17
          mask: 255
        - field: destination_port
          min: 53
          max: 53
```

<!-- workflow:E03-CONFIG -->
```json
{"method":"POST","path":"/api/channels/config/publish","body":{"name":"workflow-dns","expected_current_revision":0,"format":"yaml","schema_id":"flowsql.io/flow-labeling","content_base64":"${LABELS_B64}","original_filename":"workflow-dns.yaml","change_note":"isolated example"}}
```

<!-- workflow:E03-BASIC -->
```json
{"method":"POST","path":"/api/tasks/batch/execute","body":{"mode":"sync","sql_text":"SELECT * FROM pcapfile.dns_capture USING npm.basic WITH features='basic,session',observing='basic_ipv4',parameters='{\"schema_version\":1,\"core\":{\"result_mode\":\"final\"}}' INTO dataframe.dns_basic"}}
```

<!-- workflow:E03-SESSION -->
```json
{"method":"POST","path":"/api/tasks/batch/execute","body":{"mode":"sync","sql_text":"SELECT * FROM pcapfile.dns_capture USING npm.basic WITH features='basic,session',observing='session_ipv4',parameters='{\"schema_version\":1,\"core\":{\"result_mode\":\"final\"}}' INTO dataframe.dns_session"}}
```

<!-- workflow:E03-DNS -->
```json
{"method":"POST","path":"/api/tasks/batch/execute","body":{"mode":"sync","sql_text":"SELECT * FROM pcapfile.dns_capture USING npm.basic WITH features='basic,session,labeling,dns',observing='dns_transaction_ipv4',parameters='{\"schema_version\":1,\"core\":{\"labeling\":\"${LABEL_REF}\",\"result_mode\":\"final\"},\"dns\":{\"primary_label_ids\":[1002]}}' INTO sqlite.work"}}
```

<!-- workflow:E03-RUN -->
```json
{"method":"POST","path":"/api/tasks/batch/execute","body":{"mode":"sync","sql_text":"SELECT * FROM sqlite.work.npm_result_runs WHERE input_namespace='pcapfile.dns_capture' INTO dataframe.dns_runs"}}
```

<!-- workflow:E03-QUERY -->
```json
{"method":"POST","path":"/api/tasks/batch/execute","body":{"mode":"sync","sql_text":"SELECT * FROM sqlite.work.npm_dns_transaction_ipv4_final WHERE __npm_run_id='${RUN_ID}' INTO dataframe.dns_transaction"}}
```

</details>

### E04：独立快照的评估、预测与模型

`series` 含 40 个时间桶。每次评估向前预测两个桶，得到 40 行评估和 80 行预测。预测的 `observed` 为 NULL，最终模型参数独立保存在 `workflow_models`。

<details>
<summary>带有完整基线参数的查询</summary>

<!-- workflow:E04 -->
```json
{"method":"POST","path":"/api/tasks/batch/execute","body":{"mode":"sync","sql_text":"SELECT * FROM dataframe.series USING explore.baseliner WITH parameters='{\"schema_version\":1,\"task_key\":\"workflow-baseline\",\"source\":\"dataframe.series\",\"mode\":\"snapshot\",\"clock\":{\"bucket_seconds\":60,\"timezone\":\"UTC\"},\"calendar\":{\"calendar_id\":\"cn-holiday\",\"calendar_version\":\"2026.1\"},\"forecast\":{\"horizon_buckets\":2},\"datasets\":[{\"id\":\"d\",\"fields\":{\"id\":\"uint64\",\"t\":\"int64\",\"v\":\"float64\"},\"scope\":{\"begin_bucket\":0,\"end_bucket\":40,\"consistency\":\"dataframe_snapshot\"},\"series_keys\":[\"id\"],\"deduplicate\":{\"keys\":[\"id\",\"t\"],\"on_duplicate\":\"require_equal\"},\"bucket\":{\"column\":\"t\",\"unit\":\"bucket_id\"},\"metrics\":[{\"id\":\"v\",\"kind\":\"value\",\"column\":\"v\",\"feature_type\":\"value_basic\",\"profile\":\"default\"}]}]}',model_output='dataframe.workflow_models' INTO sqlite.work.workflow_baseline"}}
```

</details>

### E05：单条流式查询与正常停止

有限示例来源输出 6 行后关闭。持续 `ring` 即使没有数据也保持运行，使用提交返回的 `${STREAM_TASK_ID}` 可以正常停止。

<details>
<summary>有限输入和持续输入的请求</summary>

<!-- workflow:E05-SOURCE -->
```json
{"method":"POST","path":"/api/channels/stream/add","body":{"type":"tcp_session_mock","name":"workflow_stream_single","role":"source","options":{"mode":"none","total_records":6,"batch_rows":2,"emit_interval_ms":1,"partition_count":1,"ring_size":16,"overflow":"block","ring_mode":"spsc"}}}
```

<!-- workflow:E05 -->
```json
{"method":"POST","path":"/api/tasks/stream/execute","body":{"execution_kind":"single","sql_text":"SELECT * FROM tcp_session_mock.workflow_stream_single USING builtin.passthrough_stream INTO dataframe.workflow_stream_single_out"}}
```

<!-- workflow:E05-LIVE-SOURCE -->
```json
{"method":"POST","path":"/api/channels/stream/add","body":{"type":"ring","name":"workflow_idle_source","role":"source","options":{"ring_mode":"spsc","ring_size":16,"overflow":"block","finite":false}}}
```

<!-- workflow:E05-LIVE-SINK -->
```json
{"method":"POST","path":"/api/channels/stream/add","body":{"type":"ring","name":"workflow_idle_sink","role":"sink","options":{"ring_mode":"spsc","ring_size":16,"overflow":"block","finite":false}}}
```

<!-- workflow:E05-LIVE -->
```json
{"method":"POST","path":"/api/tasks/stream/execute","body":{"execution_kind":"single","sql_text":"SELECT * FROM ring.workflow_idle_source USING builtin.passthrough_stream INTO stream.workflow_idle_sink"}}
```

<!-- workflow:E05-STOP -->
```json
{"method":"POST","path":"/api/tasks/stream/stop","body":{"task_id":"${STREAM_TASK_ID}"}}
```

</details>

### E06：流式与混合任务的依赖关系

第一组由两个流式节点传递 6 行数据，中间 `ring` 会继续等待输入，需用组任务标识停止。第二组将批节点和流式节点连接起来，输出 `samples.csv` 的 3 行记录。

<details>
<summary>通过中间通道连接多条 SQL</summary>

<!-- workflow:E06-STREAM-SOURCE -->
```json
{"method":"POST","path":"/api/channels/stream/add","body":{"type":"tcp_session_mock","name":"workflow_stream_group_source","role":"source","options":{"mode":"none","total_records":6,"batch_rows":3,"emit_interval_ms":1,"partition_count":1,"ring_size":16,"overflow":"block","ring_mode":"spsc"}}}
```

<!-- workflow:E06-STREAM-MID -->
```json
{"method":"POST","path":"/api/channels/stream/add","body":{"type":"ring","name":"workflow_stream_group_mid","role":"both","options":{"ring_mode":"spsc","ring_size":16,"overflow":"block","finite":false}}}
```

<!-- workflow:E06-STREAM -->
```json
{"method":"POST","path":"/api/tasks/stream/execute","body":{"execution_kind":"group","group_mode":"dag","sql_text":"SELECT * FROM tcp_session_mock.workflow_stream_group_source USING builtin.passthrough_stream INTO stream.workflow_stream_group_mid; SELECT * FROM stream.workflow_stream_group_mid USING builtin.passthrough_stream INTO dataframe.workflow_stream_group_out;"}}
```

<!-- workflow:E06-STREAM-STOP -->
```json
{"method":"POST","path":"/api/tasks/stream/stop","body":{"task_id":"${STREAM_TASK_ID}"}}
```

<!-- workflow:E06-MIXED-MID -->
```json
{"method":"POST","path":"/api/channels/stream/add","body":{"type":"ring","name":"workflow_mixed_mid","role":"both","options":{"ring_mode":"spsc","ring_size":16,"overflow":"block","finite":false}}}
```

<!-- workflow:E06-MIXED -->
```json
{"method":"POST","path":"/api/tasks/stream/execute","body":{"execution_kind":"group","group_mode":"dag","sql_text":"SELECT * FROM dataframe.samples INTO stream.workflow_mixed_mid; SELECT * FROM stream.workflow_mixed_mid USING builtin.passthrough_stream INTO dataframe.workflow_mixed_out;"}}
```

</details>

### 网卡与 Kafka 的查询模板

以下模板（`conditional_template`）只展示通道搭配，未执行真实网卡或 Broker 操作。`${…}` 代表已有通道名称，`${DB}` 代表两段数据库目标。

| 方向 | SQL | 适用范围 |
| --- | --- | --- |
| C01 网卡 → NPM | `SELECT * FROM netadapter.${CAPTURE} USING npm.basic WITH features='basic,session' INTO ${DB}` | 持续采集，托管多个结果实体 |
| C02 JSON → DataFrame | `SELECT * FROM kafka.${LOG_SOURCE} INTO dataframe.log_samples` | 已声明字段映射的结构化来源 |
| C03 DataFrame → JSON | `SELECT * FROM dataframe.csv_copy INTO kafka.${RESULT_SINK}` | 每行发布一条消息 |
| C04 原始包 → NPM | `SELECT * FROM kafka.${PACKET_SOURCE} USING npm.basic WITH features='basic,session' INTO ${DB}` | 保留采集时间和观测域的原始报文 |
| C05 网卡 → 原始包 | `SELECT * FROM netadapter.${CAPTURE} INTO kafka.${PACKET_SINK}` | 仅支持原始包直通，不能附加投影、过滤或算子 |
