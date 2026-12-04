# Feature：面向 Agent 的来源发现与关联证据（agent-source-correlation）

状态：`[x]` 已完成并归档；优先级 P1；创建日期：2026-12-03。
所属[诊断 Epic](../specs/epic-llm-skill-diagnosis.md)：F6；依赖已交付的 F1 受控数据接入、F2 证据保存和通道说明。
后续消费者：[F7 持续调查](feat-diagnosis-investigation.md)、[F8 诊断工作台](../specs/feat-diagnosis-agent-experience.md)；普通 HTTP/MCP 客户端也可独立使用。

## 业务意图与 Non-Goals

让面对多表问题的程序和 Agent 从已授权数据域发现来源、读取真实关联说明并执行有界关联，获得能保存和复核的证据；
用户无需预先知道具体表名，也不再把一张 DNS 表和运行批次当作通用接入前提。

- 不建设企业权限平台、知识图谱、通用联邦 SQL 优化器或无限量跨库 JOIN；不接受任意 SQL/代码执行。
- 不增加网络采集、协议指标或自动业务修复；缺少来源、字段或语义时明确返回缺口。
- 不重建字典、计算引擎和证据存储；复用 F1 的主体/预算/操作身份、现有元数据和 F2 保存接口。
- 不把原型中的应用、表名、指标、三个来源或预设根因固化为产品规则。
- 只维护当前契约；共享结构调整同步 HTTP/MCP、Agent、产物服务、客户端、测试及文档。

## 核查依据与最小边界

当前 F1 已按部署策略枚举来源并进行真实权限核验，但 query 只接一个来源，derive_result 只计算一个结果；
Agent 又要求每个 context scope 含 source_ref/npm_run_id，并拒绝描述范围之外的来源。
本 Feature 交付数据侧可复用能力；取消 Agent 的单表前提及关注点模型由 F7 负责。

首期把每个已认证主体已有 F1 grant 集合呈现为一个服务端数据域，域名由部署配置提供；不凭前端字符串创建权限。
不同主体仍隔离；没有多个已配置域时，界面自动采用唯一域，不展示原型中的虚构环境选项。
已有策略筛选始终由 F1 执行；运行批次、观测域、实体键和时间约束按具体来源语义处理，不作为所有表的必填字段。

## 核心数据与公共契约

以下是编码前的最小接口；正式 JSON Schema 与工具声明在 T1 输出，字段含义由本 Feature 唯一维护。

```ts
interface AccessDomain { domain_id: string; label: string; catalog_revision: string }
interface SourceRelation {
  left: SourceRef; right: SourceRef;
  keys: Array<{ left_field_id: string; right_field_id: string }>;
  cardinality: 'one_to_one' | 'many_to_one' | 'one_to_many' | 'many_to_many' | 'unknown';
  constraints: Array<{ side: 'left' | 'right'; entity: object; field_map: Record<string,string> }>;
  description_refs: Array<{ side: 'left' | 'right'; basis: object }>;
}
interface CorrelationRequest {
  request_id: string; left_result_ref: string; right_result_ref: string;
  operation: 'inner_join' | 'left_join' | 'compare';
  keys: Array<{ left_field_id: string; right_field_id: string }>;
  projection: Array<{ side: 'left' | 'right'; field_id: string; as: string }>;
  max_rows?: number; max_bytes?: number; timeout_ms?: number;
}
interface CorrelationBasis {
  inputs: Array<{ result_ref: string; content_sha256: string; basis: object; source_refs: SourceRef[]; description_refs: object[] }>;
  operation: object; input_rows: number[]; output_rows: number;
  unmatched_rows: number[]; complete: boolean;
}
```

| 接口/对象 | 当前契约要求 |
| --- | --- |
| `list_access_domains` | 仅返回当前认证主体可用的域；不返回凭证，不以请求中的 principal 选择身份。 |
| `list_sources` / `describe_source` | 按已选授权域发现并分页读取来源；关系目标先核验权限，未获准目标不泄漏字段或数据；每次真实执行仍重新授权。 |
| `SourceRelation` | 复用说明中的真实关系和修订；没有说明的候选关系必须标注为待核对，不能仅凭同名字段认定可关联。 |
| `correlate_results` | 两个同主体、完整、仍可读取的受控结果做等值关联或同口径比较；支持派生结果继续关联，形成多来源链。 |
| `OperationStatus` / `ResultRef` | 沿用持久请求身份、取消、预算与读取租约；提交返回 queued/running 不代表完成。 |
| `CorrelationBasis` / F2 Evidence | 保存实际输入、查询、来源/说明修订、转换、匹配覆盖和完整性；关联结果不能伪装成单表来源。 |

- 时间窗口关联首期采用显式时间桶后的等值键，转换须记录单位、时区和粒度；不暗中采用最近时间匹配。
- `describe_source` 的 `relation_state` 为 unknown/declared/partial/not_applicable；只将当前有效字典关系映射到已授权来源的 fN 字段。constraints 保留两侧实体声明和字典字段到 fN 的映射，description_refs 保留当时 basis；当前字典未声明基数，因此返回 unknown。目标不可访问或精确修订不匹配时不透露目标字段，保留未解析状态。
- NPM 关联须纳入说明要求的运行、观测域、协议和实体身份；只按 dns_id、IP 或同名列关联不足以成立。
- NULL 键不匹配；保留合法重复关系及其基数，不隐式去重或把多对多膨胀隐藏在聚合中。
- compare 为同键全外比较视图，保留双方投影和 both/left_only/right_only 匹配状态；差值、比率及时间桶须显式计算，不在比较时暗中推断。
- 输出使用独立的 fN 字段和 field_lineage；basis 保存每个输入 result_ref/摘要及当时的 basis，串联不压成单一 source。max_bytes 限制输入与输出编码数据总量，内核内存随有界行数/字段数增长。
- 类型、单位、时间或关联约束不成立时给出结构化原因；缺失语义保持未知，不使用模型猜测替代校验。
- 输入不完整/截断、结果已过期或预算不足时失败，并给出缩小范围/先聚合建议；不得返回看似完整的关联结论。
- 输入读取、计算和输出共用有界预算；不在浏览器合并数据，不绕过 F1 直连库；串联关联继续保留全部输入来源。
- F2 保存后的关联证据能够在输入临时结果过期后独立重读、探索、选区及导出。

## 主链路

1. **发现并关联**：已认证客户端取得域 → 分页发现来源 → 描述字段/关系 → 确定实体键、时间及运行约束 → 分来源查询 → correlate_results → 核对真实完成状态与完整性 → F2 保存关联证据。
2. **复核与失败**：读取证据中的全部输入/转换依据 → 检查匹配覆盖及未匹配项；遇到权限撤回、截断、歧义关联或过期输入时明确停止对应操作，已有证据继续按产物权限读取。

## Feature Task

- [x] **T1：交付按主体隔离的数据域与来源关系契约，使客户端无需选定一张表即可发现可用调查数据。**
  验收：唯一域可直接进入；目录分页完整；非 DNS 来源无需 npm_run_id；域/来源越权拒绝且无元数据泄漏；当前 Schema、调用方和说明同步。
- [x] **T2：交付受控结果的有界关联与比较，使多表证据可计算、可取消且不会因截断或错误键产生伪结论。**
  验收：两输入 inner/left 等值关联与比较、三来源串联、NULL/重复键/未匹配/时间粒度、完整性与预算；请求重试不重复执行，取消和未知状态可核对。
- [x] **T3：交付关联证据的完整来源链，使来源变化或输入过期后仍能复核、选择和导出调查依据。**
  验收：F2 保存/重读保留全部输入和修订；关联选区能追溯字段角色，不能错误压回单表筛选；MD/PDF 与只读探索保持同一证据内容。
- [x] **T4：交付真实服务与普通客户端验收，使能力可以被内外 Agent 复用并界定实际支持边界。**
  验收：HTTP/MCP 走真实 F1/F2 完成三来源案例及非 NPM 案例；失败场景不跳过；当前文档/打包/依赖声明同步。

## 验收矩阵与依赖

| 场景 | 机器可核对的结果 |
| --- | --- |
| 发现与权限 | 两主体授权目录不同；不可访问来源不可描述/查询/关联；执行前撤权失败；无需指定表或 DNS 批次即可开始发现。 |
| 三来源调查 | 隔离 fixture 的事务、链路、实体归属通过明确键关联；行数、覆盖率、数值和 lineage 与独立 SQL 基准一致。 |
| 非 DNS 数据 | 具备真实字段说明的普通表/DataFrame 完成关联，不要求 NPM 字段或 DNS Skill。 |
| 关联语义 | 跨运行相同实体编号不误配；NULL、重复键、多对多、单位不一致、缺关系/时间口径均有确定预期。 |
| 资源与生命周期 | 超行/字节/时间预算、输入截断/过期、取消、重试和重启核对均不冒充成功或重复保存。 |
| 稳定证据 | 输入过期后证据仍可读；历史说明修订不被当前元数据替换；导出和探索与保存值一致。 |

- 标准入口：`tools/test.sh unit|integration --filter '<本 Task 冻结的精确用例>'`；具体 targets、命令、夹具和依赖在每个工作台切片冻结。
- 必需回归域：F1 来源/执行/状态与 MCP 契约；受改动影响的 F2 保存/读取/选区/导出；共享字段说明的实际消费者。
- 真实执行使用隔离 SQLite/DataFrame 及现有 HTTP/MCP/F2 服务；关联能力不自动扩大为所有数据库后端矩阵。
- 无模型调用依赖；不以浏览器模拟数值作为通过证据。证据存于 `evidence/agent-source-correlation/`，不入库。
- 共享证据格式若涉及已有数据整理，先备份并一次性转换，核对数量与引用；不自动清空用户产物，不保留旧格式运行分支。

## 完成证据

- 2026-12-04 T1：数据域与关系测试均先在旧实现红灯；真实 DataFrame/字典服务验证复合键到 fN 的映射、未授权目标及引用上下文无泄漏、精确修订变化不误连。HTTP/MCP 与既有来源/查询/DataFrame 回归 run `20261204T023051Z-5d9026bf` 为 5 业务+5 环境检查，10/10 全绿，零跳过。标准构建、格式及 JSON Schema 检查通过，交付 Schema 与源码摘要一致；日志在本地 `evidence/agent-source-correlation/`。
- 2026-12-04 T2：内核与独立 SQLite SQL 基准核对 inner/left/full 比较、复合键/NULL/重复/大整数、预算及取消；真实 HTTP 三表串联与输入树/来源清单一致。run `20261204T025527Z-459655f2` 为关联内核/运行时/权限/DataFrame/F2 既有保存共 5 业务+5 环境检查，10/10 全绿；store 恢复 run `20261204T025612Z-55135fc9` 1/1 全绿，零跳过。覆盖稳定重试/冲突、跨主体、限行不完整、过期、撤权、在途取消与重启；字段单位/时间冲突由内核验证。源码/交付 Schema 一致，当前 15 工具 Schema 和格式检查通过。
- 2026-12-04 T3：真实 F1/F2 关联与关联后比例计算可保存、选区及重读；完整输入依据和字段 lineage 受内容摘要保护，过期/删除来源/重启后保持不变。保存/存储 run `20261204T030359Z-961e8e17` 4/4；计算/保存/阅读模型/浏览器在 run `20261204T031216Z-2ec8098c` 通过；该轮导出夹具遗漏 description 的失败经修正后，run `20261204T031331Z-f8029204` 2/2 全绿（真实 MD/PDF/离线附件）。只读探索 run `20261204T031513Z-9690dfc6` 2/2 全绿，关联选区不会自动变为单表过滤。全部必需用例已通过且零跳过；格式/构建通过，证据在本地 `evidence/agent-source-correlation/reader-*`。
- 2026-12-04 T4/Feature：真实 MCP 普通客户端对 sales/customers/regions 分别查询、两次关联，行值与独立 SQLite SQL 多重集一致；保存/选区/Markdown 包保留完整输入树，重启适配器重读相同证据，HTTP/MCP 重试使用同一操作身份。最终 run `20261204T031728Z-3c0fc75c` 为 MCP、来源/关系/权限/DataFrame、关联内核和真实执行共 7 业务+7 环境检查，14/14 全绿、零跳过。F2 完整清单见 T3；存储生命周期见 T2。标准构建成功，15+12 工具 Schema/发布副本摘要、Python Ruff/C++/JS 格式及 diff 检查通过。F6 全部任务完成；Agent/正式页面由 F7/F8 后续交付，不将该数据验收表述为新 Agent 已完成。
