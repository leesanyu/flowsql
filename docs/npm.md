# NPM 网络会话与协议分析

通道发现、任务入口和固定 DNS PCAP 的完整准备与核验见 [SQL 工作流指引](sql-workflow.md#e03固定-pcap-的-basicsession-与-dns)。
本文维护 NPM 的模块、参数与结果语义；基线分析通过已发布的结果另起任务衔接。

`npm.basic` 分析 PCAP/PCAPNG 或持续采集流量，提供 Basic 周期统计、Session 性能指标以及
DNS、HTTP/1、TLS、ICMP 事件。多个模块共享解码和会话归属；IPv4、IPv6 分别输出，
可以选一个实体写入 DataFrame，也可以将所有启用实体保存到数据库。

从排障问题出发，Basic 用来查看流量变化，Session 用来判断连接和传输表现，协议事件用来定位
DNS、明文 HTTP/1、TLS 或 ICMP 的具体交互。它们分析的是当前捕获点可见的流量，指标的有效性与
捕获是否完整、是否同时看见两个方向有关。

常用入口：

- [运行准备与快速开始](#运行准备与快速开始)
- [选择模块和结果](#选择模块和结果)
- [配置时间、来源和资源](#配置时间来源和资源)
- [Basic 周期统计](#理解统计结果)
- [Session 会话性能指标](#session-会话性能指标)
- [组合协议分析与结果语义](#组合协议分析与结果语义)
- [TLS 初始握手分析](#tls-初始握手分析)
- [保存所有实体并查询](#保存所有实体并查询)
- [完整分析与入库字段字典](#完整分析与入库字段字典)
- [共享 TCP 流的边界](#协议解析与共享-tcp-流的边界)
- [性能说明](#性能说明)

## 运行准备与快速开始

执行任务的 Scheduler 进程需要加载 NPI、输入通道插件和 BinAddonHost；通过 Web「算子管理 → C++ 插件」
上传并激活 `build/output/libflowsql_npm_basic.so`。NPI 需配置可读的协议词典，例如
`{"ldfile":"./config/protocols.yml"}`。数据库通道和输入通道应先创建。

读取已创建的 PCAP 通道，同时分析 Basic 与 Session，将 IPv4 Session 结果保存为 DataFrame：

```sql
SELECT * FROM pcapfile.capture
USING npm.basic
WITH features='basic,session', observing='session_ipv4'
INTO dataframe.session_metrics
```

有限 PCAP 可同步执行；持续采集任务通过 `/scheduler/batch/submit` 异步提交。
持续来源使用两段数据库目标保存多实体结果，例如 `INTO mysql.npm`；普通 DataFrame 不能作为持续来源的输出目标。
远端探针可通过 [Kafka 原始包 source](kafka.md#原始包-packet-source) 输入同一实时主路径；源观测域及采集事实决定分析时间，重启建立新的 run 和空会话状态。

## 选择模块和结果

| `features` 项 | 结果实体，后缀分别为 `_ipv4` / `_ipv6` | 用途 |
| --- | --- | --- |
| `basic` | `basic_ipv4`、`basic_ipv6` | 会话双向包数、字节数及周期增量 |
| `session` | `session_ipv4`、`session_ipv6` | 速率、TCP RTT、重传等捕获点可观察指标 |
| `dns` | `dns_transaction_ipv4`、`dns_transaction_ipv6` | DNS 事务与响应关联 |
| `http1` | `http1_transaction_ipv4`、`http1_transaction_ipv6` | 明文 HTTP/1 请求与响应关联 |
| `tls` | `tls_handshake_ipv4`、`tls_handshake_ipv6` | TLS 握手可见信息 |
| `icmp` | `icmp_event_ipv4`、`icmp_event_ipv6` | Echo 配对和控制报文事件 |

默认只启用 `basic`。DNS、HTTP/1、TLS 还需在 features 中启用 `labeling`，并配置有效标签规则及协议模块订阅；
`labeling` 是能力项，不是结果实体。配置方法见 [Flow Labeling 使用说明](flow-labeling.md)。
具体模块示例可从 [README 的 NPM 章节](../README.md#npmbasic-网络会话与协议分析) 进入。

`observing` 选择一个已启用的具体族实体，不会隐式启用模块。普通 DataFrame 输出必须显式指定；
它只包含所选实体，mixed 输入中的另一族结果应通过数据库托管目标留存。
两段数据库托管输出可以省略 observing，此时只入库，前台为零列零行；指定 observing 不会缩减入库实体。
同一模块的两族结果拥有固定 Schema，不随标签开关变化。IPv4 地址存为 UInt32
（如 `1.2.3.4 = 0x01020304`），IPv6 地址存为网络序 16 字节二进制；Web 查询展示时转为标准地址文本。

## 配置时间、来源和资源

| 配置 | 默认值或行为 | 说明 |
| --- | --- | --- |
| `input_namespace` | FROM 通道名 | 区分逻辑输入来源；相同五元组在不同 namespace 中不会合并 |
| `source_domains` | `'all'` | 默认每个 source_id 对应独立观测域，也可显式合并来源 |
| `parameters.core.result_mode` | `'periodic_snapshot'` | Basic 周期增量及累计值；`'final'` 仅输出会话终态 |
| `parameters.core.output_interval_ns` | `30000000000` | Basic 周期宽度，默认 30 秒，范围 10 ms～1 h |
| `parameters.core.run_mode` | 按来源能力选择 | 有限离线源为 offline，持续采集源为 realtime；显式冲突会失败 |
| `parameters` | 共享与模块默认配置 | 当前 JSON 信封，`core` 放共享配置，模块名放私有配置 |

例如，统计 15 秒周期，同时限制活动会话数量：

```sql
SELECT * FROM pcapfile.capture
USING npm.basic
WITH observing='basic_ipv4',
     parameters='{"schema_version":1,"core":{"output_interval_ns":15000000000,"max_active_sessions":100000}}'
INTO dataframe.flow_timeline
```

WITH 只接受 `features`、`observing`、`input_namespace`、`source_domains` 和 `parameters`。共享调优配置统一放在 `parameters.core`，模块私有配置放在对应模块节点；顶层调优字段会被拒绝。省略 `parameters` 使用当前默认值。
默认活动会话容量为 100,000，tracked 预算为 256 MiB，pending 预算为 64 MiB；两族共享同一任务总量。
预算约束任务计费资源，不等同进程 RSS。达到容量或预算限制会明确失败，不会静默驱逐会话或丢弃结果。

### 共享与模块参数

`parameters` 是一个 JSON 字符串：`schema_version` 固定为数字 `1`，`core` 配置任务共享的时间、容量、
标签和结果保存策略，一级模块名配置该模块的私有参数。例如，同时设置 Basic 周期和 Session 跟踪上限：

```json
{
  "schema_version": 1,
  "core": {
    "output_interval_ns": 15000000000,
    "max_active_sessions": 100000
  },
  "session": {
    "max_tcp_ranges_per_direction": 1024
  }
}
```

将该对象序列化后放入 SQL 的 `parameters='...'`。`features` 仍需包含 `session`；写入模块配置不会
自动启用模块。省略 `core` 或其中的字段使用默认值；Session 可省略私有配置，DNS、HTTP/1、TLS
需要按模块要求提供标签订阅等配置。任务启动时冻结配置，后续更新配置资源不会热修改已运行的任务。

`session.max_tcp_ranges_per_direction` 默认 1024，范围 8～65536，限制每个 TCP 会话每个方向的
TCP 序列号与确认状态的跟踪区间数。它影响传输指标能跟踪的复杂程度，不是活动会话容量；会话容量由
`core.max_active_sessions` 控制。协议解析的共享字节缓存另见[共享 TCP 流配置](#协议解析与共享-tcp-流的边界)。

参数按实际类型校验：数字和布尔值使用 JSON 原生类型，例如 `1024` 而非 `"1024"`；信封、`core`
和已启用模块消费的配置不接受未知字段、`null`、错误类型、重复键或越界值。报错路径如
`/session/max_tcp_ranges_per_direction` 可帮助定位配置。未启用或未知模块的对象不参与运行及业务字段校验，
但仍须是合法 JSON 对象，且整个 JSON 不允许重复键；`framework` 是禁止使用的保留节点。
单份 JSON 最多 64 KiB，嵌套深度最多 64 层。

### 区分输入来源与观测域

来源映射使用 `source_id:observation_domain_id`，多项用分号分隔，例如 `source_domains='0:7;1:7;2:8'`。
普通 PCAP 来源编号为 0，PCAPNG 使用实际接口来源编号；显式映射必须覆盖输入的所有来源。
仅在多个来源属于同一观测范围时将它们映射到同一域。`input_namespace` 区分逻辑输入，
观测域区分该输入中的捕获范围；相同五元组在不同 namespace 或观测域中分别统计。

## 理解统计结果

周期按报文采集时间划分为 UTC epoch 对齐的 `[k × P, (k + 1) × P)`，与文件回放速度无关。
安全时间水位确认跨过右边界后才封闭周期；采集积压或数据库背压可能延后交付。普通轮询超时不能单独证明周期完整。

| 字段或字段组 | 阅读方式 |
| --- | --- |
| `period_start_ns`、`period_end_ns` | 周期的名义左右边界 |
| `period_complete` | 是否已确认覆盖到周期右边界；不足一个周期的尾部为 false |
| `interval_packets_*`、`interval_wire_bytes_*` | 本条新交付增量，可按非重叠周期累加 |
| `packets_*`、`wire_bytes_*` | 截至该边界的会话累计量，不能跨 revision 求和 |
| `session_id`、`revision` | 任务内会话身份与递增版本；周期切换不创建新会话 |
| `is_final`、`end_reason` | 会话终结及原因，与周期是否完整分别判断 |
| `observed_at` | 结果观察/交付参考时间，具体来源依路径不同，不代替统计周期；见完整字段字典的时间口径 |

字节计数使用报文的 wire_len，单位 byte，重传仍计入观察到的流量。正常 EOF/Stop 排空尾部并输出终态；
零增量终态用于标记结束，不能当作新的学习事实。`parameters.core.result_mode="final"` 的周期字段为 NULL，累计字段仍有效。
Session 和协议指标用状态与 nullable 值表达证据不足，不能把 NULL 解释为零 RTT 或无重传。
A→B/B→A 是规范化方向，不自动等于客户端/服务端。

## Session 会话性能指标

启用 `features='basic,session'` 并选择 `observing='session_ipv4'` 或 `session_ipv6`，可以在同一次
分析中查看流量统计与连接性能。Session 使用算子共享核心提供的会话身份、方向和生命周期，切换周期不会重置
TCP 跟踪状态；同一五元组被重新用于新连接时，会生成新的会话实例。

| 想了解的问题 | 主要字段 | 如何解读 |
| --- | --- | --- |
| 会话已观察多久？ | `first_ns`、`last_ns`、`duration_ns` | 持续时间是最后与首次观察报文的采集时间差；时长单位 ns |
| 捕获到多少流量、平均多快？ | `wire_bytes_*`、`wire_bps_*` | 以 wire_len 累计，包括重传；bps 是 bit/s |
| 传输层声明了多少负载？ | `payload_bytes_*`、`payload_bps_*` | TCP/UDP 声明的 payload 量，包括重复序列；不是应用正文大小 |
| TCP 去重后有多少负载？ | `tcp_unique_payload_bytes_*`、`tcp_unique_payload_bps_*` | 按可判定的 TCP sequence 区间去重，不等于应用成功接收量 |
| TCP 建连用了多久？ | `tcp_handshake_duration_ns`、`tcp_synack_rtt_ns` | 前者从初始 SYN 到完成三次握手的 ACK，后者从 SYN 到匹配 SYN-ACK；须有足够证据 |
| 数据传输往返时延如何？ | `tcp_rtt_samples`、`tcp_rtt_min_ns`、`tcp_rtt_mean_ns`、`tcp_rtt_max_ns` | 从同时可见的发送和累计 ACK 取样，排除重传导致对应关系不清的样本 |
| 看到了多少重传？ | `tcp_retrans_packets_*`、`tcp_retrans_payload_bytes_*` | 描述捕获点可见的序列重叠；不输出或推算网络丢包率 |

`*` 代表 `_ab` / `_ba` 两个方向。所有速率使用从会话首包到当前最后观察包的累计量计算，
`bps = bytes × 8 × 10^9 / duration_ns`。它们是累计平均速率，不是最近一个 Basic 周期的速率；
会话累计计数和这些指标不能跨 revision 相加。要查看周期流量变化，读取 Basic 的 interval 字段。

先看状态，再看数值：

| 状态字段 | 值与含义 |
| --- | --- |
| `rate_status` | `valid`：观察时长为正，可计算速率；`insufficient_span`：时长不足，速率为 NULL |
| `tcp_handshake_status` | `complete`：完整观察到握手；`partial`：只有部分阶段；`not_observed`：未观察到；`ambiguous`：无法可靠对应；`not_applicable`：不适用 |
| `tcp_rtt_status` | `valid`：有可靠样本；`no_sample`：尚无样本；`ambiguous`：无法可靠判定；`not_applicable`：不适用 |
| `tcp_retransmission_status` | `valid`：可判定，零值表示未观察到重传；`ambiguous`：无法可靠判定；`not_applicable`：不适用 |

UDP 的 TCP 专属指标为 NULL，相关状态为 `not_applicable`。NULL 表示无可用数值，不能替换为
零 RTT 或零重传；`tcp_rtt_status='no_sample'` 时样本数为 0，时延仍为 NULL。

`measurement_flags` 提示观察条件，可以组合：1 为中途开始捕获，2 为 payload 截断，4 为时间戳倒退，
8 为序列判定存在歧义，16 为 SYN 重传。结合状态字段判断哪些指标可用，不要仅凭 flags 推断服务故障。

## HTTP/1 请求特征与性能

启用 `features='http1,labeling'`，通过 `http1.primary_label_ids` 选择已定义的 flow 标签。每条事务保存
无参数 URI、Host、UA、请求/响应大小、采集时间和不完整状态；可额外逐请求分类。同一连接上的请求可以有不同
`request_label_id`，连接的 `primary_label_id` 保持不变。完整 Labeling 配置见[请求规则](flow-labeling.md#http-请求规则)。

### 参数保存与提取限额

以下均为 `parameters.http1` 中的运行时参数，在任务打开时冻结，无需重新编译。布尔值必须使用 JSON
`true`/`false`，限额按字节计算；更改配置后启动新任务。

| 参数 | 默认值 | 范围与作用 |
| --- | ---: | --- |
| `save_uri_query` | false | 是否将参数独立保存到 `uri_query` |
| `request_labeling` | false | 开启逐请求分类；引用的规则集必须含 `scope: http_request` 规则 |
| `extra_headers` | false | 保存 Referer、请求/响应 Content-Type、Content-Encoding 及响应 Server |
| `max_uri_bytes` | 2048 | 1～65536；无参数 URI 的精确保存上限 |
| `max_uri_query_bytes` | 4096 | 1～65536；开启保存时的参数前缀上限 |
| `max_field_bytes` | 4096 | 1～65536；Host、UA 和补充头的保存上限 |
| `max_header_bytes` | 65536 | 1024～1048576；整条头部扫描上限，独立于各字段保存上限，也约束 chunk/trailer 控制信息 |
| `response_timeout_ns` | 5000000000 | 1000000～300000000000；等待最终响应头的采集时间期限，单位 ns |
| `max_pending_per_session` | 128 | 1～4096；同一会话待配对请求的 FIFO 上限 |

对请求目标 `/orders?id=1&sort=asc`，两种模式的 `uri` 都是 `/orders`：

| 保存模式 | `uri_query` | `uri_query_status` | `uri_query_length` |
| --- | --- | --- | ---: |
| false | NULL | not_saved | 13 |
| true，限额足够 | `id=1&sort=asc` | complete | 13 |
| true，限额为 4 | `id=1` | truncated | 13 |

按第一个字面 `?` 拆分，`%3F` 保留在 URI 内；不解码百分号、加号，不排序或合并参数。问号不计入参数字段。
保存开启时，`/orders` 的参数是 NULL/absent/0，`/orders?` 是空串/complete/0；关闭保存时，两者均为
NULL/not_saved/0。没有请求头的单边结果使用 unavailable 与 NULL 长度。

`uri` 超限为 NULL、状态 too_long，不能用截断前缀充当精确检索值；query、UA 等保存有界前缀，并用
`_status`、`_length` 区分完整、截断、未保存和证据不足。长度表示完整扫描后的原始字节数，头值去除首尾空格/制表符。
origin-form 的 URI 是路径；absolute-form 保留 scheme/authority/path；CONNECT authority 和 OPTIONS `*` 保持形式。
Host 原值单独保留；`request_host` 是有效 authority 中的小写主机，显式端口在 `request_port`，不推断默认端口。
absolute/CONNECT 优先使用请求目标 authority，其他形式使用 Host，来源见 `authority_source`。

实现直接消费借用的流片段，跨分片只保留有限状态与字段前缀，不缓存整条长请求行或 UA。
关闭 query 保存时不创建参数字符串或参数 map；开启后仅拷贝有界前缀。完成的事实移入事务，Arrow 编码使用一次
对齐的数据分配；输出拥有自己的内容，可在源事务销毁后继续读取。
保存上限不限制规则扫描范围：query 不保存、UA 截断、补充头未保存时，相关规则仍扫描完整字段。
整头超过 `max_header_bytes` 会停止该方向解析；尚未验证完整的请求头不输出请求事实。处理更长参数时可提高扫描上限，
同时保持较小保存限额。当前选定文本支持可打印 ASCII 与头部空白，不做正文内容分析、HTTPS 解密或 HTTP/2/3 分析。

### 配置与纯 URI 检索

先按 [Flow Labeling 说明](flow-labeling.md) 发布含 flow 标签 1001 和请求规则的配置，替换为返回的精确引用。
假设已登记 PCAP 通道 `capture` 与 SQLite 数据库通道 `local`：

```sql
SELECT * FROM pcapfile.capture
USING npm.basic
WITH input_namespace='pcapfile.capture',
     source_domains='0:77',
     features='http1,labeling',
     observing='http1_transaction_ipv4',
     parameters='{"schema_version":1,"core":{"labeling":"config.web-labels@1"},"http1":{"primary_label_ids":[1001],"save_uri_query":true,"request_labeling":true,"extra_headers":true,"max_uri_bytes":2048,"max_uri_query_bytes":4096,"max_field_bytes":4096}}'
INTO sqlite.local
```

需要丢弃参数内容时将 `save_uri_query` 改为 false；Schema 和 URI 查询写法保持相同。替换本次响应里的 run_id：

```sql
SELECT uri,COUNT(*) AS requests
FROM sqlite.local.npm_http1_transaction_ipv4_final
WHERE __npm_run_id='替换为本次响应中的run_id' AND uri='/orders'
GROUP BY uri
INTO dataframe.orders_count
```

查看参数时一并读取状态和原始长度；truncated 的参数只能作为前缀证据，不能当作完整请求：

```sql
SELECT uri,uri_query,uri_query_status,uri_query_length,user_agent,user_agent_status,request_label_id
FROM sqlite.local.npm_http1_transaction_ipv4_final
WHERE __npm_run_id='替换为本次响应中的run_id' AND uri='/orders'
INTO dataframe.orders_requests
```

### 消息大小与时间的口径

请求/最终响应分别给出 header/body/message 字节数。body 去除 chunk 定界而不解压；message 包含 HTTP
定界与 trailer，不包含 IP/TCP 头和重传。1xx 次数与字节单独保存，101 是终结响应。
`Content-Length` 是头部声明，不能代替已观察 body 字节；正文内容不保存。

start/last 是已接受字节采集时间的最小/最大值，任一字节时间缺失会使该消息 `times_known=false`，相应采集时间和
派生时差为 NULL。完整消息边界才有 end/duration；close-delimited 响应只认实际 FIN，EOF/reset 不代表正文完整。
`latency_ns` 是双方头完成时差，`transaction_duration_ns` 是响应结束减请求开始，`response_wait_ns` 是响应开始减
请求结束；需对应时间可靠、非负且可用。latency 仅在 matched 时提供。配对但消息未完整时 outcome=incomplete，
已知双方事实仍保留。


## 组合协议分析与结果语义

多个模块在同一次读取中共享报文解码、会话归属、协议识别和主标签，避免重复分析同一份输入。
`features` 的排列顺序不决定结果；`observing` 只选择前台实体，其他启用模块仍继续分析、处理超时并入库。

| 排障场景 | 模块提供的观察结果 | 使用边界 |
| --- | --- | --- |
| DNS 是否收到响应、响应状态如何？ | `dns` 关联 UDP/TCP DNS 请求和响应，给出观测时延与不完整原因 | 不解密 DoT/DoH |
| 明文 HTTP 服务是否响应、返回什么状态？ | `http1` 关联请求与响应，给出状态和观测时延 | 不解密 HTTPS，不分析 HTTP/2、HTTP/3 |
| TCP 上 TLS 初始协商到达哪一步？ | `tls` 提供可见 Hello、协商信息、明文 fatal alert 和不完整原因 | 可见 ServerHello 不等于完整握手成功 |
| 网络是否回显、收到何种差错？ | `icmp` 关联 Echo 请求/响应，解析 ICMP/ICMPv6 控制消息 | 被引用的 TCP/UDP 会话可以不存在，不强制归入端口会话 |

DNS、HTTP/1、TLS 只分析命中所订阅主标签的流量；Basic/Session 仍统计进入任务的全部适用报文。
ICMP 无须标签准入或共享 TCP 流。一个 TCP/UDP 会话可以产生多个 DNS/HTTP 事务，事务身份与
`session_id` 分开管理；因此协议结果行数不能直接当作连接数或输入包数。

`is_final=true` 表示该实体实例的生命周期已结束。是否获得响应、是否失败或证据不足，要看各模块的
业务状态和原因字段；终态本身不表示成功。协议期限依据报文采集时间及可靠的采集时间水位推进，
离线文件回放速度或普通空轮询不能当作协议超时证据。正常 EOF/Stop 会排空并收尾，失败或取消不会
伪造成功终态。每个任务独立保存状态并受预算约束；普通 DataFrame 输出也不会无限积存未观察实体的结果。

## TLS 初始握手分析

TLS 模块用于排查 TCP 上 TLS 1.2/1.3 初始协商。先部署 Flow Labeling，准备精确版本的标签配置，
再订阅要分析的主标签；下面的通道、配置引用和标签 ID 均需替换为环境中实际存在的值：

```sql
SELECT * FROM pcapfile.capture
USING npm.basic
WITH features='tls,labeling', observing='tls_handshake_ipv4',
     parameters='{"schema_version":1,"core":{"labeling":"config.tls-labels@7"},"tls":{"primary_label_ids":[1001],"handshake_timeout_ns":5000000000}}'
INTO dataframe.tls_handshakes
```

| `parameters.tls` 参数 | 默认值与范围 | 用途 |
| --- | --- | --- |
| `primary_label_ids` | 必填，1～256 个互异、非零且存在于标签配置中的 ID | 选择需要分析的流量 |
| `handshake_timeout_ns` | 5000000000，范围 1000000～300000000000 ns | 从候选 ClientHello 首字节的采集时间起计算观察期限 |
| `max_hello_bytes` | 65536，4096～1048576 bytes | 单个 Hello 上限，包含四字节握手头 |
| `fingerprints` | true | 提取 JA3/JA3S；需要当前 OpenSSL provider 提供 MD5 |
| `save_fingerprint_text` | false | 保存完整规范文本；要求 `fingerprints=true` |
| `max_fingerprint_text_bytes` | 4096，64～65536 bytes | 每份规范文本保存上限，超限整个值为 NULL，摘要不受影响 |
| `extract_server_certificate` | true | 提取可见 TLS 1.2 服务端叶证书；需要 SHA-256 |
| `max_certificate_message_bytes` | 262144，4096～1048576 bytes | Certificate 消息体上限，含三字节列表长度，不含握手头 |
| `max_leaf_certificate_bytes` | 65536，1024～262144 bytes | 首项 DER 上限；不得超过消息体上限减 6 |
| `max_certificate_count` | 16，1～256 | 证书列表项目数上限 |
| `max_certificate_field_bytes` | 4096，128～65536 bytes | subject/issuer 各自保存上限，超限整个值为 NULL |

只从捕获到 SYN 的方向的字节流起点识别初始 ClientHello；不扫描中途流量、STARTTLS 或代理隧道
寻找握手。没有建立 TLS 候选的会话不输出事件，每个候选最多一条终态事件；TLS 事件数不是全部 TCP 连接数。

| 结果字段 | 可读取的信息 |
| --- | --- |
| `client_sni` | 完整 ClientHello 中可见的外层 SNI，不推断 ECH 内部名称 |
| `client_alpn_protocols` | 客户端提出的 ALPN 列表，保存为 JSON 字符串数组；不等于协商结果 |
| `selected_version`、`cipher_suite` | 最终 ServerHello 选择的版本与密码套件；TLS 1.2 为 `0x0303`，TLS 1.3 为 `0x0304` |
| `selected_alpn` | TLS 1.2 明文 ServerHello 中可见的选择，当前保存为单个 JSON 字符串文本（含引号）；TLS 1.3 为 NULL |
| `server_hello_latency_ns` | 第一次完整 ClientHello 到最终完整 ServerHello 的捕获时差，有可靠时间才填写；不是 TCP 建连时长 |
| `hello_retry_count` | HelloRetryRequest 次数，0 或 1；重试仍属于同一事件，时延从第一次 ClientHello 计算 |

用 `outcome` 和 `incomplete_reason` 判断证据：`server_hello_observed` 只证明看见最终 ServerHello；
`fatal_alert_observed` 只在实际看见明文 fatal alert 时产生；`incomplete` 表示候选的观察不足或
无法继续解析，例如捕获缺口、截断、期限到达或未支持的消息。未见 ServerHello 不能直接判为服务端故障。
`incomplete_reason` 也会说明已见 ServerHello 后因加密边界、期限或会话结束而停止观察的原因。

模块不解密后续握手或应用数据，不验证证书、Finished 或身份，不分析 QUIC/DTLS；TLS 1.3 的后续
加密 record 不用于证明握手成功。超过 Hello 大小上限会得到协议不完整原因，任务预算不足、内存分配
或数据库写入失败则是任务执行失败，两者应分别排查。

### TLS 指纹与证书查询

JA3 使用首次完整 ClientHello，JA3S 使用最终非 HRR ServerHello；重试不会覆盖首次客户端指纹。
规范文本保留密码套件、扩展、组和点格式的原顺序，移除列表中的 GREASE，不排序；版本取
`legacy_version`（TLS 1.3 通常仍为十进制 771），协商版本另查 `selected_version`。
小写 MD5 摘要固定 32 个十六进制字符，用于特征比较；关闭原文保存、原文超限都不改变完整文本的摘要。
`ja3_text_length` / `ja3s_text_length` 记录完整规范文本字节数，无法完整解析时为 NULL。
指纹状态为 disabled/not_observed/incomplete/malformed/limit_exceeded/complete；原文状态为
not_saved/unavailable/too_long/complete。名称状态为 unavailable/too_long/complete，其中 complete 可表示合法空名称。
配置严格校验类型、范围、未知项、重复项和保存依赖；当前 provider 缺少已启用的算法时，Open 原子失败。

TLS 1.2 在最终 ServerHello 后、首个 CCS 前提取首个服务端 Certificate，仅缓存并解码叶证书；
其余项目按长度验证和计数，不保留整链。SHA-256 对原始收到的叶证书 DER 计算，固定 64 个小写十六进制字符。
名称使用 OpenSSL RFC2253 格式。TLS 1.3 证书为 `encrypted`，非 X.509 类型为 `unsupported_type`，
关闭提取为 `disabled`，未观察到消息为 `not_observed`；部分、超限和畸形分别为 `incomplete`、
`limit_exceeded`、`malformed`。细分原因通过 `server_certificate_reason` 查看。
证书尚未完整解析时不提交叶证书字段；已完整提取的事实在后续 gap、超时或 fatal alert 后保留。

`server_leaf_not_before_unix_s` / `server_leaf_not_after_unix_s` 是 **UTC Unix 秒 Int64**，支持至 9999 年；
采集时间 `server_certificate_at_ns` 使用纳秒。任一日期无效或倒置时，两日期均为 NULL，
`server_leaf_validity_status=invalid`。这描述证书内容，不执行签名、证书链、吊销或信任校验。
`complete` 和 `server_hello_observed` 均不能作为完整握手成功的结论。JA4、原始证书和应用数据不入库。

将前面的分析 SQL 改为 `INTO sqlite.local`，使用返回的实际 `run_id` 查询；IPv6 将实体后缀换为 `_ipv6`。
以下 `<run_id>` 及数据库通道 `local` 均替换为实际值；调查时刻示例固定为 2051-01-01 UTC：

```sql
SELECT ja3, ja3s, COUNT(*) AS sessions
FROM sqlite.local.npm_tls_handshake_ipv4_final
WHERE __npm_run_id = '<run_id>' AND ja3_status = 'complete' AND ja3s_status = 'complete'
GROUP BY ja3, ja3s
INTO dataframe.tls_fingerprints;

SELECT session_id, client_sni, server_leaf_sha256, server_leaf_subject, server_leaf_not_after_unix_s
FROM sqlite.local.npm_tls_handshake_ipv4_final
WHERE __npm_run_id = '<run_id>' AND server_certificate_status = 'complete'
  AND server_leaf_validity_status = 'complete' AND server_leaf_not_after_unix_s < 2556144000
INTO dataframe.tls_expiring;
```

### TLS 提取性能与资源

Hello 缓冲沿用消息上限，字段读取使用借用视图；摘要以 1 KiB scratch 分批送入 EVP，关闭原文时不拼接完整规范字符串。
证书先检查消息、数量及叶长度上限，再申请叶缓冲；跳过其他项目，不申请整条链缓冲。服务端完整叶证书仅解码一次。
任务在创建候选前按配置预留状态、输出复制与 OpenSSL 临时对象开销；关闭证书提取不预留证书容量。
当前每候选基础预留约为 `64 KiB + 8 × max_hello_bytes`，开启证书时另加
`64 KiB + 32 × max_leaf_certificate_bytes + 8 × max_certificate_field_bytes`，
开启原文时另加 `8 × max_fingerprint_text_bytes`，还包括会话身份和编码期间的临时预算。
提高上限会降低相同任务预算能同时容纳的候选数；预算不足使任务明确失败。

2026-12-08 本机测量：WSL2/Linux x86-64，Intel i9-13900H，固定 CPU 0，GCC 13.3/C++17/O3，
OpenSSL 3.0.13、Arrow 22.0.0。每负载/模式预热后执行 10～500 次，独立运行三轮取每握手耗时中位数；
计时覆盖解析，或共享流消费→握手→Arrow→同步 emitter，包含分配计数开销，不含 PCAP、数据库和网络 I/O。
两实现使用相同 fixture、优化级别和 CPU；修改前基线输出 25 列，当前固定 52 列。

| 短 Hello、332-byte 叶、单项链 | 解析 µs/握手 | 完整链路 µs/握手 | C++ new/握手 | OpenSSL 分配/握手 | Arrow 分配/握手 |
| --- | ---: | ---: | ---: | ---: | ---: |
| 修改前 25 列 | 0.23 | 14.37 | 203 | 0 | 55 |
| 当前 52 列，双提取关闭 | 0.31 | 36.13 | 425 | 0 | 125 |
| 仅指纹 | 1.18 | 38.84 | 431 | 6 | 125 |
| 仅证书 | 92.38 | 132.83 | 432 | 859 | 125 |
| 指纹和证书，原文关闭 | 93.21 | 135.68 | 438 | 865 | 125 |

C++/OpenSSL/Arrow 列为完整链路分配次数，C++ 统计普通 new/new[]，不代表全部 libc 分配或 RSS。
52 列即使保存 NULL 也有固定输出成本；短样本 Arrow 累计申请从 4992 bytes/握手升至双关闭时 9856 bytes、
双开启时 10176 bytes。不能把新增固定列成本解释为纯指纹成本。

| 双提取开启、原文关闭的完整链路负载 | µs/握手 | C++ + OpenSSL + Arrow 观测峰值合计 bytes | 任务预留峰值 bytes |
| --- | ---: | ---: | ---: |
| 短 Hello、332-byte 叶、16 项链、4096-byte 输入 | 136.83 | 41592 | 2818448 |
| 8000 个扩展、332-byte 叶、16 项链、256-byte 输入 | 296.22 | 73672 | 2818448 |
| 8000 个扩展、48360-byte 叶、单项链、4096-byte 输入 | 320.06 | 188664 | 2818448 |
| 短 Hello、262126-byte 叶、单项链、4096-byte 输入 | 328.84 | 797752 | 9601424 |
| 短 Hello、246370-byte 叶、8000 个名称项、256-byte 输入 | 7251.49 | 2274696 | 9761424 |
| 短 Hello、332-byte 叶、256 项链、4096-byte 输入 | 143.47 | 41624 | 9601424 |

后两类大叶/256 项链使用消息 1 MiB、叶 256 KiB、字段 64 KiB、数量 256 的配置；其余采用默认限制。
峰值合计使用 C++ 和 OpenSSL 的 malloc usable 活跃峰值加 Arrow 输出时活跃量，分开计量后相加属于保守观测，
不含分配器保留的 arena/RSS。边界样本均低于配置预留，Abort 后任务预算为零；这只校准已测输入，不是生产容量保证。
1/16 项链的叶解码分配量一致，长链增加定界扫描而不增加保存量。解析入口覆盖 256/4096 字节分片，生产模块内部切块为 256 字节。
还验证了原文关闭、4096-byte 超限丢弃和 65536-byte 完整保存三种模式，摘要保持一致；长样本的原文约 40 KiB，
超限不保存前缀。按负载和上限选择配置，性能不能由证书字节数单独推算，大量名称项会显著增加 X.509 解码成本。

复测使用 `cmake --build build --target benchmark_npm_tls` 后运行 `build/output/benchmark_npm_tls`，
JSON 行给出耗时/吞吐、确定的 Hello/叶内容复制字节、保存文本、分配、保留量与预算；`retained_api_peak` 为回调后的抽样，
会漏掉回调内短暂峰值，须结合分配峰值读取。基线和原始样本为本地验收缓存，使用功能不依赖该缓存。

## 保存所有实体并查询

SQLite、MySQL、PostgreSQL、ClickHouse 都支持两段数据库托管目标：

```sql
SELECT * FROM pcapfile.capture
USING npm.basic
WITH features='basic,session'
INTO mysql.npm
```

`mysql.npm` 表示 MySQL 类型下名为 npm 的数据库通道，实际数据库由通道配置决定；同样可使用
`sqlite.<通道名>`、`postgres.<通道名>` 或 `clickhouse.<通道名>`。这是保存全部实体的托管目标，
不接受三段式单表目标。每条分析 SQL 只有一个目标；需要 DataFrame 时，从保存后的关系另行查询。

源阶段 `WHERE`（位于 `USING` 前）缩小所有模块的分析输入。指定具体族 `observing` 时，投影和
算子结果阶段 `WHERE` 只处理前台所选实体，数据库仍保存全部启用实体；省略 observing 时要求
`SELECT *` 且没有结果阶段过滤。

任务响应的 `result` 提供 `run_id`、`run_status`、`metadata_status`、`rows_written` 和 `entities[]`。
`rows_written` 是已确认写入的结果行数，不是输入包数；各实体给出 Schema 版本及
`history_relation`、`latest_relation`、`final_relation`，应直接使用这些实际关系名查询。
每个实体按 Schema 版本提供三种只读关系：

| 关系 | 内容 |
| --- | --- |
| `npm_<entity>_history` | 运行内全部可见 revision |
| `npm_<entity>_latest` | 运行内每个实体实例的最新 revision |
| `npm_<entity>_final` | `is_final=true` 的终态 |

```sql
SELECT * FROM mysql.npm.npm_session_ipv4_latest
WHERE __npm_run_id='替换为本次响应中的run_id'
INTO dataframe.latest_sessions
```

关系包含 `__npm_run_id`、`__npm_task_id`、`__npm_run_status`。同一 task_id 的重复执行仍由 run_id 隔离；
latest 表示各运行内每个实例的最大 revision，不是“最近一次运行”。Basic/Session 的快照会更新 revision，
独立协议事件则固定 `revision=1`、`is_final=true`，所以同一事件可以在三种关系中分别查到。
它们是同一保存结果的查询视图，不要把三种查询结果相加统计事件数。
需要基线分析时，按明确 run_id 读取 Basic history 的 interval 增量，见 [Baseliner 使用说明](baseliner.md)。

### 数据库结果的默认说明与运行依据

NPM 字段字典是随算子契约提供的静态产品定义。SQLite、MySQL、PostgreSQL 或 ClickHouse 中已有的受管 NPM 对象，
在“通道管理 → 数据库通道 → 浏览”选定后即可查看默认说明，空表也适用，无需重新执行 NPM。
系统按受管目录核验实体、结构版本和关系身份，并保留数据库实际类型及可空性；不只凭表名套用。
使用已配置且支持 NPM 托管结果的数据库通道即可，无需先建立标准或手工填写字典、字段身份、绑定。
Basic、Session、DNS、HTTP1、TLS、ICMP 的 IPv4/IPv6 共十二个实体包含 540 个分析字段；每个启用实体的
history/latest/final 三个视图均可读取静态说明，真实执行时再分别形成精确字典与绑定。三个附加运行列和 `npm_result_runs` 运行目录也有必要解释。
未启用实体不属于本次运行，说明已发布也不表示某实体一定观察到了分析行。

在“通道管理 → 数据库通道”，找到目标数据库连接，点击“浏览”，选中受管对象，
在“数据说明”查看行含义、字段、单位、时间、NULL/有效性、枚举和统计限制。选择对象与阅读说明只读元数据；
切换“数据预览”才读取分析行。沿用原字段表和保存入口，操作详见[通道与算子说明](data-semantics.md)。

普通程序通过同一对象接口读取，例如本次使用记录已明确给出下列 DNS 关系时：

```json
POST /api/semantics/v1/describe
{
  "target": {
    "kind": "channel",
    "locator": {
      "kind": "database_table",
      "type": "mysql",
      "name": "npm",
      "table": "npm_dns_transaction_ipv4_final"
    }
  }
}
```

将 `type`、`name` 与 `table` 替换为本次实际通道和关系。响应 `data.description.document` 包含实体与字段语义，
`data.basis.dictionary_ref`、`binding_ref` 为精确版本；原生类型和可空性来自目标数据库的实际对象，不能拿作者契约中的
Arrow 声明替代。读取不会执行 NPM、读取分析行、创建说明版本或更新绑定。
没有人工保存或运行绑定时，`description.origin=producer_default`，字典和绑定引用为 null；
`basis.contract_ref`、`component_revision` 以及 `structure.producer_metadata.dictionary_source` 给出静态定义的精确来源。
已有绑定优先返回已保存说明；点击“保存”才持久化当前对象的补充。内部 `_data` 和 `npm_result_entities` 也有静态说明，
其存储/管理行含义与公开分析视图不同，常规分析仍优先选择 history/latest/final。

运行依据来自任务响应 `contract_checks[].use_ref`。直接使用该精确引用调用
`POST /api/semantics/v1/resolve`，请求为 `{"exact_reference":"替换为响应中的完整 use_ref","view":"document"}`。
完整托管发布可能超过一次 HTTP 等待时间。可通过 `POST /api/tasks/batch/execute` 以 `mode="async"`
提交并保留返回的 `task_id`，再用 `POST /api/tasks/result` 和 `{"task_id":"该任务ID"}` 查询完成状态。
异步任务的精确 `contract_checks` 从 Gateway 的既有 `POST /tasks/detail` 读取，请求使用同一 `task_id`；
Web 的 `/api/tasks/result` 仅返回结果摘要。请求超时后先查询原任务，避免重复提交。
返回使用记录中的 `contract_ref`、`component_revision`、`effective_parameters`、`normalized_config` 与
`config_refs` 对应该次执行；`execution_context.npm` 提供：

| 内容 | 用途 |
| --- | --- |
| `run_id`、`input_namespace` | NPM 托管运行及输入范围；此 run_id 与通用使用记录自身的 run_id 不同 |
| `run_catalog` | 运行目录的 locator、dictionary_ref、binding_ref |
| `entities[].entity_id`、`schema_version`、`description_state` | 本次受管实体及其说明发布状态，不代替分析行是否存在的判断 |
| `entities[].relations[]` | 每个公开 view 的实际 locator 与本次成功发布的精确 dictionary_ref/binding_ref |

按记录内的精确引用继续 resolve 即可取得完整依据，不要自行拼接 revision 或改用当前最新版本。
`managed_results` 仍是不透明集合，通用输出检查的 `not_observed` 不表示这些具体关系不存在，也不能把静态 Schema 当作逐表产出观察。

共享视图可包含多个运行。查询时限定 `__npm_run_id`；共享默认说明不代表所有历史行使用当前运行参数。
没有相应运行记录时，不能从当前配置补造历史依据。Session→同族 Basic，以及 DNS/HTTP1/TLS→同族 Session 的
关系包含运行、session 和观测域映射；还须保持输入命名空间一致。Basic 周期和 Session 采样各自修订，不能用相同
revision 等值拼接，也不承诺一对一；ICMP 的引用字段不强制建立会话关系。

人工补充保存为当前对象的新精确版本，其他视图/实体和作者机器契约保持各自版本；后续默认初始化保留已保存的补充。
此前使用记录和字典精确版本仍可读取。结构或作者组件来源不符时报告核对错误，不把同名对象直接认作相同来源。
元数据发布失败会使任务明确失败；数据已提交后记录说明失败时保留数据，通过 `data_state`/`metadata_state` 和错误区分，
不能据失败响应声称已回滚分析结果。`metadata_status=known` 只确认受管状态落库，不能证明字段含义或业务数据质量。

静态说明读取和执行发布依赖经核验的受管目录及通用结构描述接口，不按数据库产品名称分支，也不在 NPM 中查询系统目录。
新增后端须提供 NPM 托管存储与 `IChannelDatasetDescriptor` 结构能力；完成该适配后无需修改 NPM 领域说明或公共定位 Schema。
字段保留原生类型，例如 UInt64 在 MySQL 为 BIGINT UNSIGNED、PostgreSQL 为 NUMERIC(20,0)、ClickHouse 为 UInt64；
视图的可空性以数据库实际元数据为准。尚未实现的后端由结构提供者明确报错。

有限来源支持 PCAP/PCAPNG，读取沿用普通 HTTP/IID 与现有页面；实时来源、Kafka、独立 DataFrame 输出和任意 SQL
投影/聚合后的来源传播不在此交付范围。
已有受管对象可直接读取静态字典，不需要新分析任务。静态说明不会补造旧运行的实际配置、执行版本或观测结果；
这些事实仍须来自对应运行记录。
加载更新后的 Config、Database 与 NPM 插件后即可读取。若 C++ 算子来自上传副本，还需在“算子管理”更新并激活
新构建的 `libflowsql_npm_basic.so`，使其静态作者契约完成登记；无需重新执行采集或分析。

### 运行状态与结果保留期

| `run_status` | 对查询的意义 |
| --- | --- |
| `writing` | 正在写入；当前可见结果只是已提交前缀 |
| `completed` | 正常完成并排空结果 |
| `incomplete` | 失败或取消；已提交结果可保留用于排查，不能当作完整运行 |
| `purging` | 正在回收过期运行，公开关系不再显示该运行 |

写入失败时不会自动重放提交结果未知的批次。`metadata_status='unknown'` 表示运行状态落库结果无法
确认，即使响应报告失败，也不能据此声称数据库已成功标记为 incomplete；`known` 表示状态落库已确认。
`npm_` 是托管对象的保留前缀，同名对象冲突或手工改变托管表结构会使打开失败，不会自动覆盖用户表。

默认不自动过期。托管目标可设置本次运行的保留期，例如 30 天：

```sql
SELECT * FROM pcapfile.capture
USING npm.basic
WITH features='basic,session',
     parameters='{"schema_version":1,"core":{"result":{"retention_days":30}}}'
INTO mysql.npm
```

`retention_days` 为 1～3650 的整数，仅作用于本次 run，从运行创建时间计算；普通 DataFrame 目标不接受
该配置。到期后公开关系不再显示该运行；终态运行的物理数据由后续托管任务打开时分批回收，
没有新任务时回收可以延后，`writing` 运行的物理数据不自动清除。

ClickHouse 使用 MergeTree 存储，通过 ArrowStream 列式批次同步写入，自动复用写连接；无需额外开关。
结果数据不再展开为 URL 中的逐字段参数，系统列和 IPC 缓冲受同一 pending 预算控制。
成功响应才增加已确认行数；批次在现有 ProcessBlock、Flush/EOF 和发布前排空，数据库变慢会形成背压。

## 完整分析与入库字段字典

下列字典覆盖当前六个结果模块的全部分析列，并按实际 Schema 顺序列出。每个模块分别输出 IPv4、IPv6
实体，Schema 版本均为 1；同模块两族字段名、nullable 和业务含义一致，地址类型不同。
托管数据库消费者原样保存这些分析列，不受 observing、前台投影或结果过滤影响。

| 模块 | 实体名（两族） | 分析列数/实体 | 物理表列数/实体 | 公开关系列数/实体 | 结果粒度 |
| --- | --- | ---: | ---: | ---: | --- |
| basic | basic_ipv4 / basic_ipv6 | 31 | 33 | 34 | 会话累计快照 + 周期增量 |
| session | session_ipv4 / session_ipv6 | 49 | 51 | 52 | 会话累计性能快照 |
| http1 | http1_transaction_ipv4 / http1_transaction_ipv6 | 86 | 88 | 89 | 一次 HTTP/1 事务终态 |
| tls | tls_handshake_ipv4 / tls_handshake_ipv6 | 52 | 54 | 55 | 一个初始 TLS 候选握手终态 |
| dns | dns_transaction_ipv4 / dns_transaction_ipv6 | 25 | 27 | 28 | 一次 UDP/TCP DNS 事务终态 |
| icmp | icmp_event_ipv4 / icmp_event_ipv6 | 27 | 29 | 30 | 一次 Echo 关联或错误事件 |

列数包含身份、时间、维度、状态和数值指标，不能把全部列都当成数值指标。六类 Schema 单族合计 270 个
列定义，两族合计 540 个；它们分布在 12 个实体中，不是一张 540 列的宽表。
物理表比分析结果多 2 列，公开 history/latest/final 关系多 3 列，详见[存储附加字段](#存储附加字段与类型映射)。

字典类型为 Arrow 类型：UInt8/16/32/64 为无符号整数，Int64 为有符号整数，Float64 为双精度，
Boolean 为布尔值，Utf8 为字符串。`IP` 在 IPv4 实体是 UInt32，在 IPv6 实体是 FixedSizeBinary(16)。
IPv4 使用无符号地址数值，IPv6 保存网络序 16 字节；nullable 为“是”仅表示允许 NULL，具体填值还须看状态。
绝对时间用 epoch 纳秒，时差用 ns，流量用 byte，速率用 bit/s，次数用对应的包、事务或样本单位。

A/B 按地址的网络序字节排序，同地址时按端口排序；方向 0=A→B，1=B→A。客户端/服务端由
`tcp_initiator`、请求方向或 `client_direction` 判断。Basic/Session 为 cumulative，revision 随交付递增；
DNS/HTTP1/TLS/ICMP 为 event，固定 revision=1、is_final=true。

`observed_at` 的来源依路径不同：离线 Basic 周期结果在交付时取系统墙钟；实时快照沿用时间通知的墙钟，
包触发的结果、协议正常事件和离线结束路径也会使用报文/消息采集时间或任务当前观察参考时间；
协议期限结果可使用采集水位。统一解释为结果参考时间，不能跨模块将其一律当作包时间或数据库写入时间。
分析报文时使用 first/last、请求/响应时间，分析 Basic 周期时使用 period_start/end。

### Basic 输出与共享核心的依赖

`npm.basic` 是组合分析算子的名称，`features` 中的 `basic` 是可选的基础统计结果模块。
各分析模块读取共享核心的报文、会话视图及时间/生命周期通知，不读取 Basic 的结果表作为分析输入。
例如 `features='session'`、`features='http1,labeling'`、`features='tls,labeling'` 和
`features='icmp'` 都可以在未启用 Basic 结果输出时使用相应分析能力；协议模块仍需满足各自配置与准入条件。

| 消费模块或链路 | 实际依赖 | Basic 输出字段变更的影响 |
| --- | --- | --- |
| Session | 共享会话视图、方向、识别结果及生命周期通知；独立构建性能结果 | 不读取 Basic 的 is_final、end_reason 或 interval_*；自身终态字段独立生成 |
| HTTP/1、TLS | 标签准入、共享会话及 TCP 字节流 | 不读取 Basic 指标；仍需要核心和共享流提供连接关闭/EOF 通知以排空未完成事务 |
| DNS | UDP 输入、共享会话；TCP 输入复用共享字节流及标签准入 | 不读取 Basic 指标；事务超时与会话/流收尾继续由现有输入链路驱动 |
| ICMP | 独立控制报文输入，可选关联共享会话 | 不读取 Basic 指标，也不要求启用 Session 性能模块 |
| 统一结果路由与入库 | 实体 Schema、身份、revision、observed_at 及当前强制的 is_final 映射 | 删除 Basic 的 is_final 必须同步调整公共校验和终态关系，其他实体的终态校验仍须保留 |
| Baseliner 的 npm_period_increment | 周期边界、周期增量；读取 is_final 和方向包数增量跳过仅标记终结的记录 | 删除 interval_* 会改变其输入契约，不能直接用累计量替换增量指标 |

当前 5 个 `interval_*` 字段记录周期包数/字节数增量，有独立于会话终结的统计用途。
例如同一会话两次快照的 `wire_bytes_total` 为 100、250，对应周期增量为 100、150；
累计值相加为 350，会重复统计首个周期的 100 字节。只保留累计值时，下游须按同一 run/session 的连续
快照计算差分，并明确首条快照、缺失前序快照与查询时间范围的处理，再用于周期流量汇总或基线学习。
3 个 `period_*` 字段表示采集时间统计窗口及窗口完整性，不判断会话是否终结。

会话关闭、超时、五元组复用与 EOF 的内部处理还负责共享状态回收和协议事务收尾。
Basic 是否保存会话终态字段不改变这些核心职责；Session 的会话终态结果通过独立模块输出。
以下字段字典描述当前实现，尚未实施字段删除。

源码依据：[模块目录与输入适配](../src/operators/npm_basic/core/npm_module_catalog.cpp)、
[共享核心与模块创建](../src/operators/npm_basic/core/npm_basic_task_runtime.cpp)、
[Session 独立结果构建](../src/operators/npm_basic/modules/session/npm_session_analysis_module.cpp)、
[公共实体校验](../src/operators/npm_basic/npm_protocol_contract.cpp)、
[结果入库](../src/operators/npm_basic/npm_basic_result_consumer.cpp)、
[Baseliner 周期增量消费](../src/operators/baseliner/bucket_aggregator.cpp)。

### basic 分析字段

实体：`basic_ipv4` / `basic_ipv6`，每族 31 列。

| 字段 | Arrow 类型 | 可为 NULL | 含义、单位与有效条件 |
| --- | --- | --- | --- |
| `session_id` | `UInt64` | 否 | 身份：任务内唯一会话实例 ID；复用同一五元组的新连接使用新 ID；跨运行须结合 run_id。 |
| `observation_domain_id` | `UInt64` | 否 | 维度：由 source_domains 解析的观测域 ID；不等同输入 source_id。 |
| `revision` | `UInt64` | 否 | 版本：同一实体实例内从 1 递增的结果版本；各实体独立管理，Basic 与 Session 的 revision 不保证对齐。 |
| `observed_at` | `Int64` | 否 | 时间：本条结果的观察/交付参考时间，单位 ns；来源见字典开头的时间口径，不能代替报文时间或统计周期。 |
| `is_final` | `Boolean` | 否 | 生命周期：是否为该实例终态；不代表协议成功或运行完整。 |
| `transport_protocol` | `UInt8` | 否 | 维度：IP 传输协议号，TCP=6、UDP=17；区别于 NPI 应用协议 ID。 |
| `a_ip` | `IP` | 否 | 维度：规范化端点 A 的 IP；不是固定的客户端地址。 |
| `b_ip` | `IP` | 否 | 维度：规范化端点 B 的 IP；不是固定的服务端地址。 |
| `a_port` | `UInt16` | 否 | 维度：规范化端点 A 的 TCP/UDP 端口。 |
| `b_port` | `UInt16` | 否 | 维度：规范化端点 B 的 TCP/UDP 端口。 |
| `first_ns` | `Int64` | 否 | 时间：当前累计范围内最早观察到的报文采集时间，单位 ns。 |
| `last_ns` | `Int64` | 否 | 时间：当前累计范围内最晚观察到的报文采集时间，单位 ns。 |
| `packets_ab` | `UInt64` | 否 | 指标：A→B 累计观察包数，单位 packet；包括观察到的重传包。 |
| `packets_ba` | `UInt64` | 否 | 指标：B→A 累计观察包数，单位 packet；包括观察到的重传包。 |
| `wire_bytes_ab` | `UInt64` | 否 | 指标：A→B 累计 wire_len，单位 byte；包括重传，不是 cap_len 或应用正文长度。 |
| `wire_bytes_ba` | `UInt64` | 否 | 指标：B→A 累计 wire_len，单位 byte；包括重传，不是 cap_len 或应用正文长度。 |
| `primary_label_id` | `UInt32` | 是 | 维度：主标签 ID；关闭 labeling 为 NULL，启用但未命中为 0，命中为非零 ID。 |
| `protocol_status` | `Utf8` | 否 | 状态：NPI 识别状态 pending / identified / unknown；终态不会为 pending。 |
| `protocol_id` | `UInt16` | 是 | 维度：NPI 应用协议 ID；仅 identified 时填写。 |
| `protocol_sub_id` | `UInt16` | 是 | 维度：NPI 子协议 ID；未识别时为 NULL，识别后仍可没有子协议。 |
| `protocol` | `Utf8` | 是 | 维度：由当前 NPI 词典解析的协议名称；仅 identified 时填写。 |
| `end_reason` | `Utf8` | 是 | 状态：终态为 closed / idle_timeout / tuple_reuse / eof；活动快照为 NULL。 |
| `wire_bytes_total` | `UInt64` | 否 | 派生指标：wire_bytes_ab + wire_bytes_ba，单位 byte。 |
| `period_start_ns` | `Int64` | 是 | 时间：UTC epoch 对齐周期的名义左边界，单位 ns；final 模式为 NULL。 |
| `period_end_ns` | `Int64` | 是 | 时间：周期的名义右边界，单位 ns；final 模式为 NULL。 |
| `period_complete` | `Boolean` | 是 | 状态：是否由安全时间水位确认覆盖到周期右边界；尾部不足一周期为 false；final 模式为 NULL。 |
| `interval_packets_ab` | `UInt64` | 是 | 指标：本次交付的 A→B 周期包数增量，单位 packet；final 模式为 NULL。 |
| `interval_packets_ba` | `UInt64` | 是 | 指标：本次交付的 B→A 周期包数增量，单位 packet；final 模式为 NULL。 |
| `interval_wire_bytes_ab` | `UInt64` | 是 | 指标：本次交付的 A→B 周期 wire_len 增量，单位 byte；final 模式为 NULL。 |
| `interval_wire_bytes_ba` | `UInt64` | 是 | 指标：本次交付的 B→A 周期 wire_len 增量，单位 byte；final 模式为 NULL。 |
| `interval_wire_bytes_total` | `UInt64` | 是 | 派生指标：两方向 interval_wire_bytes 之和，单位 byte；final 模式为 NULL。 |

累计字段截至已交付周期边界；周期增量可以累加，累计值不能跨 revision 求和。正常结束可能追加同一
周期的零增量终态记录，终态不重复交付已统计流量。8 个 period/interval 字段在 final 模式全部为 NULL。

### session 分析字段

实体：`session_ipv4` / `session_ipv6`，每族 49 列。

| 字段 | Arrow 类型 | 可为 NULL | 含义、单位与有效条件 |
| --- | --- | --- | --- |
| `session_id` | `UInt64` | 否 | 身份：任务内唯一会话实例 ID；复用同一五元组的新连接使用新 ID；跨运行须结合 run_id。 |
| `observation_domain_id` | `UInt64` | 否 | 维度：由 source_domains 解析的观测域 ID；不等同输入 source_id。 |
| `revision` | `UInt64` | 否 | 版本：同一实体实例内从 1 递增的结果版本；各实体独立管理，Basic 与 Session 的 revision 不保证对齐。 |
| `observed_at` | `Int64` | 否 | 时间：本条结果的观察/交付参考时间，单位 ns；来源见字典开头的时间口径，不能代替报文时间或统计周期。 |
| `is_final` | `Boolean` | 否 | 生命周期：是否为该实例终态；不代表协议成功或运行完整。 |
| `transport_protocol` | `UInt8` | 否 | 维度：IP 传输协议号，TCP=6、UDP=17；区别于 NPI 应用协议 ID。 |
| `a_ip` | `IP` | 否 | 维度：规范化端点 A 的 IP；不是固定的客户端地址。 |
| `b_ip` | `IP` | 否 | 维度：规范化端点 B 的 IP；不是固定的服务端地址。 |
| `a_port` | `UInt16` | 否 | 维度：规范化端点 A 的 TCP/UDP 端口。 |
| `b_port` | `UInt16` | 否 | 维度：规范化端点 B 的 TCP/UDP 端口。 |
| `first_ns` | `Int64` | 否 | 时间：当前累计范围内最早观察到的报文采集时间，单位 ns。 |
| `last_ns` | `Int64` | 否 | 时间：当前累计范围内最晚观察到的报文采集时间，单位 ns。 |
| `duration_ns` | `Int64` | 否 | 派生指标：last_ns - first_ns，单位 ns；是已观察跨度，不是业务请求或完整连接持续时间。 |
| `primary_label_id` | `UInt32` | 是 | 维度：主标签 ID；关闭 labeling 为 NULL，启用但未命中为 0，命中为非零 ID。 |
| `protocol_status` | `Utf8` | 否 | 状态：NPI 识别状态 pending / identified / unknown；终态不会为 pending。 |
| `protocol_id` | `UInt16` | 是 | 维度：NPI 应用协议 ID；仅 identified 时填写。 |
| `protocol_sub_id` | `UInt16` | 是 | 维度：NPI 子协议 ID；未识别时为 NULL，识别后仍可没有子协议。 |
| `protocol` | `Utf8` | 是 | 维度：由当前 NPI 词典解析的协议名称；仅 identified 时填写。 |
| `end_reason` | `Utf8` | 是 | 状态：终态为 closed / idle_timeout / tuple_reuse / eof；活动快照为 NULL。 |
| `packets_ab` | `UInt64` | 否 | 指标：A→B 累计观察包数，单位 packet；包括观察到的重传包。 |
| `packets_ba` | `UInt64` | 否 | 指标：B→A 累计观察包数，单位 packet；包括观察到的重传包。 |
| `wire_bytes_ab` | `UInt64` | 否 | 指标：A→B 累计 wire_len，单位 byte；包括重传，不是 cap_len 或应用正文长度。 |
| `wire_bytes_ba` | `UInt64` | 否 | 指标：B→A 累计 wire_len，单位 byte；包括重传，不是 cap_len 或应用正文长度。 |
| `payload_bytes_ab` | `UInt64` | 否 | 指标：A→B 累计传输层声明 payload 字节数，单位 byte；包括重复序列及未完全捕获的声明负载。 |
| `payload_bytes_ba` | `UInt64` | 否 | 指标：B→A 累计传输层声明 payload 字节数，单位 byte；包括重复序列及未完全捕获的声明负载。 |
| `rate_status` | `Utf8` | 否 | 状态：valid / insufficient_span；duration_ns=0 时为 insufficient_span，速率全部为 NULL。 |
| `wire_bps_ab` | `Float64` | 是 | 派生指标：A→B wire_bytes × 8 × 10^9 / duration_ns，单位 bit/s；仅 rate_status=valid。 |
| `wire_bps_ba` | `Float64` | 是 | 派生指标：B→A wire_bytes × 8 × 10^9 / duration_ns，单位 bit/s；仅 rate_status=valid。 |
| `payload_bps_ab` | `Float64` | 是 | 派生指标：A→B payload_bytes × 8 × 10^9 / duration_ns，单位 bit/s；仅 rate_status=valid。 |
| `payload_bps_ba` | `Float64` | 是 | 派生指标：B→A payload_bytes × 8 × 10^9 / duration_ns，单位 bit/s；仅 rate_status=valid。 |
| `tcp_unique_payload_bytes_ab` | `UInt64` | 是 | 指标：A→B 按 TCP 序列区间去重的累计 payload，单位 byte；UDP 或序列歧义时为 NULL。 |
| `tcp_unique_payload_bytes_ba` | `UInt64` | 是 | 指标：B→A 按 TCP 序列区间去重的累计 payload，单位 byte；UDP 或序列歧义时为 NULL。 |
| `tcp_unique_payload_bps_ab` | `Float64` | 是 | 派生指标：A→B unique_payload_bytes × 8 × 10^9 / duration_ns，单位 bit/s；需正时长和可判定序列。 |
| `tcp_unique_payload_bps_ba` | `Float64` | 是 | 派生指标：B→A unique_payload_bytes × 8 × 10^9 / duration_ns，单位 bit/s；需正时长和可判定序列。 |
| `tcp_handshake_status` | `Utf8` | 否 | 状态：complete / partial / not_observed / ambiguous / not_applicable。 |
| `tcp_initiator` | `Utf8` | 是 | 维度：a / b，表示可识别的 SYN 发起端；complete/partial 时有值，UDP 或无可靠证据时为 NULL。 |
| `tcp_handshake_duration_ns` | `Int64` | 是 | 指标：初始 SYN 到完成三次握手的 ACK 的观察时差，单位 ns；仅 complete 时填写。 |
| `tcp_synack_rtt_ns` | `Int64` | 是 | 指标：SYN 到匹配 SYN-ACK 的观察时差，单位 ns；complete 或有足够证据的 partial 时填写。 |
| `tcp_rtt_status` | `Utf8` | 否 | 状态：valid / no_sample / ambiguous / not_applicable；不是单独的网络健康判断。 |
| `tcp_rtt_samples` | `UInt64` | 是 | 指标：有效 TCP 发送/累计 ACK 时差样本数；no_sample 时为 0，ambiguous/UDP 时为 NULL。 |
| `tcp_rtt_min_ns` | `Int64` | 是 | 指标：有效 RTT 样本最小值，单位 ns；仅 tcp_rtt_status=valid 时填写。 |
| `tcp_rtt_mean_ns` | `Int64` | 是 | 指标：有效 RTT 样本平均值，整数 ns；仅 valid 时填写，按样本和/样本数截取整数。 |
| `tcp_rtt_max_ns` | `Int64` | 是 | 指标：有效 RTT 样本最大值，单位 ns；仅 valid 时填写。 |
| `tcp_retransmission_status` | `Utf8` | 否 | 状态：valid / ambiguous / not_applicable；valid 的零重传与无法判定的 NULL 分别表达。 |
| `tcp_retrans_packets_ab` | `UInt64` | 是 | 指标：A→B 观察到 payload 序列重叠的包数，单位 packet；仅重传状态 valid；不等同网络丢包数。 |
| `tcp_retrans_packets_ba` | `UInt64` | 是 | 指标：B→A 观察到 payload 序列重叠的包数，单位 packet；仅重传状态 valid；不等同网络丢包数。 |
| `tcp_retrans_payload_bytes_ab` | `UInt64` | 是 | 指标：A→B 观察到重复 payload 序列的字节数，单位 byte；仅重传状态 valid。 |
| `tcp_retrans_payload_bytes_ba` | `UInt64` | 是 | 指标：B→A 观察到重复 payload 序列的字节数，单位 byte；仅重传状态 valid。 |
| `measurement_flags` | `UInt32` | 否 | 状态位：1=中途开始，2=payload 截断，4=时间戳倒退，8=序列歧义，16=SYN 重传；可组合。 |

Session 与 Basic 共用会话，Session 的采样与 Basic 采集时间周期边界并非同一机制，不能用相同 revision
直接拼接两者；需同时明确 run、session 和时间口径。Session 的 6 个 bps 字段均为会话累计平均速率。
UDP 的所有 TCP 专属数值/发起端字段为 NULL，TCP 状态为 not_applicable；序列歧义时去重、重传和 RTT
相关数值不可用。RTT 为当前捕获点同时可见的发送与累计 ACK 观察时差，当前 Schema 没有 RTT 分位数或方向列。

### http1 分析字段

实体：`http1_transaction_ipv4` / `http1_transaction_ipv6`，每族固定 86 列；保存开关不改变结构。

| 字段 | Arrow 类型 | 可为 NULL | 含义、单位与有效条件 |
| --- | --- | --- | --- |
| `entity_instance_id` | `UInt64` | 否 | 独立事务/事件 ID；同一会话可有多个事务，跨模块或运行不能仅凭该值关联。 |
| `revision` | `UInt64` | 否 | 独立事件固定为 1。 |
| `observed_at` | `Int64` | 否 | 结果观察/交付参考时间，单位 ns；可能来自消息采集、期限水位或会话收尾的运行参考时间。不能替代本事件请求/响应/Hello 的采集时间，也不统一等于入库时间。 |
| `is_final` | `Boolean` | 否 | 独立事件固定为 true；须另看 outcome 判断证据。 |
| `session_id` | `UInt64` | 否 | 任务内唯一会话实例 ID；复用同一五元组的新连接使用新 ID；跨运行须结合 run_id。 |
| `observation_domain_id` | `UInt64` | 否 | 由 source_domains 解析的观测域 ID；不等同输入 source_id。 |
| `a_ip` | `IP` | 否 | 规范化端点 A 的地址；A/B 按地址网络序字节、同地址时按端口排序，不固定为客户端或服务端。IPv4 是无符号数值，IPv6 是网络序十六字节，物理类型以本实体声明为准。 |
| `b_ip` | `IP` | 否 | 规范化端点 B 的地址；A/B 按地址网络序字节、同地址时按端口排序，不固定为客户端或服务端。IPv4 是无符号数值，IPv6 是网络序十六字节，物理类型以本实体声明为准。 |
| `a_port` | `UInt16` | 否 | 规范化端点 A 的 TCP/UDP 端口。 |
| `b_port` | `UInt16` | 否 | 规范化端点 B 的 TCP/UDP 端口。 |
| `outcome` | `Utf8` | 否 | matched / request_only / response_only / incomplete；incomplete 保留已配对但消息边界未完成的双方事实；matched 不代表 HTTP 状态码成功。 |
| `informational_count` | `UInt32` | 否 | 事务关联中观察到的非终结 1xx 响应次数；101 作为终结响应，不计入此值。 |
| `informational_bytes` | `UInt64` | 否 | 已关联非终结 1xx 的 HTTP 消息字节合计，含头部定界；101 作为最终响应独立计算。 单位 byte。 |
| `primary_label_id` | `UInt32` | 是 | 稳定的会话 flow 主标签；请求分类不修改此值。未启用流标签时为空。 |
| `request_label_id` | `UInt32` | 是 | 本请求匹配的 http_request 标签 ID；已完整分类但未命中为 0，未启用/不完整/无请求为 NULL。 |
| `request_label_status` | `Utf8` | 否 | 请求分类状态：disabled 未启用，complete 已完整判断，incomplete 规则所需事实不确定，unavailable 无可用请求。 |
| `request_direction` | `UInt8` | 是 | 请求方向，0=A→B、1=B→A；response_only 时为 NULL。 |
| `response_direction` | `UInt8` | 是 | 响应方向，0=A→B、1=B→A；request_only 时为 NULL。 |
| `method` | `Utf8` | 是 | 请求方法，如 GET/POST；没有请求时为 NULL。 |
| `status_code` | `UInt16` | 是 | 终结 HTTP 响应状态码，包括 101 或 2xx～5xx；没有响应时为 NULL。 |
| `target_form` | `Utf8` | 是 | request-target 形式：origin、absolute、authority（CONNECT）、asterisk。 |
| `authority_source` | `Utf8` | 是 | 有效目标主机的来源：request_target 或 host_header；absolute/CONNECT 优先使用目标 authority。 |
| `request_port` | `UInt16` | 是 | 有效 authority 显式声明的端口；未声明时 NULL，不推断 80/443。 |
| `request_version` | `Utf8` | 是 | 请求 HTTP/1.0 或 HTTP/1.1。 |
| `response_version` | `Utf8` | 是 | 最终响应 HTTP/1.0 或 HTTP/1.1。 |
| `request_content_length` | `UInt64` | 是 | 请求声明的 Content-Length，独立于实际正文计量；没有声明时 NULL。 单位 byte。 |
| `response_content_length` | `UInt64` | 是 | 最终响应声明的 Content-Length，独立于实际正文计量；没有声明时 NULL。 单位 byte。 |
| `request_framing` | `Utf8` | 是 | 请求消息定界方式；no_body/content_length/chunked/close_delimited。 |
| `response_framing` | `Utf8` | 是 | 最终响应消息定界方式；close_delimited 仅实际 FIN 可证明完整。 |
| `request_headers_at_ns` | `Int64` | 是 | 完整请求头对应的采集时间，单位 ns；缺少请求或可靠时间时为 NULL。 |
| `response_headers_at_ns` | `Int64` | 是 | 完整终结响应头对应的采集时间，单位 ns；缺少响应或可靠时间时为 NULL。 |
| `latency_ns` | `Int64` | 是 | response_headers_at_ns - request_headers_at_ns，单位 ns；仅配对且时间可靠/非倒退时填写；不是正文传输时长。 |
| `incomplete_reason` | `Utf8` | 是 | matched 为 NULL；单边或已配对但消息不完整时记录期限、缺口、定界或会话结束原因。 |
| `uri` | `Utf8` | 是 | 第一个字面问号之前的原始 request-target；无 query。absolute-form 保留 scheme/authority/path，百分号不解码；超保存上限为 NULL、status=too_long。 |
| `uri_status` | `Utf8` | 否 | 字段状态：absent 缺失，complete 完整，not_saved 配置不保存，truncated 保存前缀，incomplete 扫描不完整，unavailable 无消息，too_long 精确值超限，ambiguous 重复字段，invalid authority 无效。 |
| `uri_length` | `UInt64` | 是 | 对应字段扫描的完整字节长度，去除头值首尾 OWS；query 不含问号。保存关闭/截断仍可知；缺失或显式空值为 0，无消息/不确定长度为 NULL。 单位 byte。 |
| `uri_query` | `Utf8` | 是 | 第一个字面问号后的原始参数，不含问号；save_uri_query=false 为 NULL，true 保存有界前缀；保持百分号、加号及参数顺序。 |
| `uri_query_status` | `Utf8` | 否 | 字段状态：absent 缺失，complete 完整，not_saved 配置不保存，truncated 保存前缀，incomplete 扫描不完整，unavailable 无消息，too_long 精确值超限，ambiguous 重复字段，invalid authority 无效。 |
| `uri_query_length` | `UInt64` | 是 | 对应字段扫描的完整字节长度，去除头值首尾 OWS；query 不含问号。保存关闭/截断仍可知；缺失或显式空值为 0，无消息/不确定长度为 NULL。 单位 byte。 |
| `host` | `Utf8` | 是 | 原始请求 Host 头值，去除首尾 OWS；保留大小写和显式端口。 |
| `host_status` | `Utf8` | 否 | 字段状态：absent 缺失，complete 完整，not_saved 配置不保存，truncated 保存前缀，incomplete 扫描不完整，unavailable 无消息，too_long 精确值超限，ambiguous 重复字段，invalid authority 无效。 |
| `host_length` | `UInt64` | 是 | 对应字段扫描的完整字节长度，去除头值首尾 OWS；query 不含问号。保存关闭/截断仍可知；缺失或显式空值为 0，无消息/不确定长度为 NULL。 单位 byte。 |
| `request_host` | `Utf8` | 是 | 从有效 authority 得到的小写主机；端口独立，IPv6 字面地址保留方括号。来源见 authority_source。 |
| `request_host_status` | `Utf8` | 否 | 字段状态：absent 缺失，complete 完整，not_saved 配置不保存，truncated 保存前缀，incomplete 扫描不完整，unavailable 无消息，too_long 精确值超限，ambiguous 重复字段，invalid authority 无效。 |
| `request_host_length` | `UInt64` | 是 | 对应字段扫描的完整字节长度，去除头值首尾 OWS；query 不含问号。保存关闭/截断仍可知；缺失或显式空值为 0，无消息/不确定长度为 NULL。 单位 byte。 |
| `user_agent` | `Utf8` | 是 | 原始请求 User-Agent，去除首尾 OWS，按 max_field_bytes 保存前缀；不做产品识别。 |
| `user_agent_status` | `Utf8` | 否 | 字段状态：absent 缺失，complete 完整，not_saved 配置不保存，truncated 保存前缀，incomplete 扫描不完整，unavailable 无消息，too_long 精确值超限，ambiguous 重复字段，invalid authority 无效。 |
| `user_agent_length` | `UInt64` | 是 | 对应字段扫描的完整字节长度，去除头值首尾 OWS；query 不含问号。保存关闭/截断仍可知；缺失或显式空值为 0，无消息/不确定长度为 NULL。 单位 byte。 |
| `referer` | `Utf8` | 是 | 原始请求 Referer，extra_headers=true 才保存有界前缀；此字段是独立头值。 |
| `referer_status` | `Utf8` | 否 | 字段状态：absent 缺失，complete 完整，not_saved 配置不保存，truncated 保存前缀，incomplete 扫描不完整，unavailable 无消息，too_long 精确值超限，ambiguous 重复字段，invalid authority 无效。 |
| `referer_length` | `UInt64` | 是 | 对应字段扫描的完整字节长度，去除头值首尾 OWS；query 不含问号。保存关闭/截断仍可知；缺失或显式空值为 0，无消息/不确定长度为 NULL。 单位 byte。 |
| `request_content_type` | `Utf8` | 是 | 原始请求 Content-Type；extra_headers=true 才保存。 |
| `request_content_type_status` | `Utf8` | 否 | 字段状态：absent 缺失，complete 完整，not_saved 配置不保存，truncated 保存前缀，incomplete 扫描不完整，unavailable 无消息，too_long 精确值超限，ambiguous 重复字段，invalid authority 无效。 |
| `request_content_type_length` | `UInt64` | 是 | 对应字段扫描的完整字节长度，去除头值首尾 OWS；query 不含问号。保存关闭/截断仍可知；缺失或显式空值为 0，无消息/不确定长度为 NULL。 单位 byte。 |
| `request_content_encoding` | `Utf8` | 是 | 原始请求 Content-Encoding；extra_headers=true 才保存，不据此解压正文。 |
| `request_content_encoding_status` | `Utf8` | 否 | 字段状态：absent 缺失，complete 完整，not_saved 配置不保存，truncated 保存前缀，incomplete 扫描不完整，unavailable 无消息，too_long 精确值超限，ambiguous 重复字段，invalid authority 无效。 |
| `request_content_encoding_length` | `UInt64` | 是 | 对应字段扫描的完整字节长度，去除头值首尾 OWS；query 不含问号。保存关闭/截断仍可知；缺失或显式空值为 0，无消息/不确定长度为 NULL。 单位 byte。 |
| `response_content_type` | `Utf8` | 是 | 原始最终响应 Content-Type；extra_headers=true 才保存。 |
| `response_content_type_status` | `Utf8` | 否 | 字段状态：absent 缺失，complete 完整，not_saved 配置不保存，truncated 保存前缀，incomplete 扫描不完整，unavailable 无消息，too_long 精确值超限，ambiguous 重复字段，invalid authority 无效。 |
| `response_content_type_length` | `UInt64` | 是 | 对应字段扫描的完整字节长度，去除头值首尾 OWS；query 不含问号。保存关闭/截断仍可知；缺失或显式空值为 0，无消息/不确定长度为 NULL。 单位 byte。 |
| `response_content_encoding` | `Utf8` | 是 | 原始最终响应 Content-Encoding；extra_headers=true 才保存，不据此解压正文。 |
| `response_content_encoding_status` | `Utf8` | 否 | 字段状态：absent 缺失，complete 完整，not_saved 配置不保存，truncated 保存前缀，incomplete 扫描不完整，unavailable 无消息，too_long 精确值超限，ambiguous 重复字段，invalid authority 无效。 |
| `response_content_encoding_length` | `UInt64` | 是 | 对应字段扫描的完整字节长度，去除头值首尾 OWS；query 不含问号。保存关闭/截断仍可知；缺失或显式空值为 0，无消息/不确定长度为 NULL。 单位 byte。 |
| `server` | `Utf8` | 是 | 原始最终响应 Server；extra_headers=true 才保存。 |
| `server_status` | `Utf8` | 否 | 字段状态：absent 缺失，complete 完整，not_saved 配置不保存，truncated 保存前缀，incomplete 扫描不完整，unavailable 无消息，too_long 精确值超限，ambiguous 重复字段，invalid authority 无效。 |
| `server_length` | `UInt64` | 是 | 对应字段扫描的完整字节长度，去除头值首尾 OWS；query 不含问号。保存关闭/截断仍可知；缺失或显式空值为 0，无消息/不确定长度为 NULL。 单位 byte。 |
| `request_header_bytes` | `UInt64` | 是 | 请求起始行、头字段和结尾 CRLF 的实测字节数。 单位 byte。 |
| `request_body_bytes` | `UInt64` | 是 | 请求已观察正文数据字节；去 chunk 定界，不解压 Content-Encoding，不保存正文内容。 单位 byte。 |
| `request_message_bytes` | `UInt64` | 是 | 请求已观察 HTTP 消息字节，包括起始行、头、正文、chunk 定界和 trailer；不含 TCP/IP 头或重传。 单位 byte。 |
| `request_complete` | `Boolean` | 是 | 请求是否达到支持范围内的完整消息边界；close-delimited 仅 FIN 完整。 |
| `request_times_known` | `Boolean` | 是 | 请求所有已接受流字节是否有采集时间；false 时采集时间和派生时差均为 NULL。 |
| `request_start_at_ns` | `Int64` | 是 | 请求已接受字节采集时间的最小值；时间全部可靠时填写。 单位 ns。 |
| `request_last_at_ns` | `Int64` | 是 | 请求已接受字节采集时间的最大值；时间全部可靠时填写，不表示已完成。 单位 ns。 |
| `request_end_at_ns` | `Int64` | 是 | 请求完整消息边界对应的采集跨度终点；消息完整且时间全部可靠时填写。 单位 ns。 |
| `request_duration_ns` | `Int64` | 是 | 请求end_at_ns - start_at_ns；消息完整且采集时间可靠、差值可表示时填写。 单位 ns。 |
| `response_header_bytes` | `UInt64` | 是 | 最终响应起始行、头字段和结尾 CRLF 的实测字节数。 单位 byte。 |
| `response_body_bytes` | `UInt64` | 是 | 最终响应已观察正文数据字节；去 chunk 定界，不解压 Content-Encoding，不保存正文内容。 单位 byte。 |
| `response_message_bytes` | `UInt64` | 是 | 最终响应已观察 HTTP 消息字节，包括起始行、头、正文、chunk 定界和 trailer；不含 TCP/IP 头或重传。 单位 byte。 |
| `response_complete` | `Boolean` | 是 | 最终响应是否达到支持范围内的完整消息边界；close-delimited 仅 FIN 完整。 |
| `response_times_known` | `Boolean` | 是 | 最终响应所有已接受流字节是否有采集时间；false 时采集时间和派生时差均为 NULL。 |
| `response_start_at_ns` | `Int64` | 是 | 最终响应已接受字节采集时间的最小值；时间全部可靠时填写。 单位 ns。 |
| `response_last_at_ns` | `Int64` | 是 | 最终响应已接受字节采集时间的最大值；时间全部可靠时填写，不表示已完成。 单位 ns。 |
| `response_end_at_ns` | `Int64` | 是 | 最终响应完整消息边界对应的采集跨度终点；消息完整且时间全部可靠时填写。 单位 ns。 |
| `response_duration_ns` | `Int64` | 是 | 最终响应end_at_ns - start_at_ns；消息完整且采集时间可靠、差值可表示时填写。 单位 ns。 |
| `transaction_duration_ns` | `Int64` | 是 | 响应消息完成时间减请求消息开始时间；两条消息完整且采集时间可靠、非倒退时填写，描述捕获点跨度。 单位 ns。 |
| `response_wait_ns` | `Int64` | 是 | 响应消息开始时间减请求消息完成时间；请求完整且两边采集时间可靠、差值非负时填写。 单位 ns。 |

文本状态为 absent（已确定不存在）、complete（完整，含空串）、not_saved（关闭保存）、truncated（保存前缀）、
incomplete（未扫描完整）、unavailable（无对应消息）、too_long（无法保留精确值）、ambiguous（重复选定头）、invalid（无效值）。
URI 超限不保存值；其他已选文本可保存前缀。无法确定的长度为 NULL；request_host 无法从截断 authority 得出时长度也为 NULL。
请求标签状态 disabled/complete/incomplete/unavailable 与数值分列；只有 complete 且未命中才用 0。

`incomplete_reason` 取值为 no_pending_request、response_not_observed_by_deadline、pipeline_alignment_lost、
request_path_gap、response_path_gap、capture_truncation、framing_unsupported、header_limit_exceeded、
malformed_response、response_stream_end、session_end；matched 时为 NULL。matched 不代表 HTTP 状态码成功。
完整字段的保存/匹配及采集时间口径见[HTTP/1 请求特征与性能](#http1-请求特征与性能)。

### tls 分析字段

实体：`tls_handshake_ipv4` / `tls_handshake_ipv6`，每族 52 列。

| 字段 | Arrow 类型 | 可为 NULL | 含义、单位与有效条件 |
| --- | --- | --- | --- |
| `entity_instance_id` | `UInt64` | 否 | 身份：当前实现直接使用 session_id；每个基础会话最多一条候选握手终态，仍按独立事件实体保存。 |
| `revision` | `UInt64` | 否 | 版本：独立事件固定为 1。 |
| `observed_at` | `Int64` | 否 | 时间：本条结果的观察/交付参考时间，单位 ns；来源见字典开头的时间口径，不能代替报文时间或统计周期。 |
| `is_final` | `Boolean` | 否 | 生命周期：独立事件固定为 true；须另看 outcome 判断证据。 |
| `session_id` | `UInt64` | 否 | 身份：任务内唯一会话实例 ID；复用同一五元组的新连接使用新 ID；跨运行须结合 run_id。 |
| `observation_domain_id` | `UInt64` | 否 | 维度：由 source_domains 解析的观测域 ID；不等同输入 source_id。 |
| `a_ip` | `IP` | 否 | 维度：规范化端点 A 的 IP；不是固定的客户端地址。 |
| `b_ip` | `IP` | 否 | 维度：规范化端点 B 的 IP；不是固定的服务端地址。 |
| `a_port` | `UInt16` | 否 | 维度：规范化端点 A 的 TCP/UDP 端口。 |
| `b_port` | `UInt16` | 否 | 维度：规范化端点 B 的 TCP/UDP 端口。 |
| `outcome` | `Utf8` | 否 | 状态：server_hello_observed / fatal_alert_observed / incomplete；不输出完整 TLS 握手成功结论。 |
| `hello_retry_count` | `UInt8` | 否 | 指标：HelloRetryRequest 次数，0 或 1；不是 TCP 重传次数。 |
| `incomplete_reason` | `Utf8` | 是 | 状态：观察停止或不完整原因；看见 ServerHello 后仍可非空，fatal_alert_observed 时为 NULL。 |
| `client_direction` | `UInt8` | 否 | 维度：ClientHello 方向，0=A→B、1=B→A；候选建立后必填。 |
| `client_hello_at_ns` | `Int64` | 是 | 时间：第一次完整 ClientHello 的采集时间，单位 ns；候选尚不完整或缺少可靠时间为 NULL。 |
| `server_hello_at_ns` | `Int64` | 是 | 时间：最终完整 ServerHello 的采集时间，单位 ns；缺少该消息或可靠时间为 NULL。 |
| `server_hello_latency_ns` | `Int64` | 是 | 派生指标：最终 ServerHello 与第一次完整 ClientHello 的观察时差，单位 ns；包含 HelloRetryRequest 往返，不是完整握手时间。 |
| `client_sni` | `Utf8` | 是 | 维度：首次完整 ClientHello 中可见的外层 SNI；无 SNI/未完整解析为 NULL，不推断 ECH 内部名称。 |
| `client_alpn_protocols` | `Utf8` | 是 | 维度：首次 ClientHello 的 ALPN 列表，保存为 JSON 字符串数组文本，如 ["h2","http/1.1"]；无列表为 NULL。 |
| `client_offered_tls13` | `Boolean` | 是 | 维度：首次完整 ClientHello 的 supported_versions 是否包含 0x0304；未完整解析为 NULL，完整但未包含为 false。 |
| `selected_version` | `UInt16` | 是 | 维度：最终 ServerHello 选定版本，TLS1.2=0x0303、TLS1.3=0x0304；缺少 ServerHello 为 NULL。 |
| `cipher_suite` | `UInt16` | 是 | 维度：最终 ServerHello 的密码套件编号；缺少该消息为 NULL。 |
| `selected_alpn` | `Utf8` | 是 | 维度：TLS1.2 明文 ServerHello 中可见的选定 ALPN；当前编码是含引号的单个 JSON 字符串文本，如 "h2"；TLS1.3 为 NULL。 |
| `alert_level` | `UInt8` | 是 | 维度：仅实际观察到明文 fatal alert 时为 2；其他结果为 NULL。 |
| `alert_description` | `UInt8` | 是 | 维度：实际观察到的明文 fatal alert 描述码；其他结果为 NULL。 |
| `primary_label_id` | `UInt32` | 否 | 基础会话首次候选 ClientHello 对应的固定流主标签；不是 TLS 请求级标签。 |
| `client_hello_version` | `UInt16` | 是 | 首次完整 ClientHello 的 legacy_version，JA3 原始十进制版本；TLS 1.3 通常仍为 771。 |
| `server_hello_version` | `UInt16` | 是 | 最终完整 ServerHello 的 legacy_version，JA3S 原始版本；不是协商版本 selected_version。 |
| `ja3` | `Utf8` | 是 | 首次完整 ClientHello 的完整规范文本之小写 MD5（32 位十六进制）；过滤 GREASE，保留原顺序，不表示安全性或身份认证。 |
| `ja3_status` | `Utf8` | 否 | 摘要提取状态；仅完整且合法的 Hello 产生摘要，部分或畸形输入无摘要。 |
| `ja3_text` | `Utf8` | 是 | 完整规范文本，可独立配置保存；超过上限整个值为 NULL，摘要仍对完整文本计算。 |
| `ja3_text_status` | `Utf8` | 否 | 规范文本保存状态；not_saved 为未启用，unavailable 为无完整合法摘要，too_long 为完整文本超限，complete 为已保存完整文本。 |
| `ja3_text_length` | `UInt32` | 是 | 完整规范文本字节数；成功计算摘要时提供，即使关闭文本保存或文本超限；不是已保存长度。 |
| `ja3s` | `Utf8` | 是 | 最终非 HRR ServerHello 的完整规范文本之小写 MD5（32 位十六进制）；不表示握手完成或安全性。 |
| `ja3s_status` | `Utf8` | 否 | 摘要提取状态；仅完整且合法的 Hello 产生摘要，部分或畸形输入无摘要。 |
| `ja3s_text` | `Utf8` | 是 | 完整规范文本，可独立配置保存；超过上限整个值为 NULL，摘要仍对完整文本计算。 |
| `ja3s_text_status` | `Utf8` | 否 | 规范文本保存状态；not_saved 为未启用，unavailable 为无完整合法摘要，too_long 为完整文本超限，complete 为已保存完整文本。 |
| `ja3s_text_length` | `UInt32` | 是 | 完整规范文本字节数；成功计算摘要时提供，即使关闭文本保存或文本超限；不是已保存长度。 |
| `server_certificate_status` | `Utf8` | 否 | 仅解析最终 ServerHello 后、首个 CCS 前的首个 TLS 1.2 服务端可见 Certificate；TLS 1.3 为 encrypted；完整事实不表示信任或链验证。 |
| `server_certificate_reason` | `Utf8` | 是 | 失败细分原因；message_limit/leaf_limit/count_limit/invalid_list/invalid_leaf/unsupported_certificate_type；其他状态为 NULL。 |
| `server_certificate_message_bytes` | `UInt32` | 是 | 声明的 Certificate 消息体字节数（包含三字节列表长度，不含四字节握手头）；未读到消息头为 NULL。 |
| `server_certificate_count` | `UInt16` | 是 | 完整列表中的证书数量，仅 complete 时存在；仅解码首个叶证书，其余项目只验证长度。 |
| `server_certificate_at_ns` | `Int64` | 是 | 完整 Certificate 消息末尾的可靠采集时间，UTC Unix 纳秒；非 complete 或采集时间不可靠为 NULL。 |
| `server_leaf_der_bytes` | `UInt32` | 是 | 列表首项声明的 DER 字节数，长度可观察时存在；不表示解析已成功。 |
| `server_leaf_sha256` | `Utf8` | 是 | 完整 Certificate 中原始叶证书 DER 的小写 SHA-256（64 位十六进制）；非 complete 为 NULL；不是证书信任判断。 |
| `server_leaf_subject` | `Utf8` | 是 | 完整 Certificate 叶证书 subject，OpenSSL RFC2253 格式；超限整个值为 NULL，不保存前缀。 |
| `server_leaf_subject_status` | `Utf8` | 否 | 叶证书名称状态；unavailable 为无完整证书，too_long 为名称超限且整个值为 NULL，complete 包括合法空名称。 |
| `server_leaf_issuer` | `Utf8` | 是 | 完整 Certificate 叶证书 issuer，OpenSSL RFC2253 格式；超限整个值为 NULL，不保存前缀。 |
| `server_leaf_issuer_status` | `Utf8` | 否 | 叶证书名称状态；unavailable 为无完整证书，too_long 为名称超限且整个值为 NULL，complete 包括合法空名称。 |
| `server_leaf_not_before_unix_s` | `Int64` | 是 | 叶证书 notBefore，UTC Unix 秒 Int64，支持 9999 年；日期无效或倒置时两日期均为 NULL；不验证信任。 |
| `server_leaf_not_after_unix_s` | `Int64` | 是 | 叶证书 notAfter，UTC Unix 秒 Int64，支持 9999 年；日期无效或倒置时两日期均为 NULL；到期查询需显式提供调查时间。 |
| `server_leaf_validity_status` | `Utf8` | 否 | 日期状态：unavailable 为无完整证书，invalid 为任一日期无效或倒置（两者均 NULL），complete 为两日期可用；不表示证书受信任。 |

TLS 只分析 TCP 上可见的初始 TLS1.2/1.3 候选。server_hello_observed 证明看见最终 ServerHello，
fatal_alert_observed 证明实际看见明文 fatal alert；两者都不代表完成证书/Finished 验证。
client_alpn_protocols 和 selected_alpn 是 Utf8 中的 JSON 文本，后者当前包含 JSON 字符串引号。
摘要、状态与可见叶证书事实见上表；不入库原始证书、JA4、完整 offered_versions/密码套件列表或应用数据。

`incomplete_reason` 取值为 encrypted_after_server_hello、encrypted_after_change_cipher_spec、
deadline_after_server_hello、session_end_after_server_hello、client_hello_incomplete、
server_hello_not_observed_by_deadline、hello_retry_request_unfinished、client_path_gap、server_path_gap、
capture_truncation、malformed_record、malformed_hello、hello_limit_exceeded、unsupported_version、
unsupported_framing、server_stream_end、session_end。fatal_alert_observed 时为 NULL；已见 ServerHello 的
结果仍用该列表达观察边界。

### dns 分析字段

实体：`dns_transaction_ipv4` / `dns_transaction_ipv6`，每族 25 列。

| 字段 | Arrow 类型 | 可为 NULL | 含义、单位与有效条件 |
| --- | --- | --- | --- |
| `entity_instance_id` | `UInt64` | 否 | 身份：独立事务/事件 ID；同一会话可有多个事务，跨模块或运行不能仅凭该值关联。 |
| `revision` | `UInt64` | 否 | 版本：独立事件固定为 1。 |
| `observed_at` | `Int64` | 否 | 时间：本条结果的观察/交付参考时间，单位 ns；来源见字典开头的时间口径，不能代替报文时间或统计周期。 |
| `is_final` | `Boolean` | 否 | 生命周期：独立事件固定为 true；须另看 outcome 判断证据。 |
| `session_id` | `UInt64` | 否 | 身份：任务内唯一会话实例 ID；复用同一五元组的新连接使用新 ID；跨运行须结合 run_id。 |
| `observation_domain_id` | `UInt64` | 否 | 维度：由 source_domains 解析的观测域 ID；不等同输入 source_id。 |
| `transport_protocol` | `UInt8` | 否 | 维度：IP 传输协议号，TCP=6、UDP=17；区别于 NPI 应用协议 ID。 |
| `a_ip` | `IP` | 否 | 维度：规范化端点 A 的 IP；不是固定的客户端地址。 |
| `b_ip` | `IP` | 否 | 维度：规范化端点 B 的 IP；不是固定的服务端地址。 |
| `a_port` | `UInt16` | 否 | 维度：规范化端点 A 的 TCP/UDP 端口。 |
| `b_port` | `UInt16` | 否 | 维度：规范化端点 B 的 TCP/UDP 端口。 |
| `dns_id` | `UInt16` | 否 | 维度：DNS 消息的 16 位 ID；可重复，不能代替 entity_instance_id。 |
| `outcome` | `Utf8` | 否 | 状态：matched / query_only / response_only / truncated_response / unsupported_message。 |
| `query_retries` | `UInt32` | 否 | 指标：待关联期间相同问题键的重复查询次数，不含第一次；不是 TCP 重传次数。 |
| `query_direction` | `UInt8` | 是 | 维度：查询方向，0=A→B、1=B→A；只观察到响应时为 NULL。 |
| `response_direction` | `UInt8` | 是 | 维度：响应方向，0=A→B、1=B→A；只观察到查询时为 NULL。 |
| `qname` | `Utf8` | 是 | 维度：单问题 QNAME 展示文本；特殊字节转义，根域为点号；内部关联键另做 ASCII 大小写折叠。 |
| `qtype` | `UInt16` | 是 | 维度：DNS 问题类型编号，如 A=1、AAAA=28；未提供可解析问题时为 NULL。 |
| `qclass` | `UInt16` | 是 | 维度：DNS 问题 class 编号，如 IN=1；未提供可解析问题时为 NULL。 |
| `query_at_ns` | `Int64` | 是 | 时间：首次查询完整消息的采集时间，单位 ns；UDP 使用报文时间，TCP 使用消息完成时间；缺少可靠时间为 NULL。 |
| `response_at_ns` | `Int64` | 是 | 时间：响应完整消息的采集时间，单位 ns；缺少响应或可靠时间为 NULL。 |
| `latency_ns` | `Int64` | 是 | 派生指标：response_at_ns - query_at_ns，单位 ns；需关联成功且时间可靠、非倒退。 |
| `response_rcode` | `UInt16` | 是 | 维度：可解析响应的 RCODE，包含 EDNS 扩展码；0=NOERROR，3=NXDOMAIN；查询单边结果为 NULL。 |
| `response_tc` | `Boolean` | 是 | 状态：DNS 响应 TC 位；不是采集截断标志。 |
| `incomplete_reason` | `Utf8` | 是 | 状态：matched 为 NULL；单边、TC 或不支持消息填写具体原因，见下方。 |

DNS 事务关联键包含会话、方向、dns_id、opcode、大小写折叠的 wire QNAME、qtype 和 qclass；
内部键及原始 wire QNAME 不直接入库。仅支持当前单问题普通查询范围，不输出 answer IP、TTL、
answer/authority/additional 数量或完整资源记录。matched 仅表示匹配到响应，RCODE 可为非零。
truncated_response 表示配对响应 TC=1，仍可有 latency；采集截断则是 capture_truncation。

`incomplete_reason` 当前包括 response_not_observed_by_deadline、response_path_gap、capture_truncation、
malformed_response、session_end、no_pending_query、dns_tc_set、unsupported_opcode_or_transfer；matched 时为 NULL。

### icmp 分析字段

实体：`icmp_event_ipv4` / `icmp_event_ipv6`，每族 27 列。

| 字段 | Arrow 类型 | 可为 NULL | 含义、单位与有效条件 |
| --- | --- | --- | --- |
| `entity_instance_id` | `UInt64` | 否 | 身份：任务内独立控制事件 ID；不依赖 TCP/UDP 会话，跨模块或运行不能仅凭该值关联。 |
| `revision` | `UInt64` | 否 | 版本：独立事件固定为 1。 |
| `observed_at` | `Int64` | 否 | 时间：本条结果的观察/交付参考时间，单位 ns；来源见字典开头的时间口径，不能代替报文时间或统计周期。 |
| `is_final` | `Boolean` | 否 | 生命周期：独立事件固定为 true；须另看 outcome 判断证据。 |
| `observation_domain_id` | `UInt64` | 否 | 维度：由 source_domains 解析的观测域 ID；不等同输入 source_id。 |
| `src_ip` | `IP` | 否 | 维度：Echo 配对/请求单边为请求源，响应单边为响应源，错误事件为外层报文源；不使用 A/B 规范化。 |
| `dst_ip` | `IP` | 否 | 维度：对应事件的目的地址；Echo 配对为请求目的，响应单边/错误事件为当时外层报文目的。 |
| `outcome` | `Utf8` | 否 | 状态：echo_matched / echo_request_only / echo_reply_only / icmp_error。 |
| `icmp_type` | `UInt8` | 否 | 维度：ICMP/ICMPv6 type；Echo 配对结果使用请求 type=8/128，响应单边使用响应 type=0/129。 |
| `icmp_code` | `UInt8` | 否 | 维度：ICMP/ICMPv6 code；结合 IP 族和 type 解释；Echo 为 0。 |
| `outer_truncated` | `Boolean` | 否 | 状态：外层 ICMP body 是否采集不完整；与引用报文是否能解析分别判断。 |
| `incomplete_reason` | `Utf8` | 是 | 状态：Echo 单边结果填写截断/缺少请求/期限/EOF 原因；echo_matched 和 icmp_error 为 NULL。 |
| `echo_id` | `UInt16` | 是 | 维度：Echo identifier；非 Echo 错误事件为 NULL。 |
| `echo_sequence` | `UInt16` | 是 | 维度：Echo sequence；非 Echo 错误事件为 NULL。 |
| `echo_retries` | `UInt32` | 是 | 指标：匹配键相同的重复请求次数，不含第一次；匹配/请求单边可填写，响应单边及错误事件为 NULL。 |
| `request_at_ns` | `Int64` | 是 | 时间：第一次 Echo 请求的采集时间，单位 ns；响应单边或错误事件为 NULL。 |
| `reply_at_ns` | `Int64` | 是 | 时间：Echo 回复的采集时间，单位 ns；请求单边或错误事件为 NULL。 |
| `latency_ns` | `Int64` | 是 | 派生指标：reply_at_ns - request_at_ns，单位 ns；仅配对且时间差可用时填写。 |
| `quote_status` | `Utf8` | 是 | 状态：错误报文的引用解析程度 unavailable / invalid / ip_only / tuple；Echo 为 NULL。 |
| `quoted_ip_family` | `UInt8` | 是 | 维度：可解析引用报文的 IP 族，4 或 6；当前只接受与外层相同族的引用，无法解析为 NULL。 |
| `quoted_protocol` | `UInt8` | 是 | 维度：引用报文 IP 头中的协议号；仅有可解析 IP 头即可填写，不要求找到会话。 |
| `quoted_src_ip` | `IP` | 是 | 维度：引用原始报文的源 IP；不是错误报文自身的源 IP；没有可解析引用 IP 头为 NULL。 |
| `quoted_dst_ip` | `IP` | 是 | 维度：引用原始报文的目的 IP；没有可解析引用 IP 头为 NULL。 |
| `quoted_src_port` | `UInt16` | 是 | 维度：引用 TCP/UDP 报文的源端口；引用字节及头部条件满足时填写。 |
| `quoted_dst_port` | `UInt16` | 是 | 维度：引用 TCP/UDP 报文的目的端口；与源端口成对填写。 |
| `active_quoted_session_id` | `UInt64` | 是 | 关联：当前同 namespace/观测域/IP 族中仍活动的被引用 TCP/UDP 会话 ID；可为 NULL，不创建或延长会话。 |
| `next_hop_mtu` | `UInt32` | 是 | 指标：IPv4 type=3/code=4 或 ICMPv6 type=2 中的 MTU，单位 byte；其他事件为 NULL。 |

ICMP 不强制建立 TCP/UDP 会话，也没有 session_id、端口、主标签或 NPI 字段；可选关联仅由
active_quoted_session_id 表达。Echo 配对按观测域、请求 src/dst、echo_id、echo_sequence 关联。
当前错误类型范围为 IPv4 type=3/11/12、ICMPv6 type=1～4；不为全部 ICMP type 输出分析事件。
引用 IPv6 头后的扩展头没有在此路径展开，quoted_protocol 是可见 IP 头字段，端口解析受该限制。

`incomplete_reason` 当前取值为 capture_truncation、no_pending_request、response_not_observed_by_deadline、
task_eof；配对/错误事件为 NULL。quote_status=tuple 只表示引用五元组可解析，不保证当前活动会话存在。

### 存储附加字段与类型映射

每个实体使用物理表 `npm_<entity>_data`，例如 `npm_basic_ipv4_data`；物理表保存全部分析列
和下列前两项系统列，公开查询关系再通过运行目录补充 run_status。

| 字段 | 所在位置 | 含义 |
| --- | --- | --- |
| `__npm_run_id` | 物理表、公开关系；字符串，必填 | 单次运行 ID，隔离同 task_id 的重复运行 |
| `__npm_task_id` | 物理表、公开关系；字符串，必填 | 调度任务 ID |
| `__npm_run_status` | 公开关系；字符串 | 从 npm_result_runs.status 关联得到，非每个分析行物理复制 |

SQLite/PostgreSQL 的 run/task 系统列为 TEXT，MySQL 为 VARCHAR(128)，ClickHouse 为 String。
物理行的逻辑键是 `(run_id, entity identity, revision)`；实体身份为 Basic/Session 的 session_id 或
协议事件的 entity_instance_id。SQLite/MySQL/PostgreSQL 用主键约束，ClickHouse MergeTree 用对应排序键。
公开关系名为 `npm_<entity>_history`、`npm_<entity>_latest`、`npm_<entity>_final`，
三者读取同一物理结果；latest 取每次运行内各实例最大 revision，final 取 is_final=true。

| 分析 Arrow 类型 | SQLite | MySQL | PostgreSQL | ClickHouse |
| --- | --- | --- | --- | --- |
| UInt8 | INTEGER | TINYINT UNSIGNED | SMALLINT | UInt8 |
| UInt16 | INTEGER | SMALLINT UNSIGNED | INTEGER | UInt16 |
| UInt32（含 IPv4 地址） | INTEGER | INT UNSIGNED | BIGINT | UInt32 |
| UInt64 | TEXT（十进制无损保存） | BIGINT UNSIGNED | NUMERIC(20,0) | UInt64 |
| Int64（时间/时差） | INTEGER | BIGINT | BIGINT | Int64 |
| Float64（速率） | REAL | DOUBLE | DOUBLE PRECISION | Float64 |
| Boolean | INTEGER（0/1） | TINYINT(1) | BOOLEAN | Bool |
| Utf8（名称/状态/JSON 文本） | TEXT | TEXT | TEXT | String |
| FixedSizeBinary(16)（IPv6 地址） | BLOB | BINARY(16) | BYTEA | FixedString(16) |

ClickHouse 可空列使用 Nullable(T)；其他数据库按分析 Schema 设置 NULL/NOT NULL。
IPv4 地址按 UInt32 存储，IPv6 为原始 16 字节；不能根据 Web 展示文本推断物理类型。
SQLite 的 UInt64 列为 TEXT，在直接 SQL 中作求和或数值比较时要考虑文本及完整无符号范围，
不能一律 CAST AS INTEGER 而宣称对所有 UInt64 值无损。

另外有三类管理数据，与报文分析列分开保存：

| 管理表 | 完整字段集合 | 用途 |
| --- | --- | --- |
| npm_result_runs | run_id、task_id、input_namespace、status、started_at_ns、completed_at_ns、expires_at_ns、error_code、error_stage、error_message、metadata_status、purge_cursor | 运行身份、状态、错误、保留与回收进度 |
| npm_result_entities | entity_id、schema_version、module_id、revision_semantics、identity_column、revision_column、observed_at_column、is_final_column、schema_canonical、schema_fingerprint、data_table、history_relation、latest_relation、final_relation | Schema 契约与实体/表/关系映射 |
| npm_result_progress | run_id、entity_id、relation_name、epoch、position、period_ns、closed_before_ns | 已提交 Basic 周期结果的发布进度，供持续查询/基线消费使用 |

input_namespace 保存于运行目录而非每个分析行；实体 ID、Schema 版本和 IP 族主要由表名、实体目录及
Schema metadata 表达，当前分析结果没有统一 ip_family 列，ICMP 的 quoted_ip_family 是引用报文信息。
SQL 响应中的 rows_written、entities 等汇总值也不是报文分析列；labeling/shared TCP stream 是共享能力，
没有第七张独立指标 Schema。

### 字段选择时需要保留的区别

| 当前字段关系 | 对查询和后续字段选择的意义 |
| --- | --- |
| Basic 与 Session 有 22 个同名同类型字段 | 包含身份、端点、流量、NPI、标签和生命周期；两者时间/版本口径不同，不应按 revision 直接等值关联 |
| Basic 有 wire_bytes_total、interval_wire_bytes_total | 可从两方向相加得到，是显式存储的派生指标 |
| Session 有 duration_ns 和 6 个 bps 字段 | 可从时间及字节量计算，但需保留 rate_status、序列有效性与 NULL 语义 |
| DNS/HTTP1/ICMP 的 latency_ns、TLS 的 server_hello_latency_ns | 以不同消息边界计算，不能无条件统一成“完整事务耗时” |
| 协议事件的 revision=1、is_final=true | 业务上是常量，统一 history/latest/final 和实体契约仍使用这两列 |
| HTTP1/TLS 不存 transport_protocol | 模块限定 TCP；Basic/Session/DNS 同时支持 TCP/UDP，需显式区分 |
| NPI protocol_id/sub_id 和 protocol 名称 | 编号与名称有关联，名称取决于词典；不能仅看重复而忽略查询解释需要 |
| outcome/status/reason 为 Utf8 | 是枚举含义的字符串；存储类型压缩应同时定义枚举值和查询展示契约 |
| HTTP1 直接保存 flow/request 标签，TLS 保存 flow 主标签 | DNS 的 flow 标签需关联同 run、同族的 Basic/Session；TLS 无请求级标签 |
| ICMP 的 quoted_ip_family 只接受同族引用 | 族值与实体有关联，但 NULL 仍表达引用信息不可得 |
| observed_at 跨路径的时间来源不同 | 不能拿该列替代所有模块的采集时间；指标比较应选各自明确的消息/周期时间列 |

字段契约入口为[分族结果 Schema](../src/operators/npm_basic/npm_family_result_contract.cpp)，
具体填值及有效性由[Basic 编码](../src/operators/npm_basic/output/npm_basic_result_encoder.cpp)、
[Session 编码](../src/operators/npm_basic/output/npm_session_result_encoder.cpp)和
[dns](../src/operators/npm_basic/modules/dns/npm_dns_result_encoder.cpp)、
[http1](../src/operators/npm_basic/modules/http1/npm_http1_result_encoder.cpp)、
[tls](../src/operators/npm_basic/modules/tls/npm_tls_result_encoder.cpp)、
[icmp](../src/operators/npm_basic/modules/icmp/npm_icmp_result_encoder.cpp)编码路径确定；
物理类型及系统列见[数据库消费者](../src/operators/npm_basic/npm_basic_result_consumer.cpp)。

## 协议解析与共享 TCP 流的边界

扩展模块通过 NPI 的 `IProtocolPipelinePool` 独占租用协议解析管线，使用后调用 `Release` 归还；
租约有效期间才能使用该管线，容量耗尽时明确失败。接口与租约约束见 [协议管线接口](../src/plugins/npi/iprotocol.h)。
采集进度由 `SingleInputCaptureProgressTracker` 核验单输入事实，`MultiInputCaptureProgressTracker` 汇总多输入的安全共同进度；
任一输入存在积压、时间回退或缺少安全进度时暂停共同进度推进。两者承担不同职责，详见 [采集进度](../src/framework/core/capture_progress_tracker.h)。

DNS、HTTP/1、TLS 可复用任务内部的共享有界 TCP 字节流；没有独立的 tcp_stream feature 或结果表。
共享流仅为命中合法订阅的标签创建状态，同一方向的 payload 保存一份，各消费者独立推进。
Data 分块不表示应用消息边界；重传/重叠采用首次捕获可见字节，缺失范围以 Gap 表达。
Gap 可能由捕获截断产生，不能直接解释为网络丢包；End 结束捕获视图，也不保证应用消息完整。

| `parameters.core.tcp_stream` 字段 | 默认值 | 范围与用途 |
| --- | ---: | --- |
| `max_buffered_bytes_per_direction` | 1048576 | 65536～67108864 bytes，限制单方向共享缓存及逻辑计费状态 |
| `gap_timeout_ns` | 1000000000 | 0～60000000000 ns，按 capture watermark 等待缺口 |

缺口在 capture watermark 到达期限或会话终结时确认，不按墙钟超时确认；设为 0 仍需水位到达缺口的证明时间。
慢消费者、预算或分配失败会使任务明确失败，已发布字节和 Gap 不被晚到包改写。
HTTP/1 与 TLS 的分析能力受当前捕获视图约束；TLS 不解密应用数据，无法恢复加密隧道内部流量。
正常终结先排空流与模块再完成结果；失败/取消走中止路径，不伪造正常 EOF。
扩展协议模块的接口和借用生命周期见 [共享 TCP 流契约](../tasks/archive/feat-npm-shared-tcp-stream.md)。

## 性能说明

测量需同时注明负载、输出字段和计时范围；下列不同日期的样本不能直接横向比较。

### HTTP/1 流式提取与固定输出（2026-12-08）

本机样本：i9-13900H、WSL2 Linux 6.18.58.1 x86_64、GCC 13.3、Arrow 22.0.0，统一 `-O3 -DNDEBUG`、
固定 CPU 2，预热后独立进程测量三次取中位数。输入按 1024 字节分片；短/4 KiB 工况每次 5000 请求，48 KiB 工况
1000 请求。下表无请求规则、当前 query 保存关闭，UA 默认保存前缀；基线为修改前 `ee56803f` 源码的 22 列结果，
当前为 86 列。每次包含 `q=`/尾部标记、UA 尾部标记和固定头，表内负载长度仅为填充部分。

| query / UA 填充字节 | 基线解析 μs/请求 | 当前解析 μs/请求 | 基线流→事务→Arrow μs/请求 | 当前流→事务→Arrow μs/请求 |
| --- | ---: | ---: | ---: | ---: |
| 32 / 64 | 1.38 | 0.99 | 18.08 | 21.22 |
| 4096 / 1024 | 35.50 | 9.20 | 57.61 | 29.28 |
| 48000 / 1024 | 369.35 | 70.94 | 369.02 | 90.63 |
| 32 / 48000 | 326.10 | 76.63 | 332.75 | 100.59 |

短请求输出增加约四倍列数，完整链路约 18.08→21.22 μs；48 KiB query 约 369.02→90.63 μs。
单事务 Arrow 数据分配为 1 次，短请求 C++ `new/new[]` 调用约 276 次（基线约 280 次）；列元数据仍有固定成本。
关闭保存时参数保留为 0 字节；开启默认限额时，48,011 字节参数只保存 4096 字节，其他规则仍可匹配尾部。
4 KiB 与 48 KiB query 的关闭保存工况均保留 1070 字节请求文本，HTTP 账面预算峰值同为 534,452 字节；
开启保存的对应峰值同为 575,412 字节。所有工况终止后预算与 Arrow pool 占用归零。

48 KiB query 的完整链路在保存开启时约 96.68 μs；加入 64 条 query/UA contains 请求规则后，
保存关闭/开启分别约 134.50/138.32 μs。48 KiB UA 默认保存 4096 字节前缀；关闭 query 保存、无规则时完整链路约
100.59 μs，启用 64 规则约 142.90 μs。匹配内核不在 Append 中分配堆内存；规则编译不计入上述处理时间。

当前基准可独立复建，无数据库或 DPDK EAL 启动依赖：

```bash
cmake -B build src
cmake --build build --target benchmark_npm_http1 -j4
build/output/benchmark_npm_http1
```

程序输出 32 组 JSON，覆盖四种负载、保存开关、0/64 请求规则和两个计时阶段，包含扫描/保存字节、
C++ 普通 new 的调用/申请字节、Arrow pool 分配、吞吐和预算。new 统计只覆盖计时线程的普通 C++ 分配，
不代表 libc/对齐分配总量；字段保存字节不等于底层复制指令总字节，账面预算不等于 RSS。
完整链路包含分片消费、FIFO 关联、固定 Arrow 构造与同步 emitter 回调，不含抓包、NPI/TCP 重组、PCAP I/O、
Scheduler HTTP、数据库保存或网络背压。这是指定环境下的样本，不是生产容量保证。

### 分族处理与结果批量化（2026-10-13）

以下两节是 2026-10-13 的历史固定负载样本，本次没有重新测量。使用 Intel i9-13900H、20 逻辑 CPU、
WSL2/Linux x86_64、GCC 13.3、Release `-O3 -DNDEBUG`，固定 CPU 2，同配置旧/新版本交替至少七次独立进程，结果等价。
packet/s 表示处理的输入网络数据包数；结果 row/s 取决于模块、周期与事件数量，没有通用固定换算。

以下选取包含 NPI 解码/输入物化、业务校验、必要 EOF 和输出释放的计时口径，不含 PCAP 文件 I/O、Scheduler HTTP
和最终 DataFrame 登记。RST 是 96 字节报文、512 包一批、200 次；ACK 是 96 字节报文、30,000 活动会话、10 次。

| 负载 | 优化前 packet/s | 优化后 packet/s |
| --- | ---: | ---: |
| IPv4 RST，Basic | 12,187 | 73,502 |
| mixed RST，Basic+Session | 5,297 | 124,145 |
| mixed ACK，Basic+Session | 42,530 | 292,790 |

分族结果批量编码摊薄高输出负载的 Arrow 构造成本。三万会话的 EOF 快照拥有期堆下降约 32%～33%，
默认容量与预算不变。持续会话、复杂协议和数据库输出具有不同成本，不能直接套用该表的速率。

### ClickHouse 托管写入（2026-10-13）

另一次独立比较使用 ClickHouse 24.3.18.7、同步写入（async_insert=0）：计时输入 512 个 mixed TCP RST 包，
启用 Basic+Session，输出 1,024 行，预热不计分子。计时包含 ProcessBlock、Flush/EOF 与输出释放，
解码和读回另计；四个实体各 256 行，仍为四次数据 INSERT。

| 指标，中位数 | URL 参数批写路径 | ArrowStream 路径 |
| --- | ---: | ---: |
| 输入 packet/s | 407.22 | 22,061.69 |
| 结果 row/s | 814.44 | 44,123.39 |
| Arrow 逻辑列数据 MB/s | 0.28 | 15.20 |
| pending 高水位 bytes | 1,044,136 | 653,352 |
| 进程 RSS 高水位 MiB | 46.14 | 43.54 |

该负载每包恰好生成两行，所以 row/s 为 packet/s 的两倍。吞吐中位数提升 54.18 倍；优化后七次范围为
27,404.44～46,144.82 row/s。MB 按 1,000,000 bytes 计算，逻辑数据排除 HTTP/IPC 协议字节，不代表网络带宽。

独立四列探针的 ArrowStream 写入中位数分别为 243,743（256 行/请求）、1,969,488（4,096 行/请求）、
4,613,412（16,384 行/请求）row/s；较窄探针不代表 NPM 完整结果吞吐，也不改变生产排空策略。
旧路径在 16,384 行批次受 URL 请求限制而失败。连接复用、TCP_NODELAY 和列式表示一起变化，未分别测量各项贡献。

这些比较用于说明实现变化在指定负载上的收益，不构成不同数据库的排名或生产容量承诺。
实际部署应根据包长、活动会话数、启用模块、周期宽度、数据库延迟与吞吐预算重新测量。

现有托管结果目录必须包含当前完整字段，包括 `npm_result_runs.purge_cursor`。打开结果目录只校验当前结构，不补列或保留旧表名；整理存量数据须先一致备份，在产品外一次性处理表、视图、进度和引用后再启动。
