# Kafka 接入与发布

Kafka 可以把日志和业务事件送到 FlowSQL，也可以把分析结果送给其他系统。对多处采集、集中分析的网络场景，原始包通道还会保留以太网报文、观测域和采集进度。

| 数据与方向 | 通道用途 | 典型结果 |
| --- | --- | --- |
| 结构化 JSON 输入 | 把每条消息映射成一行有类型的数据 | 在 SQL 中按字段过滤、计算和汇总 |
| 结构化 JSON 输出 | 将查询结果发布成事件或按键更新的完整快照 | 下游按业务键、版本和确认状态消费 |
| 原始包输出 | 将网卡采集的报文及当次采集信息一起发布 | 远端能按原始采集时间分析流量 |
| 原始包输入 | 从专用 Topic 取得 `flowsql_packet` | 供 [NPM](npm.md) 分析会话与协议 |

## 连接与通道

「通道管理 → Kafka 通道」把连接和数据用途分开管理。连接保存 Broker 地址与认证方式。一个具名通道引用一个连接和一个 Topic，角色为读取 `source`、发布 `sink` 或双向 `both`。读取需要消费组，双向通道分别定义输入与输出格式。

- **认证**支持 PLAINTEXT、SSL、SASL_PLAINTEXT 和 SASL_SSL。SASL 可选 PLAIN、SCRAM-SHA-256/512、GSSAPI 或 OAUTHBEARER。TLS 校验服务端证书链和主机名，可配置客户端证书。
- **状态**区分配置已保存、连接验证结果和读写能力。「验证」检查已保存版本，「验证草稿」检查表单内容。验证覆盖连接、认证和元数据，不创建 Topic，不读写消息或提交位点。实际消费、发布还需要相应权限。
- **配置保留**由 Kafka 插件管理。原生状态目录优先取 `FLOWSQL_KAFKA_STATE_DIR`，否则使用 `$XDG_STATE_HOME/flowsql/kafka` 或 `$HOME/.local/state/flowsql/kafka`。Compose 使用 `kafka-state` 卷。配置、数据库和原主密钥需一起备份。活动任务绑定已打开的配置版本。

## 结构化事件

例如，消息 `{"host":"api-1","time":1700000000000,"value":1024}` 可以声明为以下三列。`path` 使用 JSON Pointer，列的单位可供 SQL 和[字段说明](data-semantics.md)读取。

| 来源路径 | 字段 | 类型与含义 |
| --- | --- | --- |
| `/host` | `host` | `utf8`，主机名 |
| `/time` | `time_ms` | `int64`，`unix_ms` 事件时间 |
| `/value` | `value` | `float64`，本次记录的数值 |

每条消息须为一个 UTF-8 JSON 对象。字段按显式类型读取，缺失或空值只允许出现在可空列。非法消息会使任务失败，避免无提示地少算数据。附加列 `__kafka_topic`、`__kafka_partition`、`__kafka_offset`、`__kafka_timestamp_ms` 和 `__kafka_key` 用来追查消息身份与来源。

来自 Kafka 的持续查询使用[异步批任务](sql-workflow.md#任务类型与结束方式)。独立分析需要独立消费组。同组消费者会分摊分区，来自不同分区的消息没有全局顺序保证。

[仓库自带的 Kafka 示例](../tools/kafka-manual.sh)也采用这三个非空字段。它使用 PLAINTEXT，本机地址为 `127.0.0.1:19092`，同一示例网络中的容器地址为 `manual-kafka:9092`。在[本地验证](#本地验证输入和发布)中，输入通道 `metrics` 读取 `flowsql.manual.source`，消费组为 `flowsql_manual`。输出通道 `host_events` 发布到 `flowsql.manual.sink`，结构化信封使用实体 `host_events`、Schema 版本 1、`event` 语义，无需指定业务键。

### 字段映射与失败条件

每个来源配置 1～128 个唯一列名，`__kafka_` 前缀留给系统。字段类型可选 `bool`、`int64`、`uint64`、`float64` 和 `utf8`。时间使用 `int64` 并声明 `unix_s`、`unix_ms`、`unix_us` 或 `unix_ns`。JSON Pointer 从 `/` 开始，键名里的 `/` 写作 `~1`，`~` 写作 `~0`。

例如 `/time` 取消息里的 `time`，SQL 使用映射后的 `time_ms`。输入可以有额外字段，但字符串 `"1024"` 不会自动转换成数值。缺失必填字段、类型不符或消息超限时，先按来源、分区和位点核对消息，再决定怎样修正和重放。调大批次行数不能解决单条消息超限。

### 本地验证输入和发布

本例在同一台开发机上原生运行 FlowSQL，用 Docker Compose 启动[专用单节点 Kafka](../config/docker-compose-kafka-manual.yml)。需要 Docker、Compose 和 Python 3。脚本只管理手动示例环境。启动 FlowSQL 后，在仓库根目录的另一个终端运行以下命令。

```bash
./tools/kafka-manual.sh up
./tools/kafka-manual.sh status
```

1. 在「通道管理 → Kafka 通道」保存并验证一个连接，选择 `PLAINTEXT` 和 `127.0.0.1:19092`。此地址仅适用于本机原生示例。
2. 按上表建立 `metrics`，角色选 `source`，Topic 填 `flowsql.manual.source`，消费组填 `flowsql_manual`，三个字段均不可空。选择 `earliest` 和 `after_success`，去掉与样例无关的默认字段。
3. 用同一连接建立 `host_events`，角色选 `sink`，Topic 填 `flowsql.manual.sink`，启用 JSON 结果信封，实体填 `host_events`，Schema 版本填 1，选择 `event`。保存后检查输入和输出均已配置好。
4. 先用以下直通查询确认读写权限。工作台会异步提交。等任务运行后再发送数据。

```sql
SELECT host, time_ms, value FROM kafka.metrics
WHERE value > 0 INTO kafka.host_events;
```

```bash
./tools/kafka-manual.sh seed
./tools/kafka-manual.sh read source 3
./tools/kafka-manual.sh read sink 3
```

首次使用空 Topic 时，依次核对 `api-1`、`api-2`、`api-3` 的值 1024、2048、4096，结果信封中的业务字段在 `data` 内。读完三条后 SQL 仍会等待新消息。`read` 从分区开头查看历史，不推进任务消费组。重复运行时按 `time_ms` 和 `publication_id` 区分新旧记录。需要重放时使用独立消费组。

结束直通任务后再试窗口查询。窗口查询的输出列不同，另建结构化 `event` 出口 `host_summary`，使用同名业务实体和独立的目标 Topic。若沿用同一消费组，需要重新发送数据。连续发送时间相近的三条记录可能都在同一窗口，必须继续提供能推进水位的事件，或正常停止后检查尾窗。完成试用后先结束 SQL，再运行 `./tools/kafka-manual.sh down`，示例数据和位点会保留。

## 结构化流时间窗口

如果要持续观察每台主机的请求量和平均值，可以复用[有限表的分组与窗口定义](sql-workflow.md#有限数据聚合与时间窗口)。以下示例假设 `metrics` 使用上面的字段映射，`host_summary` 是另一个 Topic 的结构化 `event` 出口。

```sql
SELECT host, window_start, window_end, window_status,
       COUNT(*) AS n, SUM(value) AS total, AVG(value) AS mean_value
FROM kafka.metrics
WHERE value >= 0
GROUP BY host
WINDOW TUMBLING (time_ms UNIT unix_ms, INTERVAL 5 MINUTE)
WATERMARK DELAY INTERVAL 10 SECOND
INTO kafka.host_summary;
```

每个非空窗口的每个分组只输出一行最终值。同一主机在不同分区的记录会合并。任务必须独占消费组并持有全部分区。每条语句使用一个结构化来源，出口可选 Kafka 事件或[已有数据库表](sql-workflow.md#实时窗口直接写库)。不支持 `USING`、`THEN` 或原始包通道。

### 水位如何决定封窗

每个分区以通过 `WHERE` 的最大事件时间表示进度。所有分区都有进度后，最慢分区的进度减去允许的乱序延迟就是全局水位。延迟可省略，默认为零。空闲、轮询超时或被过滤的记录不会推进水位。

例如两个分区的最新有效时间分别是 `10:05:18` 和 `10:05:07`，允许延迟 10 秒，水位为 `10:04:57`。这时 `[10:00, 10:05)` 仍可接收记录。当较慢分区推进到 `10:05:10` 时，水位到达 `10:05:00`，该窗口关闭。

| 结果或状态 | 如何解释 |
| --- | --- |
| `window_status=watermark` | 达到本次乱序等待条件，窗口已关闭。后续属于已关闭窗口的事件会使任务以 `WINDOW_LATE` 失败。 |
| `window_status=stopped` | 正常停止时交付尚未封闭的分组。它们可能只覆盖部分时间。立即取消不会补发尾窗。 |
| `result.window` | 水位、无进度分区数、活动分组和两类已确认行数。水位未知时为 NULL。 |
| `result.publication` | 目标、已确认、已回滚、未发送和结果未知的行数。失败后已交付行仍可能可见。 |

任务保留[实时窗口摘要](sql-workflow.md#实时分区窗口)。来源确认使用本次消费组分配。选择 Kafka 出口时，输入和输出不能指向同一集群的同一 Topic。`commit_policy=none` 时，确认批数仅表示处理成功，不提交消费位点。长期任务使用独占结构化输入、`after_success` 和 Kafka 事件出口且没有附加算子时，可按[活动窗口检查点恢复](sql-workflow.md#活动窗口检查点恢复)续算。交付未知、位点不一致或分区变化时需人工核对。

## 分析结果发布

结构化出口将每行编码为带实体、字段结构、发布身份和业务数据的 JSON 消息。可以发布数据库查询、DataFrame 快照或具有单一固定输出结构的兼容算子结果。NPM 多实体结果和基线专用出口需要先落到明确的表或 DataFrame，再选择要发布的内容。

- **事件 `event`** 适合独立事实。未指定业务键时使用发布身份和行号，重新执行会产生新的发布身份。
- **更新 `upsert`** 携带业务键和正整数修订号，每条记录给出完整替换值。接收方按键和修订处理重复或乱序，发布端不会生成业务修订号。

`confirmed_rows` 表示 Broker 已确认，`not_sent_rows` 表示未被客户端接受，`unknown_rows` 表示已接受但结果无法确认。只有第一类计入 `rows_affected`。消费位点与目标写入没有跨系统事务，不能据此保证端到端恰好一次。

### 接收方怎样读取消息

每个结果行对应一条消息，空结果没有消息，也不另发结束标志。接收方先按下表核对信封，再读取业务字段。

| 字段 | 解释 |
| --- | --- |
| `envelope_version`、`entity`、`schema_version` | 信封格式版本为 1，业务实体及其正整数版本由出口配置决定，和连接配置修订相互独立 |
| `schema`、`schema_fingerprint` | 字段顺序、类型、可空性和元数据，以及结构指纹。同一业务版本发生冲突时应停止混用 |
| `task_id`、`publication_id` | 执行与本次发布的身份，重跑会产生新发布身份 |
| `record_kind`、`result_id`、`revision` | 事件或更新、按业务键顺序构建的身份、修订。事件的修订为 NULL，更新的修订为正整数十进制字符串 |
| `data` | 保留显式 NULL。64 位整数和时间戳使用十进制字符串，时间单位及时区从 Schema 读取。二进制为 Base64，浮点值必须有限 |

Kafka key 为 `[entity,schema_version,result_id]` 的紧凑 JSON。`key_fields` 最多 8 列，顺序固定且不能重复，键值不能为 NULL。`upsert` 还需要独立的 `revision_field`。投影要保留所有键列和修订列。同一键的新修订仍用相同的 Kafka key，接收方应按修订去重并处理乱序。

出口默认每条 key 与 value 合计最多 1 MiB，key 最多 4,096 字节。`queue_max_messages` 默认 1,024，`queue_max_bytes` 默认 8 MiB，且不能小于消息上限。`delivery_timeout_ms` 默认 10,000 毫秒，覆盖单次写入的编码、排队、重试与确认。遇到结果未知时不要把入队数当作成功数。

## 原始包接入与发布

[网卡采集](netadapter.md)可通过 Kafka 把报文送到集中分析节点。以下两条 SQL 分别属于采集端和分析端。两端使用各自的具名通道，指向同一专用 Topic。

```sql
SELECT * FROM netadapter.edge_mirror INTO kafka.edge_packets;
```

```sql
SELECT * FROM kafka.remote_packets
USING npm.basic WITH features='basic,session'
INTO mysql.npm;
```

发布端仅支持网卡 `SELECT *` 直通。每条二进制消息保留一次采集的原文、输入标识、队列、采集时间和进度。没有报文但有进度信息时仍可产生消息。接收端要求 `flowsql_packet` 格式，不能直接读取 PCAP 文件或普通 JSON 消息。

同一流使用单分区、`cleanup.policy=delete` 的专用 Topic 和唯一活动发布者。两端的 `stream_id`、观测域与输入映射须一致，接收端和 Broker 应能容纳完整批次。发布确认与网卡丢包分别统计。停止探针不会自动结束远端任务，新采集代次建立新的分析运行，不能拼接旧会话。

## 消费位点与重放

`after_success` 在当前批次处理及当次结果交付成功后提交下一位点。`none` 不提交新位点，也不清除已有位点。只有组内没有有效位点时，`offset_reset` 的 `earliest`、`latest` 或 `error` 才生效。

位点只说明读取位置。恢复活动窗口还需要对应的持久检查点。位点本身也无法恢复内存会话或证明最终 DataFrame 已发布。确认结果未知或任务失败后，先核对已交付结果和组位点，再决定从哪里重放。
