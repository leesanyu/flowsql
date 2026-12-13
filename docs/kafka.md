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

[仓库自带的 Kafka 示例](../tools/kafka-manual.sh)也采用这三个非空字段。它使用 PLAINTEXT，本机地址为 `127.0.0.1:19092`，同一示例网络中的容器地址为 `manual-kafka:9092`。对应下面的查询，输入通道 `metrics` 读取 `flowsql.manual.source`，消费组为 `flowsql_manual`。输出通道 `host_summary` 发布到 `flowsql.manual.sink`，结构化信封使用实体 `host_summary`、Schema 版本 1、`event` 语义，无需指定业务键。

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

每个非空窗口的每个分组只输出一行最终值。同一主机在不同分区的记录会合并。任务必须独占消费组并持有全部分区。仅支持一个结构化来源和一个 Kafka 事件出口，不能混用 `USING`、`THEN` 或原始包通道。

### 水位如何决定封窗

每个分区以通过 `WHERE` 的最大事件时间表示进度。所有分区都有进度后，最慢分区的进度减去允许的乱序延迟就是全局水位。延迟可省略，默认为零。空闲、轮询超时或被过滤的记录不会推进水位。

例如两个分区的最新有效时间分别是 `10:05:18` 和 `10:05:07`，允许延迟 10 秒，水位为 `10:04:57`。这时 `[10:00, 10:05)` 仍可接收记录。当较慢分区推进到 `10:05:10` 时，水位到达 `10:05:00`，该窗口关闭。

| 结果或状态 | 如何解释 |
| --- | --- |
| `window_status=watermark` | 达到本次乱序等待条件，窗口已关闭。后续属于已关闭窗口的事件会使任务以 `WINDOW_LATE` 失败。 |
| `window_status=stopped` | 正常停止时交付尚未封闭的分组。它们可能只覆盖部分时间。立即取消不会补发尾窗。 |
| `result.window` | 水位、无进度分区数、活动分组和两类已确认行数。水位未知时为 NULL。 |
| `result.publication` | 发布身份、确认数量、未发送和结果未知的数量。失败后已交付行仍可能可见。 |

任务保留摘要，逐行结果写入 Kafka。`after_success` 可在没有封窗的成功批次后提交消费位点，活动窗口仍在内存中。中断后沿用同组位点可能缺失早先的窗口数据。需要重算时，应从保留的历史使用独立组重放，并由下游处理重复结果。

## 分析结果发布

结构化出口将每行编码为带实体、字段结构、发布身份和业务数据的 JSON 消息。可以发布数据库查询、DataFrame 快照或具有单一固定输出结构的兼容算子结果。NPM 多实体结果和基线专用出口需要先落到明确的表或 DataFrame，再选择要发布的内容。

- **事件 `event`** 适合独立事实。未指定业务键时使用发布身份和行号，重新执行会产生新的发布身份。
- **更新 `upsert`** 携带业务键和正整数修订号，每条记录给出完整替换值。接收方按键和修订处理重复或乱序，发布端不会生成业务修订号。

`confirmed_rows` 表示 Broker 已确认，`not_sent_rows` 表示未被客户端接受，`unknown_rows` 表示已接受但结果无法确认。只有第一类计入 `rows_affected`。消费位点与目标写入没有跨系统事务，不能据此保证端到端恰好一次。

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

位点只说明读取位置。它不能恢复内存里的会话、未封闭窗口，或保证最终 DataFrame 已成功发布。确认结果未知或任务失败后，先核对已交付结果和组位点，再决定从哪里重放。
