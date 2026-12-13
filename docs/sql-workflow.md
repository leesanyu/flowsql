# SQL 查询与任务结果

一条查询可以算出各门店的平均订单金额。把汇总表发布到通道，下一条查询就能[比较门店之间的分布](framework.md#多层数据萃取)。选择查询方式时，先看输入是否有终点，再看结果要留在任务里、供下一条 SQL 读取，还是交给外部系统。

[语句结构](#语句结构与结果出口) · [分组与窗口](#有限数据聚合与时间窗口) · [任务类型](#任务类型与结束方式) · [结果与图表](#任务结果与图表) · [示例](#查询示例)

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

类型化过滤可用于有限聚合、受支持的单个块数据来源和提供可绑定输出结构的块转换算子。条件中的字段必须属于该阶段。多来源查询不能共用一个来源 `WHERE`。数据库原生 SQL 和 Stream 通道遵循各自的过滤能力。

两段数据库名称 `sqlite.work` 表示通道，三段名称 `sqlite.work.requests` 才指定表。[NPM](npm.md) 向两段数据库目标写入多个实体。若要在下一项任务中做[基线分析](baseliner.md)，需读取已发布的结果。`npm.basic` 与 `explore.baseliner` 不能直接用 `THEN` 串联。

多条语句用分号分隔。任务提交时所有来源都要已登记。下一条查询需要使用本次新建的通道时，应在通道发布后另行提交。通道发现、`DESC` 与算子输入检查见[通道与算子管理](data-semantics.md)。

## 有限数据聚合与时间窗口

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
| 范围 | 省略 `WINDOW` 和三个窗口字段可按门店汇总。再省略 `GROUP BY` 和分组列即为全局汇总。至少选择一个聚合函数。 |
| 计数与缺失 | `COUNT(*)` 计行，`COUNT(amount)` 只计非空值。`SUM`、`AVG`、`MIN`、`MAX` 处理整数和有限浮点数，忽略 NULL，全空返回 NULL。空输入的全局统计仍有一行，计数为 0。 |
| 分组 | 键可以是布尔、整数或 UTF-8 文本。NULL 单独成组，文本区分大小写和尾部空格。每个键在 `SELECT` 中出现一次，输出名称唯一，行序不固定。 |
| 时间 | 支持带时区的 Arrow 时间戳，或带 `unix_s`、`unix_ms`、`unix_us`、`unix_ns` 单位的 int64。过滤后时间不能为空，单位须与元数据一致。 |
| 窗口 | 按 UTC Unix 纪元对齐，宽度为正整数个秒、分钟或小时。左闭右开，只输出非空窗口。三个固定窗口字段须显式列出，边界以 Unix 毫秒表示。 |
| 完成状态 | `input_end` 表示已读完有限输入，首尾窗口可能只覆盖部分时段。持续来源的 `watermark` 与 `stopped` 见 [Kafka 流窗口](kafka.md#结构化流时间窗口)。 |

`WHERE` 只保留条件为真的记录。示例会排除金额为空或为负数的订单。要保留金额为空的订单，可用 `WHERE amount IS NULL OR amount >= 0`。统计按输入行计算，不会自动去重或将累计量转成增量。CSV 推断为文本的数字不能直接参与数值聚合。

统一聚合可在数据库执行，也可读取必要列后在本地计算。「计算与执行依据」显示计算位置、来源、过滤、分组、字段单位和窗口规则。原生函数和 `HAVING` 等数据库扩展遵循源库语义。固定窗口不能和 `USING`、`THEN` 或原生扩展混用，有限输入不接受 `WATERMARK DELAY`。

## 任务类型与结束方式

任务类型取决于 `FROM` 的实际来源。Web 工作台自动选择入口。程序可用 `POST /api/tasks/sql/classify` 判断单条 SQL，或用 `POST /api/tasks/sql/analyze` 分析多语句。分类结果只说明任务类型和异步要求。

| 来源 | Web API（POST） | 结果与结束条件 |
| --- | --- | --- |
| DataFrame、数据库快照、离线 PCAP | `/api/tasks/batch/execute` | `sql_text`，默认异步，有限任务可显式选 `mode=sync`。输入读完后结束。 |
| [网卡](netadapter.md)、持续 Kafka 来源 | `/api/tasks/batch/execute` | 只接受 `mode=async`。周期数据写入约定出口，任务状态与发布摘要可单独查询。 |
| 单条 Stream 通道查询 | `/api/tasks/stream/execute` | 异步，`execution_kind=single`，需包含流式算子。 |
| 多条 Stream 或混合任务 | `/api/tasks/stream/execute` | `execution_kind=group`，`group_mode=dag`。依赖关系由中间通道连接。同一条语句不能混用 Stream 与非 Stream 来源。 |

`/api/tasks/result` 使用提交返回的 `task_id`。Stream 任务用 `/api/tasks/stream/status` 查询和 `/api/tasks/stream/stop` 停止。提交成功只表示已受理，具体结果以任务终态和出口确认为准。

**持续批任务的正常停止与取消有不同结果。** Scheduler 的 `POST /scheduler/batch/stop` 使用 `runtime_task_id` 和 `mode=stop`，会排空已接收批次并发布尾部结果。Web 的 `POST /api/tasks/cancel` 使用 `task_id`，对应立即取消，保留已交付数据，不保证产生尾部结果。

## 查找任务

SQL 工作台在编辑器下方提供「任务历史 / 长期任务」两个页签。任务历史可按任务 ID 或完整 SQL 的部分文字搜索；长期任务按名称搜索。点击「搜索」或按回车应用条件，清空搜索框恢复全部记录。搜索覆盖全部保留记录，再按每页 20 条分页；切换页签保留 SQL 草稿及两个列表各自的搜索条件、页码。

程序查询历史使用 `POST /api/tasks/list`，请求字段为 `page`、`page_size`、`status` 和 `search`。`search` 为可选字符串，按任务 ID 或完整 SQL 做字面子串匹配，ASCII 大小写不敏感，可与状态条件合用；返回的 `total` 是匹配总数。长期任务的保存和启停详见[长期任务](durable-tasks.md)。

## 任务结果与图表

有限表结果保存为不可变快照。「查看结果」可以按语句、阶段和数据集切换，历史结果保留当时的数据与依据。覆盖同名 DataFrame、变更说明或停用算子都不会改写快照。算子阶段的快照记录该算子 `WHERE` 之前的输出，过滤后的结果可从下游或最终输出查看。

- **数据**包含主表和算子发布的附属表。每页 100 行，NULL 单独标识，大整数保留精确值。列头说明按位置区分同名字段。
- **图表**优先展示算子预设的视图，也可从普通查询的已有字段绘制柱状图、折线图或散点图。自选坐标只改变当前视图。图表随选区联动，完整记录可在数据页查看。[统计分析](exploration.md#标准统计与探索算子)会标明展示样本和完整计算范围。
- **快照保存期限**由 Scheduler 管理。默认每任务 64 MiB、实例 1 GiB、保留 7 天。过期不会自动重查。若外部写入已成功而快照失败，`RESULT_CAPTURE_FAILED` 会附已确认的写入信息，重提之前应先核对出口。
- **保存报告**需要登录诊断工作台并具备报告写权限。报告复制数据集、依据和预设视图，每表最多 65,536 行，合计最多 64 MiB。保存成功后独立于任务的删除和过期。详见[证据与报告](diagnosis.md#证据与报告)。

持续窗口逐行写入 Kafka，任务中保留水位、活动分组数和发布确认摘要。持续 NPM 则通过[托管结果](npm.md#保存所有实体并查询)查询各实体。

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
