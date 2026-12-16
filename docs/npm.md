# NPM 网络会话与协议分析

`npm.basic` 从报文中提取流量变化、连接表现和协议事件。排查一次延迟升高时，可以先看哪些观测域的流量有变化，再区分 TCP 建连、重传、DNS 响应和应用等待。结果只反映采集点能看见的内容，单向采集或报文截断会影响可用指标。

[模块选择](#选择模块和结果) · [配置参数](#任务参数与观测域) · [PCAP 过滤](#pcap-离线过滤) · [PCAP 备份](#pcap-文件通道持久化与备份) · [流量标签](#流量标签) · [周期统计](#周期统计与会话性能) · [协议分析](#协议事件) · [结果查询](#保存所有实体并查询) · [性能基准](#基础引擎性能基准) · [完整字段字典](#完整分析与入库字段字典)

## 选择模块和结果

同一个算子支持离线 PCAP/PCAPNG、[Linux 网卡](netadapter.md)和 [Kafka 原始包](kafka.md#原始包接入与发布)。运行需要已激活的 `libflowsql_npm_basic.so`、NPI 协议词典和相应的来源插件。默认启用 `basic`，多个模块可以一起分析同一份输入。

| `features` 项 | 结果实体，后缀分别为 `_ipv4` / `_ipv6` | 用途 |
| --- | --- | --- |
| `basic` | `basic_ipv4`、`basic_ipv6` | 会话双向包数、字节数及周期增量 |
| `session` | `session_ipv4`、`session_ipv6` | 速率、TCP RTT、重传等捕获点可观察指标 |
| `dns` | `dns_transaction_ipv4`、`dns_transaction_ipv6` | DNS 事务与响应关联 |
| `http1` | `http1_transaction_ipv4`、`http1_transaction_ipv6` | 明文 HTTP/1 请求与响应关联 |
| `tls` | `tls_handshake_ipv4`、`tls_handshake_ipv6` | TLS 握手可见信息 |
| `icmp` | `icmp_event_ipv4`、`icmp_event_ipv6` | Echo 配对和控制报文事件 |

以下查询读取已登记的 `capture` 抓包，输出 IPv4 会话性能表。包含文件、标签和 DNS 事务的完整例子见 [SQL 抓包示例](sql-workflow.md#e03固定-pcap-的-basicsession-与-dns)。

```sql
SELECT * FROM pcapfile.capture
USING npm.basic
WITH features='session', observing='session_ipv4'
INTO dataframe.session_metrics;
```

`features` 选择要分析的模块，`observing` 从已启用的结果中选择一个具体地址族供前台使用。离线结果写入 DataFrame 时必须指定 `observing`。想保留全部实体或持续采集时，使用[托管数据库目标](#保存所有实体并查询)。

### 任务参数与观测域

`WITH` 接受以下五项。值都以字符串传入，`parameters` 是一份 JSON 文本，内部的数字和布尔值使用 JSON 原生类型。写入模块参数不会自动启用模块。

| 参数 | 默认值和约束 |
| --- | --- |
| `features` | 默认 `basic`。用逗号分隔，至少选择一个结果模块，不能重复。`labeling` 只提供分类能力 |
| `observing` | 无默认实体。只可选已启用模块产生的一个具体地址族 |
| `input_namespace` | 默认使用来源通道身份，区分逻辑输入 |
| `source_domains` | 离线默认 `all`，每个 `source_id` 自成观测域。实时来源提供映射时，显式配置须与之相符 |
| `parameters` | 共享设置放在 `core`，私有设置放在对应模块名下。使用 `schema_version=1`，最多 64 KiB、64 层嵌套 |

PCAP 来源编号为 0，PCAPNG 使用实际接口编号。`source_domains='0:7;1:7;2:8'` 将前两个来源合并到域 7，第三个归入域 8。显式映射用分号分隔，编号为非负十进制整数，每个来源只能出现一次，须覆盖实际输入。筛选来源用 `WHERE source_id = 0`。只有共享同一观测范围的来源才应合并，否则相同端点的流量会被算入同一会话。

以下查询每 15 秒统计一次 Basic，同时启用 Session。`max_active_sessions` 控制会话数量，`max_tcp_ranges_per_direction` 控制单个 TCP 会话每个方向的序列号跟踪范围数量。

```sql
SELECT * FROM pcapfile.capture
USING npm.basic
WITH features='basic,session', observing='basic_ipv4',
     parameters='{"schema_version":1,"core":{"output_interval_ns":15000000000,"max_active_sessions":100000},"session":{"max_tcp_ranges_per_direction":1024}}'
INTO dataframe.flow_timeline;
```

| `parameters.core` 选项 | 默认值 | 用途 |
| --- | --- | --- |
| `run_mode` | 按来源选择 | 有限离线文件用 `offline`，持续采集用 `realtime`。与来源能力冲突会失败 |
| `result_mode` | `periodic_snapshot` | Basic 周期快照。选择 `final` 时只输出终态，周期列为 NULL |
| `tcp_idle_timeout_ns`、`udp_idle_timeout_ns` | 60 秒、30 秒 | 空闲终结时限，配置值用纳秒 |
| `out_of_order_tolerance_ns` | 1 秒 | 乱序容忍时间，配置值用纳秒 |
| `max_active_sessions` | 100,000 | 活动会话上限 |
| `max_tracked_bytes`、`max_pending_output_bytes` | 256 MiB、64 MiB | 分别限制跟踪状态与待交付结果，配置值用字节 |

调优参数不可直接作为 `WITH` 顶层字段。完整参数和各输出结构可用 `DESC OPERATOR npm.basic` 查看，程序可请求[完整契约](data-semantics.md#程序接口)。

### PCAP 离线过滤

在 `USING` 前用[来源过滤](sql-workflow.md#各阶段的过滤能力)缩小输入范围，也可直接写入 DataFrame。以下条件针对报文元数据与解码后的包头，不识别应用协议，不支持载荷内容检索或 tcpdump 过滤语法。

| 字段或函数 | 含义 |
| --- | --- |
| `timestamp_ns` | UTC Unix 纳秒。`TIMESTAMP` 文本必须带 `Z` 或显式时差，小数秒最多 9 位 |
| `captured_len`、`wire_len` | 捕获字节数和线上字节数，两者可因截断而不同 |
| `source_id`、`sequence`、`link_type` | 接口编号、该接口内的报文序号和链路类型 |
| `transport_protocol`、`ports_valid`、`src_port`、`dst_port` | 传输层编号、端口是否有效及可空的源和目的端口 |
| `mac(地址)`、`ip(地址)`、`port(端口)` | 任一端命中。地址写为单引号字符串，IP 支持两种地址族，端口为 0～65535 的整数 |
| `tcp(地址一, 端口一, 地址二, 端口二)`、`udp(…)` | 按协议双向匹配完整端点对，两端 IP 地址族须相同。对调两端不改变结果，不能只交换端口 |

例如，按左闭右开的时间段选取一份已登记抓包中的 DNS 端口报文。端口命中只说明使用了该端口，核对 DNS 请求和响应要用 `dns` 模块。

```sql
SELECT * FROM pcapfile.capture
WHERE timestamp_ns >= TIMESTAMP '2026-09-08T09:30:00+08:00'
  AND timestamp_ns < TIMESTAMP '2026-09-08T10:00:00+08:00'
  AND port(53)
INTO dataframe.dns_port_packets;
```

### PCAP 文件通道持久化与备份

SQL 任务执行完成后，离线通道仍可复用。下次读取从文件开头开始，显式删除通道才会移除通道记录。**通道数据库和上传文件属于同一运行数据单元**，应一起备份和恢复。

| 部署方式 | 通道数据库与受管文件 |
| --- | --- |
| `./start.sh` | `db_path=./meta/flowsql_meta.db` 相对 `build/output/` 解析，抓包文件在 `build/output/uploads/pcapfile/`。清理构建目录前请备份两者。 |
| Docker Compose | `/opt/flowsql/uploads/.meta/pcapfile.db` 和上传文件共用 `pcap-uploads` 卷。保存镜像不会备份数据卷。 |

## 流量标签

NPI 描述识别出的协议，流量标签描述用户定义的归属，例如「办公网 DNS」或「订单查询」。两者可以同时出现在结果中。`labeling` 为模块提供分类能力，没有独立结果表。

| 作用域 | 可用条件 | 结果含义 |
| --- | --- | --- |
| 会话 `flow` | 观测域、MAC、VLAN、IP 地址族与地址、传输协议、端口 | 双向会话共享稳定的 `primary_label_id`。优先级最高的规则生效，已分类但未命中为 0。 |
| 请求 `http_request` | 会话主标签、方法、URI、路径、参数、Host、User-Agent 和指定头字段 | 同一连接的多个请求可以有不同的 `request_label_id`，不会改变会话主标签。 |

例如，面向同一站点的请求可先按 TCP 端口归入 Web 流量，再用 `http.request.path` 的 `/orders` 前缀识别订单请求。Host 域名后缀按域边界匹配，`example.com` 不会误匹配 `badexample.com`。请求分类与原文保存是两个独立选项。

### 编写并发布分类规则

1. 在执行节点加载 `libflowsql_flow_labeling.so`。默认配置的 `eal_memory_mib=512` 为整个 Scheduler 进程预留 DPDK EAL 内存，可设为 512～4096 MiB。可选的 `eal_lcore_cpu` 必须在进程允许的 CPU 集合内。[构建选项](building.md#构建选项)决定插件是否生成，部署清单决定是否加载。
2. 从[规则模板](../config/flow-labeling-template.yaml)复制一份 UTF-8 YAML，按实际观测域和业务地址修改。标签 ID、名称和优先级各自唯一，0 保留给未命中。优先级数值越大越优先。同一条规则的条件要全部成立，用多条规则表达任选其一。
3. 会话规则使用 `direction: bidirectional`。逐请求规则的标签设为 `scope: http_request`，规则省略 `direction`。例如模板中的请求规则同时检查会话标签、路径前缀和域名后缀，使用时还需启用 `http1.request_labeling`。
4. 在「配置资源」发布，格式选 YAML，Schema 标识为 `flowsql.io/flow-labeling`，保存返回的精确引用。若未命中，依次核对引用、观测域、包头条件与模块订阅的标签。启用分类但没有匹配时 `primary_label_id` 为 0，未启用分类时为 NULL。

`parameters.core.labeling_memory_mib` 是每个任务的匹配器预算，默认 64，允许 8～256 的整数。`max_tracked_bytes` 至少要覆盖该预算的两倍。增加单任务预算不会扩大进程的 EAL 预留，多任务并发时需一并估算。

任务在 SQL 中引用 `parameters.core.labeling` 中的 `config.<name>@<revision>`，新修订不会改变正在分析的会话。DNS、HTTP/1、TLS 需要在 `features` 中同时启用 `labeling`，并在各自模块中通过 `primary_label_ids` 订阅对应的会话标签。ICMP 无需标签。

```sql
SELECT * FROM pcapfile.capture
USING npm.basic
WITH features='dns,labeling', observing='dns_transaction_ipv4',
     parameters='{"schema_version":1,"core":{"labeling":"config.corp-labels@1"},"dns":{"primary_label_ids":[1002]}}'
INTO dataframe.dns_events;
```

这里假设已发布的规则包含 DNS 标签 1002。仅命中订阅标签的报文进入对应协议分析，Basic 和 Session 可独立统计全部适用流量。`FROM` 后的来源过滤则影响所有模块。

## 周期统计与会话性能

Basic 默认每 30 秒提供周期快照，`parameters.core.output_interval_ns` 可在 10 毫秒到 1 小时之间设置。`parameters.core.result_mode` 设为 `final` 时只保留会话终态。观察周期按报文采集时间对齐，离线回放速度不会改变分桶。

| 字段或字段组 | 阅读方式 |
| --- | --- |
| `period_start_ns`、`period_end_ns` | 周期的名义左右边界 |
| `period_complete` | 是否已确认覆盖到周期右边界；不足一个周期的尾部为 false |
| `interval_packets_*`、`interval_wire_bytes_*` | 本条新交付增量，可按非重叠周期累加 |
| `packets_*`、`wire_bytes_*` | 截至该边界的会话累计量，不能跨 revision 求和 |
| `session_id`、`revision` | 任务内会话身份与递增版本；周期切换不创建新会话 |
| `is_final`、`end_reason` | 会话终结及原因，与周期是否完整分别判断 |
| `observed_at` | 结果观察/交付参考时间，具体来源依路径不同，不代替统计周期；见完整字段字典的时间口径 |

例如同一会话两次快照的累计字节数是 100 和 250，对应的周期增量就是 100 和 150。计算两期总流量应得到 250 字节。把累计值直接相加会重复计算第一期的 100 字节。用于[基线学习](baseliner.md#从网络指标建立基线)时还应排除不完整周期和只有结束标记的零增量记录。

### 怎样判断周期是否完整

周期从 UTC Unix 纪元对齐，左闭右开，恰在右边界的包进入下一期。按 `wire_len` 统计字节，包含重传。周期切换不重置会话或协议事务，仍然活动的会话在已确认的无包周期产生零增量。没有会话的空输入不会凭空生成行。

- 所有输入的安全时间进度越过周期边界后才可确认完整。积压和未知进度会延迟封闭，轮询超时不能证明完整。迟到包落入已封闭周期时任务失败，已交付记录不回写。
- 正常读完文件或停止会排空尾部。未满周期仍保留名义右边界并标为 `period_complete=false`。没有待交付增量时也可能收到零增量终态。`end_reason=eof` 只表示输入结束，不能据此判断 TCP 正常关闭。
- 同一运行、同一会话在正常结束时，所有周期增量之和应等于最终累计量。取消或异常中断时只能核对已交付部分，不能据此推断整个会话的总量。

### Session 会话性能指标

`features='basic,session'` 可同时分析流量统计与连接性能。两者共享会话身份与方向，切换统计周期不会重置 TCP 跟踪状态。同一五元组被重新用于新连接时，会生成新的会话实例。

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

状态字段说明哪些数值可以用于比较。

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

## 协议事件

| 排障场景 | 模块提供的观察结果 | 使用边界 |
| --- | --- | --- |
| DNS 是否收到响应、响应状态如何？ | `dns` 关联 UDP/TCP DNS 请求和响应，给出观测时延与不完整原因 | 不解密 DoT/DoH |
| 明文 HTTP 服务是否响应、返回什么状态？ | `http1` 关联请求与响应，给出状态和观测时延 | 不解密 HTTPS，不分析 HTTP/2、HTTP/3 |
| TCP 上 TLS 初始协商到达哪一步？ | `tls` 提供可见 Hello、协商信息、明文 fatal alert 和不完整原因 | 可见 ServerHello 不等于完整握手成功 |
| 网络是否回显、收到何种差错？ | `icmp` 关联 Echo 请求/响应，解析 ICMP/ICMPv6 控制消息 | 被引用的 TCP/UDP 会话可以不存在，不强制归入端口会话 |

`is_final=true` 只说明该记录已结束。是否成功需看 `outcome` 和原因字段。一次连接可以承载多次 DNS 或 HTTP 事务，协议行数不能直接当作连接数。方向 A/B 来自端点排序，客户端身份要看请求方向或连接发起方。

### 各协议的查询示例

[DNS 示例](#流量标签)使用标签 1002。以下三条语句分别执行。HTTP/1 和 TLS 示例假设已发布 `config.corp-labels@1`，沿用模板的 1001 匹配 HTTPS 流量，并另加标签 1004 及对应规则匹配明文 HTTP。请按抓包中的实际端点修改规则，按发布结果替换引用与 ID。需要从消息开头解析的连接应包含建连过程。

```sql
SELECT * FROM pcapfile.capture
USING npm.basic
WITH features='http1,labeling', observing='http1_transaction_ipv4',
     parameters='{"schema_version":1,"core":{"labeling":"config.corp-labels@1"},"http1":{"primary_label_ids":[1004],"response_timeout_ns":5000000000}}'
INTO dataframe.http_events;
```

```sql
SELECT * FROM pcapfile.capture
USING npm.basic
WITH features='tls,labeling', observing='tls_handshake_ipv4',
     parameters='{"schema_version":1,"core":{"labeling":"config.corp-labels@1"},"tls":{"primary_label_ids":[1001],"handshake_timeout_ns":5000000000}}'
INTO dataframe.tls_events;
```

```sql
SELECT * FROM pcapfile.capture
USING npm.basic
WITH features='icmp', observing='icmp_event_ipv4',
     parameters='{"schema_version":1,"icmp":{"echo_timeout_ns":5000000000,"max_pending_echo":4096}}'
INTO dataframe.icmp_events;
```

### DNS 与 ICMP

DNS 支持 UDP 和 TCP 上的单问题普通查询。`matched` 表示找到了响应，仍需看 `response_rcode` 判断响应内容。`latency_ns` 要求请求和响应时间可靠。`response_only` 无法计算时延，响应 TC 位也要与采集截断分开解释。

ICMP 和 ICMPv6 提供 Echo 请求与响应配对、差错类型和引用报文信息。差错引用的 TCP/UDP 会话可能不在捕获范围内。即使找不到相关会话，控制事件仍有独立分析价值。

#### 按请求和域名比较 DNS 时延

沿用[流量标签示例](#流量标签)发布的 `dataframe.dns_events`，只需解析一次抓包，就可以按请求和域名分别统计时延。假设两个域名共有 10 次查询，均匹配到响应。第一个域名被查询 9 次，每次耗时 10 毫秒。第二个域名只被查询 1 次，耗时 80 毫秒。

以 20 毫秒为界，慢请求占 **10%**，平均时延达到这一阈值的域名占 **50%**。第二个域名只有一次观测，尚不足以判断它是否长期偏慢。

<details>
<summary>用同一个直方图算子计算两种占比</summary>

以下查询使用 Python Worker 的[直方图算子](exploration.md#标准统计与探索算子)，每段 SQL 单独提交。先统计单次请求时延。分箱边界以纳秒表示，对应 `[0, 20)` 和 `[20, 100]` 毫秒。实际数据超过 100 毫秒时还需查看上溢计数。

```sql
SELECT * FROM dataframe.dns_events
USING statistic.hist WITH value_column='latency_ns', edges='[0,20000000,100000000]'
INTO dataframe.dns_request_hist;
```

再按 `qname` 计算平均时延，保留每个域名的请求数。

```sql
SELECT qname, COUNT(*) AS requests, AVG(latency_ns) AS avg_ns
FROM dataframe.dns_events
WHERE qname IS NOT NULL AND latency_ns IS NOT NULL
GROUP BY qname
INTO dataframe.dns_by_name;
```

等汇总表发布后，按相同的分箱边界统计每个域名的平均时延。

```sql
SELECT * FROM dataframe.dns_by_name
USING statistic.hist WITH value_column='avg_ns', edges='[0,20000000,100000000]'
INTO dataframe.dns_domain_hist;
```

两份直方图的第二个区间都只有一条记录，但 `proportion` 分别是 `0.1` 和 `0.5`。前者以十次请求为分母，后者以两个域名为分母。

</details>

### HTTP/1 请求特征与性能

明文 HTTP/1 记录请求方法、Host、URI、User-Agent、响应状态、消息大小及采集时间。`/orders?id=1` 默认只保存 `/orders`，`save_uri_query` 控制是否另外保存查询参数，`extra_headers` 控制附加头，`request_labeling` 控制逐请求分类。正文内容不保存。

| 指标 | 计时边界 |
| --- | --- |
| `latency_ns` | 请求头完成到最终响应头完成 |
| `response_wait_ns` | 请求结束到响应开始 |
| `transaction_duration_ns` | 请求开始到响应结束 |

采集时间缺失、倒退或消息不完整时，相关时差可能为 NULL。`Content-Length` 是声明长度，实际观察到的正文长度应读对应的字节字段。

### TLS 初始握手分析

TLS 模块观察 TCP 上 TLS 1.2 和 1.3 的初始协商，记录可见的 SNI、ALPN、协商版本及 Hello 时差。只有看见相应的握手内容才能提供这些字段。`server_hello_latency_ns` 不能代表完整握手或应用请求耗时。

JA3 取首次完整 ClientHello，JA3S 取最终 ServerHello。它们可用于比较握手特征，不能证明客户端身份。可见的 TLS 1.2 叶证书提供 SHA-256、主体、签发者和有效期，TLS 1.3 加密证书标为 `encrypted`。有效期用 Unix **秒** 表示，报文采集时间用**纳秒**。本模块不做证书链或信任校验。

## 保存所有实体并查询

SQLite、MySQL、PostgreSQL 和 ClickHouse 均可托管全部启用实体。下面的 `mysql.npm` 是数据库通道，不指定单张表。此时 `observing` 可省略，前台没有数据行也可能已经成功入库。

```sql
SELECT * FROM pcapfile.capture
USING npm.basic WITH features='basic,session'
INTO mysql.npm;
```

不指定 `observing` 时使用 `SELECT *`，不能在算子后加 `WHERE`。要筛选前台实体，可在 `WITH` 中指定 `observing`，再使用该实体的字段。下面只选择 `basic_ipv4` 的两列并按报文数过滤前台结果，数据库仍保存 `basic` 和 `session` 的全部启用实体。

```sql
SELECT a_port, session_id FROM pcapfile.capture
USING npm.basic WITH features='basic,session', observing='basic_ipv4'
WHERE packets_ab > 0
INTO mysql.npm;
```

每次运行有独立的 `run_id`，可以在 `npm_result_runs` 核对。`npm_result_entities` 给出实际关系名。前台投影、`observing` 和结果阶段过滤不会减少已启用实体的入库范围。`rows_written` 只计确认写入的结果行。

| 关系 | 内容 |
| --- | --- |
| `npm_<entity>_history` | 运行内全部可见 revision |
| `npm_<entity>_latest` | 运行内每个实体实例的最新 revision |
| `npm_<entity>_final` | `is_final=true` 的终态 |

```sql
SELECT * FROM mysql.npm.npm_session_ipv4_latest
WHERE __npm_run_id='替换为本次运行的标识'
INTO dataframe.latest_sessions;
```

`latest` 指各运行内每个实例的最新修订。三种关系来自同一份数据，不能相加统计。协议事件只有一个终态版本，Basic 和 Session 则会多次更新，二者的 `revision` 不能直接等值关联。

`writing` 表示只有已提交的部分可见，`completed` 表示正常排空，`incomplete` 表示取消或失败，`purging` 表示正在回收。默认不过期，`parameters.core.result.retention_days` 可为单次托管运行设置 1～3650 天的保留期。它与 [SQL 任务快照](sql-workflow.md#任务结果与图表)的保留期相互独立。

省略 `observing` 时使用 `SELECT *`，不能加结果阶段的 `WHERE`。需要投影或过滤前台结果时，先选定具体实体。来源过滤始终改变所有模块实际接收的报文。托管分析只使用一个 `npm.basic` 和一个数据库通道目标，另需 DataFrame 时再按运行读取对应关系。

若运行元数据中的 `metadata_status` 为 `unknown`，本次状态写入无法确认，应到目标库核对。保留期从运行创建时计时。到期的结果退出公开查询范围，物理回收由后续托管任务打开时分批推进，写入中的运行不参与自动清理。仅写 DataFrame 时不能设置托管保留期。

### 停止采集后查看历史结果

例如，昨天的采集任务已经结束，今天仍可在数据库通道中打开 `npm_session_ipv4_latest`。数据集详情会标明生产者 `npm.basic`、实体 `session_ipv4` 及关系角色 `latest`。只要已登记对应的作者契约，尚未绑定人工字典的对象也能显示默认字段说明。空表同样可核对。

在加载数据库通道的写入进程和查询进程中配置 `libflowsql_npm_metadata.so`，可参考[单机部署](../config/deploy-single.yaml)。查询进程无需启动采集或加载生产算子。它读取运行目录和实体目录，查询账号需有相应读取权限。单表查询中的直接列、别名和通配列保留规范类型，例如将 `session_id` 改名为 `id` 后仍是无符号 64 位整数。计算列使用数据库返回的类型。

写入器会在创建关系后登记归属。使用 `config_file=config/flowsql.yml` 时，默认登记库是 `config/flowsql.yml.managed.sqlite`。写入进程需有创建和更新权限，查询进程只需读取。分进程部署时应共享这份文件及同一通道的 `dataset_instance_id`。直接配置通道时请显式固定这个标识，SQLite 默认在数据文件旁追加 `.managed.sqlite`，其他数据库默认使用工作目录下的 `flowsql.managed.sqlite`。可在通道配置中用 `managed_registry` 指定共享文件路径。

如果已登记的对象缺少插件，先检查查询进程的插件列表。遇到目录或结构不一致时，应核对实际数据库、模式和实体目录。对没有声明的已有关系，插件可以用目录证明归属，读取不会补写声明。

## 基础引擎性能基准

在启用测试的构建中，可以在同一机器、同一编译配置下比较只启用 Basic 与同时启用 Session 的成本。在仓库根目录运行以下命令。

```bash
cmake --build build --target benchmark_npm_basic -j$(nproc)
build/output/benchmark_npm_basic 512 100 ipv4
```

参数依次为每批行数、迭代次数和地址族（`ipv4`、`ipv6`、`mixed`，混合批次需偶数行）。[基准程序](../src/tests/test_npm_basic/benchmark_npm_basic.cpp)重复处理预先准备的 TCP 终结报文，计入批次处理、结果校验和输出释放。比较 `wall_ms` 和每秒处理包数时同时核对输出行数。该测量排除了文件读取、准备输入、加载、预热和最终排空，无法直接推算真实采集、长会话或数据库写入的吞吐量。

## 完整分析与入库字段字典

每个模块分 IPv4 和 IPv6 两个实体，同一模块的两族字段顺序和含义一致。IPv4 使用 UInt32，IPv6 使用网络序 16 字节。下表中的可空字段需结合状态判断。`observed_at` 表示结果观察参考时间，分析报文或周期请使用对应的消息时间或周期边界。

<details>
<summary>Basic 周期统计（每个地址族 31 列）</summary>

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

</details>

<details>
<summary>Session 会话性能（每个地址族 49 列）</summary>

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

</details>

<details>
<summary>HTTP/1 事务（每个地址族 86 列）</summary>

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
请求字段和采集时间的含义见[HTTP/1 请求特征与性能](#http1-请求特征与性能)。

</details>

<details>
<summary>TLS 初始握手（每个地址族 52 列）</summary>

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

</details>

<details>
<summary>DNS 事务（每个地址族 25 列）</summary>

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

</details>

<details>
<summary>ICMP 控制事件（每个地址族 27 列）</summary>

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

</details>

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
