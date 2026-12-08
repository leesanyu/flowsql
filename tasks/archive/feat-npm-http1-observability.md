# NPM HTTP/1 性能与请求特征补强（npm-http1-observability）

状态：已完成并归档；T1～T4 全部业务验收完成（2026-12-08）。
2026-12-08 用户授权完整实施至验收归档；不部署、不提交或推送。
关联：[产品需求池](../product_backlog.md)、[使用说明](../../docs/npm.md)、[Labeling](../../docs/flow-labeling.md)。

## 业务意图与 Non-Goals

让排查明文 Web 性能和请求特征的用户获得稳定的无参数 URI 检索、独立可选参数证据、UA、消息大小与采集时间，
并在长连接内按每个请求确定应用归属。长 query 和 UA 不得造成无界缓存，保存策略不影响规则扫描。

- 不实现 HTTPS 解密、HTTP/2/3、正文内容分析、UA 产品识别或任意自定义头提取。
- 不执行部署或既有业务数据整理；只维护当前契约，直接同步调用方、测试和说明，无旧字段别名或兼容层。

## 配置与数据契约

公共定义：[HTTP 配置/拥有型事实](../../src/operators/npm_basic/modules/http1/npm_http1_contract.h)、
[借用片段匹配接口](../../src/framework/interfaces/iflow_http_request.h)、
[Labeling IID](../../src/framework/interfaces/iflow_labeling.h)。

| parameters.http1 参数 | 默认值 | 约束与作用 |
| --- | --- | --- |
| save_uri_query | false | 严格 boolean；仅控制独立参数字段保存 |
| request_labeling | false | 严格 boolean；需 matcher 含 http_request 规则 |
| extra_headers | false | 严格 boolean；保存 Referer、Content-Type、Content-Encoding、Server |
| max_uri_bytes | 2048 | 1～65536 字节；精确 URI 保存上限 |
| max_uri_query_bytes | 4096 | 1～65536 字节；query 保存前缀上限 |
| max_field_bytes | 4096 | 1～65536 字节；Host、UA 及补充头保存上限 |
| max_header_bytes | 65536 | 1024～1048576 字节；独立控制头部和 chunk/trailer 扫描 |
| response_timeout_ns | 5000000000 | 1000000～300000000000 ns |
| max_pending_per_session | 128 | 1～4096；有界 FIFO |

配置在任务打开时冻结，非法类型/范围失败且不替换已有配置；任务之间独立，不热修改已运行任务。
http1 依赖 labeling 和 flow 作用域 primary_label_ids；请求标签不得用于自身解析准入。

### URI/query 与文本状态

- 按第一个字面 `?` 拆分；`%3F` 不是分隔符，后续 `?` 属于参数。原始百分号、加号、参数顺序/重复项保留，不解码。
- `uri` 永远不含 query；origin 为路径，absolute 保留 scheme/authority/path，CONNECT authority 与 OPTIONS `*` 保持形式。
- `uri_query` 为问号后内容，不含分隔符。false 时始终 NULL；true 时独立保存有界前缀，不保存完整 target 副本。
- URI 超保存上限置 NULL、状态 too_long；不能用截断前缀冒充精确检索值。其他选定文本保存前缀并记 truncated。
- 每字段同时输出 `_status` 和 `_length`；状态为 absent/complete/not_saved/truncated/incomplete/unavailable/too_long/ambiguous/invalid。
- 长度为完整扫描的字节数，头值去除首尾 OWS；query 不含问号。无字段/显式空值为 0，未确定/无消息为 NULL。
  request_host 无法从截断 authority 确定时长度也为 NULL。
- 完整请求中 false 优先 not_saved；true 无问号为 absent，显式空 query 为 complete 且值为空串；无请求为 unavailable。
  扫描未完成不记为确定缺失；头未验证不输出伪造请求事实。

| request-target | save_uri_query | uri | uri_query | query 状态/长度 |
| --- | --- | --- | --- | --- |
| /orders?id=1&sort=asc | false | /orders | NULL | not_saved / 13 |
| /orders?id=1&sort=asc | true | /orders | id=1&sort=asc | complete / 13 |
| /orders | true | /orders | NULL | absent / 0 |
| /orders? | true | /orders | 空字符串 | complete / 0 |
| /a%3Fb?q=x?y | true | /a%3Fb | q=x?y | complete / 5 |

### 固定结果 Schema

`http1_transaction_ipv4/ipv6` 各 86 列，两个保存模式完全相同；地址类型分别为 UInt32 与 FixedSizeBinary(16)。
[生产 Schema](../../src/operators/npm_basic/npm_family_result_contract.cpp)为字段名、顺序和类型的唯一事实来源。

| 数据组 | 输出内容 |
| --- | --- |
| 身份与关联 | entity/revision/observed_at/is_final、session、观测域、两端地址端口、请求/响应方向 |
| 请求/响应 | method、status_code、target_form、authority_source、request_port、双方版本/Content-Length/定界方式 |
| 文本三元组 | uri、uri_query、原始 host、有效 request_host、user_agent、referer、请求/响应 content_type/content_encoding、server |
| 消息计量 | 请求/响应各自 header_bytes/body_bytes/message_bytes、complete/times_known、start/last/end_at_ns/duration_ns |
| 事务计量 | informational_count/bytes、头部 latency_ns、transaction_duration_ns、response_wait_ns |
| 标签与有效性 | primary_label_id、request_label_id/status、outcome、incomplete_reason |

有效 host 优先 absolute/CONNECT 目标 authority，其他形式使用 Host；小写主机与显式端口分列，不推断默认端口。
无有效 authority 时不把截断/无效主机用于确定匹配；重复选定非定界头为 ambiguous。

正文计量去 chunk、不解压；消息包含 HTTP 定界与 trailer，不包含 IP/TCP 头或重传。1xx 与最终响应分别计量。
开始/最后时间为已接受字节采集时间 min/max；任何字节缺少时间则 times_known=false，不输出该消息 metrics 的采集时间和派生时差。
只有完整边界才给 end/duration；close-delimited 只认实际 FIN，不把 EOF/reset 当作完整。
latency 为双方头完成时差，只在 matched 时输出；transaction_duration 为响应结束减请求开始；response_wait 为响应开始减请求结束。
所有时差均要求相应时间可靠、非负且 Int64 可表示；配对但消息未完整为 outcome=incomplete，保留双方已知事实。

## 流式提取与请求 labeling

- 直接扫描借用的连续输入片段；跨事件只保存有限 scratch、字段前缀、计数器及匹配状态，不缓存整条长请求行/UA。
- query 关闭保存只扫描校验、计长和按需匹配，不创建参数字符串/map；文本 move 到待配对事务。
- 每字段将所需规则编译成共享 Aho-Corasick 自动机；精确/前缀/包含保持跨片段状态，不以哈希相等替代原值相等。
  Append 无堆分配；自动机、游标和事务状态在分配前计入任务预算，结束/取消归还。
- label.scope 为 flow（默认）或 http_request。前者使用 bidirectional 网络事实规则，后者逐请求执行且不带 direction。
- 请求字段为 http.request.method/uri/path/uri_query/host/user_agent/referer/content_type/content_encoding；
  操作为 eq/prefix/contains/domain_suffix/exists/absent，domain_suffix 仅限规范化 host。
- flow.primary_label_id 仅支持 eq，引用已定义 flow 标签；不能引用请求标签。规则内 AND，多规则 OR，最高 priority 胜出。
  值最长 4096 字节、每条规则最多 32 项，字符串按原始字节匹配，host 模式统一小写。
- 两方向独立游标随头开始 Reset；验证完整请求头才提交结果。同一连接每请求独立分类，不覆盖会话 flow 标签。
  规则所需字段不确定且影响胜出结果时 request_label_status=incomplete，不算确定未命中。
- 保存前缀外的内容仍可匹配；规则引用 query 或补充头不自动开启保存。依赖错误在任务打开时失败。

## 主链路

1. 打开任务：解析配置与不可变 labeling 快照 → 校验 flow 准入及请求规则依赖 → 冻结保存限额和匹配计划/预算。
2. 流量处理：会话 flow 标签准入 → 共享 TCP 流 → 增量 URI/query/头提取和计量/匹配 → FIFO 事务关联 →
   固定 Arrow Schema（栈上值槽、一次对齐数据分配，输出独立拥有内容）→ 受管结果及 SQL；关闭参数保存仍能使用 uri 过滤和分组。

## Feature Task 与测试锚点

| 任务 | 交付结果与价值 | 验收锚点 |
| --- | --- | --- |
| [x] T1 | 交付明确配置、字段与有效性契约，使两种参数保存模式稳定检索且错误提前失败。 | 配置/Schema/URI 断言 |
| [x] T2 | 交付有界流式提取与消息计量，使长 query/UA 和分片不造成无界保留或改变事实。 | framer/transactions、ASan/UBSan |
| [x] T3 | 交付请求分类，使长连接每个请求独立归属且解析准入无循环依赖。 | matcher/真实插件/NPM 生命周期 |
| [x] T4 | 交付可查询的完整结果与说明，使参数选择、性能开销和不完整边界可核查。 | 编码、真实 SQL/元数据、基准与受影响回归 |

性能验收分别测量解析与流→事务→Arrow 同步交付链路，对照缓存的修改前源码，统一优化级别；记录扫描字节、
保存字节、分配次数/字节、吞吐和预算回零。范围覆盖短/长 query、UA 和保存/匹配开关；结果是本机测量，不是生产容量保证。
完整 Feature 回归覆盖 HTTP 单测、Flow Labeling/框架共享契约、NPM runtime、SQLite、数据说明和 Scheduler SQL；
具体命令/依赖与原始证据在工作台冻结，禁止默认全仓测试。

## 完成证据

- T1：runner `20261208T065512Z-6800e3e8` 1/1、`20261208T070652Z-f9a32b76` 3/3。
- T2：runner `20261208T071125Z-ec1d7be9` 4/4；framer/transactions ASan+UBSan 通过。
- T3：matcher `20261208T071614Z-9db6891a` 2/2；插件/框架 `20261208T072229Z-cf0224df` 2/2；
  NPM 联调 `20261208T073408Z-e299d9f7` 5/5；新 matcher 和游标失败清理 ASan+UBSan 通过。
- T4 固定输出：`20261208T074508Z-79acf20b` 6/6；SQL/字典/说明/路由/runtime 回归通过，见下条隔离记录。
- 真实 Scheduler HTTP：`20261208T081600Z-dccd86b7` 2/2；编码优化后 `20261208T082840Z-7c59bc90` 5/5，
  覆盖 encoder/module/SQLite 与 PCAP→真实 Labeling/NPM→Arrow/SQLite，两个保存模式、三个关系与 URI WHERE/GROUP BY。
  模板复核 `20261208T083455Z-a7a297ba` 1/1。最新必需清单为 16 个相关测试、5 个 fixture，全部通过、零跳过。
- 编码 ASan+UBSan 通过：64 字节对齐、一次 Arrow 数据分配、IPv4/IPv6、源事务/批次销毁后独立列保活；
  OOM、下游错误、预算不足与取消路径不泄漏。全部修改的 33 份 C++ 文件格式与版权核查通过，默认 ON 构建/配置通过。
- 性能：统一 -O3、CPU 2、三次中位数，32 组最终工况；48 KiB query 解析约 369.35→70.94 μs，完整链路约
  369.02→90.63 μs；短请求从旧 22 列约 18.08 μs 到当前 86 列约 21.22 μs。所有工况预算与 Arrow pool 归零。
  当前可复建 benchmark、统计边界及保存/64 规则开销见使用说明；不声明包捕获/重组/数据库容量。
- 已隔离的既有问题：广测试 `test_scheduler_e2e` 在 HTTP 前的旧响应字段数断言失败，runner
  `20261208T080013Z-f199f8bf` 7/8（其余 NPM 回归均通过），未放宽断言或声称广测试通过；专用测试完整覆盖 HTTP SQL 链路。
  OFF+BUILD_TESTING=ON 的既有 operator_contract_host/access_analysis_host 无条件依赖插件而配置失败，相关 CMake 未修改；
  本 Feature 新目标已加 TARGET 条件，默认 ON 与 OFF+BUILD_TESTING=OFF 生产配置均成功。两个跨任务问题留存证据，未扩修。
- 全部已执行 runner 零跳过；原始日志位于 `evidence/npm-http1-observability/` 与相应 test-environment 目录，Git 忽略、不入库。
