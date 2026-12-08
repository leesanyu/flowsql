# NPM TLS 指纹与可见证书分析（npm-tls-security-metadata）

状态：已完成；优先级 P1。2026-12-08 完成 T1～T4、冻结清单验收并归档。
关联：[需求池](../product_backlog.md)、[TLS 初始握手能力](../archive/feat-npm-tls-handshake-analysis.md)、
[共享 TCP 流](../archive/feat-npm-shared-tcp-stream.md)、[当前 NPM 说明](../../docs/npm.md)。

## Non-Goals

- 不解密 TLS，不加载会话密钥，不分析 QUIC/DTLS、STARTTLS、代理隧道、TCP 中途流、重协商或后续握手；支持范围仍为 TCP 上 TLS 1.2/1.3 初始握手。
- 不校验证书链信任、签名、主机名、吊销或 Finished；不把指纹当作唯一客户端身份、恶意判定或完整握手成功证明。
- 不增加 JA4、威胁情报服务、风险评分或弱套件规则库；不提取客户端证书、逐张中间证书、SAN、私钥或完整 DER/PEM 输出。
- 不新增 TLS Labeling 作用域或用 SNI/指纹/证书反向决定流准入；不扩展其他协议 Schema，不保留旧格式兼容接口。

## 业务意图与现状

让调查 TLS 连接及安全配置的用户按 JA3/JA3S 比较连接特征，按可见服务端叶证书的主题、颁发者、指纹和有效期检索，
结合已有协商版本与套件事实核查配置；每个缺失值都能区分配置关闭、不可见、未观察到、超限或解析不完整。
实施前 Hello 解析跳过客户端套件和未知扩展，framer 跳过 Certificate；TLS 1.3 在最终 ServerHello 收口，TLS 1.2 在首个 CCS/期限/会话终结收口。
实施前每族 25 列及三种 outcome 是扩展基线；事实来源为 [Hello 解析](../../src/operators/npm_basic/modules/tls/npm_tls_hello.cpp)、
[framer](../../src/operators/npm_basic/modules/tls/npm_tls_framer.cpp)、[握手状态机](../../src/operators/npm_basic/modules/tls/npm_tls_handshake.cpp) 与
[生产 Schema](../../src/operators/npm_basic/npm_family_result_contract.cpp)；本规格中的参数、字段和 SQL 已实施，当前用户入口见 NPM 说明。

## 依赖与配置契约

复用 `npm.basic`、共享 TCP 流、Flow Labeling、现有结果消费者和已链接的 `OpenSSL::Crypto`；不增加第三方依赖或网络查询。
`features='tls,labeling'`、`observing='tls_handshake_ipv4'` 或 `tls_handshake_ipv6`；准入标签必须存在且属于 flow 作用域。
配置在 Open 冻结；严格拒绝未知/重复字段、null、错误类型与越界值，按 `/tls/...` 报错，失败不留下部分资源。

| parameters.tls 参数 | 默认值 | 范围与含义 |
| --- | --- | --- |
| `primary_label_ids` | 必填 | 1～256 个互异、非零的 flow 标签 ID |
| `handshake_timeout_ns` | 5000000000 | 1000000～300000000000；沿用捕获 watermark 期限 |
| `max_hello_bytes` | 65536 | 4096～1048576；沿用单条 Hello（含 4 字节握手头）上限 |
| `fingerprints` | true | 严格 boolean；计算 JA3/JA3S |
| `save_fingerprint_text` | false | 严格 boolean；独立保存规范指纹字符串，不保存原始 Hello |
| `max_fingerprint_text_bytes` | 4096 | 64～65536；单个规范字符串保存上限，不限制完整指纹计算 |
| `extract_server_certificate` | true | 严格 boolean；提取可见服务端叶证书 |
| `max_certificate_message_bytes` | 262144 | 4096～1048576；Certificate body，含 3 字节列表长度，不含握手头 |
| `max_leaf_certificate_bytes` | 65536 | 1024～262144；单张叶证书编码上限，且不大于 message 上限减 6 |
| `max_certificate_count` | 16 | 1～256；消息内证书项数上限 |
| `max_certificate_field_bytes` | 4096 | 128～65536；subject/issuer 各自转义后文本上限 |

`save_fingerprint_text=true` 要求 `fingerprints=true`；其他上限即使相应功能关闭也校验，两个功能开关独立且不改变 Schema。
开启指纹时 Open 检查 MD5 可用，开启证书时检查 SHA-256/X.509 能力；受限 provider 不可用则明确失败，不改用其他算法或静默关闭功能。

```json
{"schema_version":1,"core":{"labeling":"config.tls-labels@7"},"tls":{"primary_label_ids":[1001],"fingerprints":true,"save_fingerprint_text":false,"extract_server_certificate":true}}
```

示例中的配置版本和 flow 标签须预先发布；同一 labeling 快照可含 HTTP 请求规则，TLS 准入仍只引用 flow 标签。

## JA3 / JA3S 契约

- 按 [JA3 原始定义](https://github.com/salesforce/ja3#how-it-works)生成规范文本与 MD5；JA3 五段为 Hello 版本、套件列表、扩展 ID 列表、supported_groups、ec_point_formats，JA3S 三段为 Hello 版本、所选套件、扩展 ID 列表。
- 十进制无前导零；段用逗号、列表用连字符连接，无空格/尾随连字符；缺失列表保留空段。保留线上顺序，不排序、不去重合法向量中的重复值，不删除 SCSV 或未知非 GREASE 值。
- 从套件、扩展 ID、supported_groups 中移除 [RFC 8701 §2](https://www.rfc-editor.org/rfc/rfc8701.html#section-2) 的 16 个 GREASE 值；不对 8 位 point formats 套用 16 位过滤条件。
- 版本取对应 Hello 的 legacy_version，不取 record 版本或 negotiated selected_version；因此 TLS 1.3 的 JA3/JA3S 版本段仍为 771。
- 只在完整 Hello 及相关向量长度验证后提交摘要；畸形/截断/超 max_hello_bytes 不对部分内容生成指纹。重复扩展 ID 按畸形处理，未知扩展只计 ID 并按长度跳过。
- JA3 取首次 ClientHello，HelloRetryRequest 及重试 ClientHello 不覆盖它；JA3S 只取最终 ServerHello，HRR 不冒充服务端指纹；仅见完整 HRR 而未见最终 ServerHello 时 JA3S 为 not_observed。
- MD5 输出 32 位小写十六进制；它是互操作指纹，不用于安全完整性或身份认证。扩展顺序变化会改变指纹，ECH 场景只代表捕获点可见的外层 Hello。
- `ja3_status` / `ja3s_status`：disabled、not_observed、incomplete、malformed、limit_exceeded、complete。未开始相应 Hello 为 not_observed；开始但未完整为 incomplete；已完成的指纹不因后续证书/会话异常失效；未完成时保留首次明确的畸形/超限原因。
- 指纹文本关闭为 not_saved；摘要不可用且开启保存为 unavailable；完整文本超保存上限为 too_long 且值 NULL，否则 complete。状态分别记入 `*_text_status`。
  `*_text_length` 仅在摘要 complete 时为完整规范文本字节数（关闭保存也计长）；其他情况 NULL。绝不把截断文本标成可复核原文。

## 可见证书契约

- 只处理已确认 TLS 1.2、最终 ServerHello 后、首个 CCS 前服务方向的第一条明文 Certificate；客户端证书按长度跳过，不能覆盖服务端事实。
- TLS 1.3 最终 ServerHello 后证书加密，启用提取时直接记 encrypted；不等待密文或尝试 DER 识别。依据 [RFC 8446 §2](https://www.rfc-editor.org/rfc/rfc8446.html#section-2)。
- TLS 1.2 按 [RFC 5246 §7.4.2](https://www.rfc-editor.org/rfc/rfc5246.html#section-7.4.2) 校验 uint24 列表/逐项长度，支持跨 record/Data/batch 分片。
  列表首项为叶证书；仅叶证书调用 X.509 解析，后续项只验证长度和计数，不保留或声称已解析整条链。空服务端列表或越界长度为 malformed。
  重复服务端 Certificate 按已有 unsupported_framing 终态收口，保留第一条已完整证书事实，不解析或覆盖第二份。
- 识别 ServerHello 的 server_certificate_type：缺省/0 为 X.509，其他值记 unsupported_type，不将 [RawPublicKey](https://www.rfc-editor.org/rfc/rfc7250.html#section-4) 当作证书解码。
- 整条消息定界有效、首项完整且叶证书解码成功后，才提交 complete 和叶证书字段；DER 解码必须消费恰好该项全部输入，拒绝尾随字节。
  SHA-256 对捕获到的叶证书编码计算，输出 64 位小写十六进制，不对重编码结果或整条证书链求值。
- subject/issuer 用 `X509_NAME_print_ex` 的 `XN_FLAG_RFC2253` 格式转义；空 DN 为空字符串，完整字段为 complete，超字段上限为 NULL/too_long，其他情况 unavailable。
  格式按 [OpenSSL 名称输出契约](https://docs.openssl.org/3.0/man3/X509_NAME_print_ex/) 固定；显示文本不作为证书身份唯一键，不按 CN 推断主机名匹配。
- notBefore/notAfter 输出 UTC Unix 秒 Int64，避免长有效期在纳秒表示中溢出；支持 UTCTime/GeneralizedTime 与 9999 年。
  两值合法且 notBefore≤notAfter 时 validity_status=complete；否则两值 NULL/invalid；证书不可用时 unavailable。不使用处理机当前时钟生成已过期结论。
  有效期语义依据 [RFC 5280 §4.1.2.5](https://www.rfc-editor.org/rfc/rfc5280.html#section-4.1.2.5)，SQL 可显式选择捕获时刻或调查时刻比较。

| server_certificate_status | 事实与字段行为 |
| --- | --- |
| disabled | 配置关闭；证书相关事实均 NULL，文本/有效期状态 unavailable |
| encrypted | 已确认 TLS 1.3；证书内容未知，不表示服务器一定发送过证书 |
| not_observed | 可见窗口内未开始服务端 Certificate；不得推断无证书、恢复握手或 PSK |
| incomplete | 已开始但未完整；由现有 incomplete_reason 解释 gap/截断/期限/会话结束 |
| limit_exceeded | message/leaf/count 超限；reason 分别为 message_limit/leaf_limit/count_limit |
| malformed | 列表或叶证书无效；reason 为 invalid_list/invalid_leaf |
| unsupported_type | 协商非 X.509；reason 为 unsupported_certificate_type |
| complete | 完整列表与可解析叶证书已观察到；DN 超限或无效日期由各字段状态独立表达 |

配置关闭优先 disabled；其余按实际观察阶段确定。首次明确 malformed/limit_exceeded 不被后续 EOF 覆盖。
除上表列明的失败原因外 `server_certificate_reason` 为 NULL。只有 complete 提交证书条数、完成捕获时间与叶证书元数据；
message/leaf 字节长度可在相应长度头完整后输出，尚未观察到则 NULL。长度为线上声明值，不伪装成已收到的字节数。
Certificate 缺失、无效日期或解析失败不构成 fatal_alert；保持已有 Hello/告警事实，单独记录证书状态。
证书内部错误在外层握手长度可信时按长度跳过并继续现有窗口；TLS record/握手定界破坏仍按已有 incomplete 规则封闭，不扫描重同步。

## 固定结果与内部结构

现有 `tls_handshake_ipv4/ipv6` 各 25 列按当前名称、顺序、类型与语义保留，追加下表 27 列，固定为每族 52 列。
所有开关模式同 Schema；物理表额外 2 个运行字段、公开查询关系额外 3 个运行字段，分别为 54/55 列。
字段顺序按表逐行、同一行从左至右展开；下文“可空”针对值，状态列始终非空。生产 Schema/字典/编码/调用方同切片同步。

| 新字段 | Arrow 类型 / 可空 | 含义 |
| --- | --- | --- |
| `primary_label_id` | UInt32 / 否 | 准入时冻结的 flow 主标签；便于独立查询，无新分类规则 |
| `client_hello_version`, `server_hello_version` | UInt16 / 是 | 首次客户端/最终服务端 Hello 的原始 legacy_version |
| `ja3`, `ja3_status` | Utf8 / 是、否 | 客户端指纹及计算状态 |
| `ja3_text`, `ja3_text_status`, `ja3_text_length` | Utf8、Utf8、UInt32 / 是、否、是 | 可选完整规范文本、保存状态、完整字节数 |
| `ja3s`, `ja3s_status` | Utf8 / 是、否 | 最终服务端指纹及计算状态 |
| `ja3s_text`, `ja3s_text_status`, `ja3s_text_length` | Utf8、Utf8、UInt32 / 是、否、是 | 服务端规范文本三元组 |
| `server_certificate_status`, `server_certificate_reason` | Utf8 / 否、是 | 证书观察状态与有限枚举原因 |
| `server_certificate_message_bytes`, `server_certificate_count` | UInt32、UInt16 / 是 | 消息声明 body 长度、完整列表项数 |
| `server_certificate_at_ns` | Int64 / 是 | 完整消息全部组成字节的最大捕获时间；任一字节缺时间则 NULL |
| `server_leaf_der_bytes`, `server_leaf_sha256` | UInt32、Utf8 / 是 | 叶证书声明长度、原始编码摘要 |
| `server_leaf_subject`, `server_leaf_subject_status` | Utf8 / 是、否 | 叶证书主题及文本完整性 |
| `server_leaf_issuer`, `server_leaf_issuer_status` | Utf8 / 是、否 | 叶证书颁发者及文本完整性 |
| `server_leaf_not_before_unix_s`, `server_leaf_not_after_unix_s` | Int64 / 是 | 证书 UTC 有效期，不是采集时间 |
| `server_leaf_validity_status` | Utf8 / 否 | complete / invalid / unavailable |

实现前先冻结以下拥有型结构及头文件，再写测试/实现；接口沿用当前无版本后缀命名，不新增插件 IID。

| 结构 | 必须表达的契约 |
| --- | --- |
| `NpmTlsConfig` | 上述任务级开关和限额；JSON/provider 借用不跨 Open |
| `NpmTlsFingerprint` | 计算状态、可选摘要、文本状态/长度及拥有型可选文本 |
| `NpmTlsHelloFacts` | 原有事实、各 Hello 指纹及证书类型选择；不长期保留多份原始向量 |
| `NpmTlsCertificateFacts` | 上述证书状态/原因、长度、条数、时间与拥有型叶证书字段 |
| `NpmTlsHandshakeResult` | 首次/重试/最终 Hello 现有归属、一个服务端证书事实及准入标签，move 交付 |

继续每候选最多一条终态结果，revision=1/is_final=true；Certificate 完成不提前结束 TLS 1.2 观察，后续明文 fatal alert 仍可记录。
TLS 1.3 最终 ServerHello 立即收口；TLS 1.2 首个 CCS、期限、会话终结及异常边界保持现有语义，不增加“握手成功”状态。
同一个输入片段含 ServerHello+Certificate+CCS 时必须按消息顺序推进解析策略，不能先按旧阶段处理完整批次而漏掉证书。

## 提取性能与资源方案

- Hello 沿用一次受 `max_hello_bytes` 限制的组装；解析已有 body 时取借用向量视图，一次读取各列表，固定小缓冲生成十进制分隔片段，批量填充/刷新缓冲并增量更新 EVP MD5，避免每个数字字符调用 EVP。
  不用正则、stringstream 或逐项堆字符串；关闭原文保存时不创建完整规范字符串/重复向量，开启时越保存上限释放原文缓存，继续计算完整摘要与计长。
- 证书使用 uint24 长度计数状态跨片段推进；仅组装当前叶证书，受 max_leaf_certificate_bytes 约束。中间证书跳过内容，链总长/条数分别限额。
  叶证书解析一次、摘要一次，临时 X509/BIO/DER 在提取后及时释放；字段转义写入有界 sink，不先生成无界 DN 再截断。
- 长度超限在申请内容缓冲前标记并按可信长度跳过；disabled/encrypted/unsupported_type 不分配 DER 或调用 X.509。单次回调产出有界，不积攒整批证书事件。
- 新增持久状态、scratch、字符串容量、OpenSSL 临时对象及输出复制均纳入任务预算预留方案；按配置分别计费，关闭提取不预留最大证书缓冲。
  T2 用最坏输入的分配观测校准保守预留；OpenSSL 原生分配不属于 Arrow pool，必须单列，不能用 Arrow 计数代表全部内存。
- 借用字节不跨回调，Arrow 自有输出在 tracker 销毁后仍有效；资源不足使任务明确失败，不能冒充“未观察到”。正常/超限/错误/取消都释放预算。

## 主链路与查询验收

1. Open 解析配置 → 校验 flow 快照/共享流/密码算法能力 → 冻结配置与预算 → SYN 起点的共享 TCP 流 →
   首次 ClientHello 的 JA3 → HRR（可选）→ 最终 ServerHello 的 JA3S → TLS 1.2 可见叶证书或 TLS 1.3 encrypted → 原有终态边界。
2. 拥有型终态结果 → 固定 52 列 Arrow → observing DataFrame 与托管 history/latest/final → 数据字典说明 → SQL 指纹聚合/证书查询。

下面是实施后的查询验收样例；结果已写入 sqlite.local，使用任务返回的真实 final_relation（示例为 npm_tls_handshake_ipv4_final）。
运行 ID 为占位值，调查时刻显式由用户给出，不依赖测试当天时间；到期与弱配置筛选使用已输出的时间/版本/套件原始事实。

```sql
SELECT ja3, ja3s, COUNT(*) AS connections
FROM sqlite.local.npm_tls_handshake_ipv4_final
WHERE __npm_run_id = '<run_id>' AND ja3_status = 'complete'
GROUP BY ja3, ja3s
INTO dataframe.tls_fingerprints;

SELECT client_sni, server_leaf_sha256, server_leaf_subject, server_leaf_not_after_unix_s
FROM sqlite.local.npm_tls_handshake_ipv4_final
WHERE __npm_run_id = '<run_id>' AND server_certificate_status = 'complete'
  AND server_leaf_validity_status = 'complete' AND server_leaf_not_after_unix_s < 1796688000
INTO dataframe.tls_expired_certificates;
```

## Feature Task 与测试锚点

以下为独立计算的规范化黄金样例；实施测试须同时断言对应二进制 Hello 的规范文本和摘要，不能用被测实现生成期望值。

| 样例 | 规范文本 | 预期 MD5 |
| --- | --- | --- |
| JA3 | `771,4865-4866,0-10-11-43,29-23,0` | `595881fda9e862ba1cbbd4aa5ac11827` |
| JA3S | `771,4865,43-51` | `f4febc55ea12b31ae17cfb7e614afda8` |

| 任务 | 交付结果与目标价值 | 验收锚点 |
| --- | --- | --- |
| [x] T1 | 完整可见 Hello 产出确定的 JA3/JA3S，使连接特征比较可复核且原文保存独立可控。 | 配置/Open、拥有型头文件、黄金向量、GREASE/顺序/HRR、分片与文本超限 |
| [x] T2 | TLS 1.2 产出有界服务端叶证书事实并区分不可见/不完整，使证书核查不制造信任或成功结论。 | 列表定界/X.509、TLS 1.3/CCS 边界、完整/畸形/超限、预算与取消回收 |
| [x] T3 | 结果存储与数据说明完整暴露固定字段，使两地址族可按指纹、证书和显式时刻查询。 | 52 列 Schema、Arrow 所有权、真实 SQLite/Scheduler SQL、字典和运行配置快照 |
| [x] T4 | 交付可测量的资源开销与使用边界，使功能在长 Hello/证书链下仍可解释并完成受影响回归。 | 基准、Sanitizer、冻结验收清单、NPM 文档与归档 |

- T1：固定 TLS 1.2/1.3 二进制 fixture 与独立计算的文本/MD5 常量；改 GREASE 不改指纹，改列表顺序改变指纹；空扩展保留空段，畸形向量无摘要，HRR 不覆盖首次/最终语义。
  覆盖四种 fingerprint/证书开关组合、非法保存依赖、配置边界与 Open 能力不可用的原子失败；原文关闭/超限不改变摘要。
- T2：固定 DER fixture 的名称、SHA-256 与日期常量（含 2049/2050/9999、无效日期）；IPv4/IPv6、任意分片、同片段多消息、长链只缓存叶证书、字段超限与完整字段 NULL 区别。
  覆盖 TLS 1.3、HRR、无证书消息、非 X.509、客户端证书、坏列表/叶证书、每项上限、gap/EOF/超时/CCS/fatal alert，以及已提取元数据后的错误；预算不足/取消归零，ASan/UBSan 无错误。
- T3：真实插件/PCAP 贯通两地址族，配置开关均同 52 列；observing 与受管结果相等，history/latest/final 的 NULL/状态/时间/字段元数据一致；执行上述聚合和固定时刻到期查询。
- T4：同一优化级别/固定 CPU/至少三次，分别测解析与流→事务→Arrow；短/长 Hello、1/16 张链、叶证书大小、256/4096 字节分片、开关/原文模式覆盖。
  记录每握手耗时、吞吐、复制/保留字节、C++/OpenSSL/Arrow 分配、预算峰值/归零；与修改前基线对比，区分 25→52 列输出成本，不作生产容量保证。

实施时在工作台冻结具体 CMake targets、`tools/test.sh` 筛选和依赖；基础范围为 TLS 六项单测、新指纹/证书用例、NPM runtime、
家族结果/输出契约、SQLite、数据契约/语义说明及 TLS 专用 Scheduler 链路。共享 TCP/Labeling 仅在实际修改相应契约时加入回归，禁止默认全仓测试。
fixture 使用本地固定证书/PCAP，不访问真实 TLS 站点或 CA，不需要数据库/Kafka 服务；专用 Scheduler 的临时路径/资源锁走统一测试环境声明。
文档同步 `docs/npm.md` 的配置、52 字段、查询、可见性/性能与字段总数；本轮不提前改写用户文档中的当前能力。

## 完成证据

- 2026-12-08：完成现状与协议原文核查及一轮 P0/P1 契约审查，交付规格；当时尚未开始代码实现、编译、业务测试和基准。
- 文档校验通过：完成证据前 160 个非空行、4 个一级任务、27 个新增字段/52 列目标，配置 JSON、黄金 MD5、查询结构、本地链接、围栏及 diff 均通过。
  Backlog 仅补本 Feature 规格链接，状态保持待办；证据在 `evidence/npm-tls-security-metadata/spec-validation.json`，Git 忽略、不入库。

- 2026-12-08 T1：严格配置与拥有型结构、增量规范文本/MD5、GREASE/顺序/HRR/原文模式完成；黄金 JA3/JA3S 常量通过。Open 实测缺少 provider 时原子失败且不改写 Schema。
- T2：分片 uint24 列表、只缓存首项 DER、精确 X.509 解码/原始 SHA-256、bounded RFC2253 输出、UTC 秒与无效日期完成；同片段 SH/Certificate/CCS、TLS 1.3、非 X.509、缺口/超时/EOF/fatal alert、重复证书与取消预算已覆盖。32×DER 的原生临时预算经大叶与大量名称项实测校准。
- T3：两族固定 52 列，Arrow 拥有字符串；真实双栈 PCAP/Labeling/NPM/Scheduler/SQLite 覆盖四种开关和原文模式，history/latest/final 新 27 字段逐值/NULL 对照，执行 JA3/JA3S 聚合和固定调查时刻到期查询。运行配置与完整字典、字节/秒/纳秒语义同步。
- T4：修改前基线 13 个源码文件已与提交 `82be82d429e1b83805fbf0894518017f34a353fb` 逐文件核对；GCC 13.3/O3、CPU 0、OpenSSL 3.0.13/Arrow 22.0.0，7 负载、当前 6 模式、解析/完整链路，84 个当前样本和 14 个基线样本各运行三次。所有 Abort 预算归零，双关闭 OpenSSL 零分配，全部测量峰值低于配置预留；方法和限制已写入 `docs/npm.md`。
- 最终构建：工作台冻结的 16 个业务测试 target（含现有协议说明流水线宿主）全部编译通过；未执行无筛选仓库全量测试。
- 最终标准验收：`tools/test.sh all --filter '^(test_npm_tls_.*|test_npm_basic|test_npm_family_(result|output)_contract|test_npm_protocol_(contract|semantics_pipeline)|test_npm_result_(sqlite|semantics)|test_npm_data_contract|test_scheduler_tls)$' --jobs 1`，运行 `20261208T103646Z-769bd251`：21 选中/21 执行/21 通过（16 业务、5 fixture），失败/跳过/未执行均为 0。依赖仅本机临时受管 SQLite/PCAP/真实插件，无外部数据库/Kafka。
- 五项独立 ASan/UBSan/LeakSanitizer（hello/framer/handshake/certificate/result_encoder）全部通过；29 个新增/修改 C++ 文件格式及版权头通过，JSON/52 字段文档/链接/围栏与 git diff 检查通过；仅本 Feature diff 一轮 P0/P1 审查无阻塞项。
- 本地缓存（未入库）：`evidence/npm-tls-security-metadata/` 的完整切片工作台、构建/验收/Sanitizer 日志、源文件/产物摘要、原始基准与汇总；标准 runner 证据在 `evidence/test-environment/20261208T103646Z-769bd251/`。早期错误选择/测试断言/构建检查点保留，最终完整清单已修复后通过；不将环境跳过计入通过。
- 使用说明：`docs/npm.md` 已更新配置、52 字段/54 物理列/55 公开视图列、显式时间查询、可见性与资源性能；愿景和需求池同步。未提交或推送代码。
