# FlowSQL 产品需求池

本文件只记录 Feature 级目标，不记录实施拆分、迭代安排或验收细节。每个 Feature 的契约、非目标、主链路和原子任务分别放在对应规格文件中。

状态约定：`[ ]` 待办（含已立项、未实施），`[-]` 进行中，`[x]` 已完成。

## 目录

- [FlowSQL 产品需求池](#flowsql-产品需求池)
  - [目录](#目录)
  - [待办 Feature](#待办-feature)
  - [已完成能力](#已完成能力)
    - [框架、插件与服务](#框架插件与服务)
    - [任务、通道与 Web 管理](#任务通道与-web-管理)
    - [数据标准、字典与说明](#数据标准字典与说明)
    - [数据探索与可视化](#数据探索与可视化)
    - [智能化分析与诊断](#智能化分析与诊断)
    - [流量采集与报文处理](#流量采集与报文处理)
    - [NPM 分析与结果管理](#npm-分析与结果管理)
    - [基线分析与预测](#基线分析与预测)
    - [Kafka 接入与发布](#kafka-接入与发布)
  - [长远规划](#长远规划)

---

## 待办 Feature

[中期评估](midterm-assessment.md#L1203)对应的 15 项主线中，DataFrame 过滤一致性、SQLite 查询结果类型保真、数据库原生查询边界、数据库普通聚合源端执行、算子执行与恢复策略声明、托管数据集元数据、数据集发布进度契约和数据流执行前预览已完成。剩余 7 项从数据库间有界批量传输到检查点恢复补强数据流能力。具体前置关系见各规格。另两项列入[长远规划](#长远规划)。

| 状态 | Feature | 优先级 | 目标 | 规格 |
| --- | --- | --- | --- | --- |
| [x] | 数据库间有界批量传输 (`database-batch-transfer`) | P2 | 让用户在 SQLite、MySQL、PostgreSQL 和 ClickHouse 之间搬运大表时，按包含两端驱动缓冲的内存预算持续读写，遇到慢目标、取消或失败时能核对已确认、已回滚、未发送和结果未知的范围。 | [归档](archive/feat-database-batch-transfer.md) |
| [ ] | 窗口后算子组合 (`stream-window-pipeline`) | P2 | 让实时指标用户将封窗结果直接交给相容的无状态逐批算子，保留窗口身份和状态，变换与交付失败时可核对未确认范围。 | [规格](specs/feat-stream-window-pipeline.md) |
| [ ] | 实时窗口直接写库 (`window-database-sink`) | P2 | 让需要持久化窗口指标的用户直接向数据库表交付结果，无需中间 Topic，写入未确认时可定位受影响范围。 | [规格](specs/feat-window-database-sink.md) |
| [ ] | 非网络指标持续消费 (`published-metrics-poll`) | P2 | 让已有可靠发布依据的非网络指标生产者接入持续基线分析，消费端可按完整时间桶续算，接入时无需修改调度器、公共数据库逻辑或基线算法。 | [规格](specs/feat-published-metrics-poll.md) |
| [ ] | 活动窗口检查点恢复 (`window-checkpoint-recovery`) | P2 | 让持续计算用户在中断后核验输入位点、未封窗状态与输出确认，能证明连续时续算，证据不足时保留待核对原因。 | [规格](specs/feat-window-checkpoint-recovery.md) |
| [ ] | 规则检测与告警闭环 (`rule-detection-alerting`) | P2 | 让持续关注网络性能与安全异常的用户，将已有协议事实、统计或基线结果转化为可复用的检测条件与可追溯告警，并交付给使用者或外部系统，减少反复人工查询；当前聚焦检测、告警与结果交付的能力目标，后续再明确规则体系、告警生命周期、通知方式及集成范围。 | 待明确后创建 |
| [ ] | 原始报文保存与调查 (`packet-evidence-investigation`) | P2 | 让网络调查用户能够从分析结果定位相关原始报文，复核会话与协议事实并取得调查所需证据；首期围绕已有 PCAP 与分析结果建立来源关联、按条件检索、证据回溯及导出路径，明确原始数据未保留、缺失或过期时的可用边界；实时滚动留包与存储策略后续作为独立能力规划。 | 待创建 |

---

## 已完成能力

按交付能力分类查阅，已完成 Feature 的规格归档至 `tasks/archive/`。

### 框架、插件与服务

| 状态 | Feature | 优先级 | 目标 | 归档规格 |
| --- | --- | --- | --- | --- |
| [x] | 算子执行与恢复策略声明 (`operator-execution-policy`) | P1 | 让多实体或持续算子的作者独立声明输出约束和恢复依据，调度器无需识别算子名称即可一致地校验、启动和恢复任务。 | [归档](archive/feat-operator-execution-policy.md) |
| [x] | C++ 框架核心 (`framework-core`) | P0 | 提供插件式进程框架、统一数据接口和批处理 Pipeline。 | [归档](archive/feat-framework-core.md) |
| [x] | 产品版本与构建信息 (`product-version`) | P1 | 让构建、交付和故障排查人员能够准确识别正在使用的产品版本与源码身份，统一 Web、命令行和交付产物的版本展示与查询，并在发布前核对版本、源码与打包产物一致，避免旧产物被误标为新版本。 | [归档](archive/feat-product-version.md) |
| [x] | 路由与服务对等化 (`routing-services`) | P1 | 统一插件路由、错误映射和跨进程服务调用边界。 | [归档](archive/feat-routing-services.md) |
| [x] | 通道与算子目录 (`operator-catalog`) | P1 | 建立通道、算子元信息和激活状态的统一目录与唯一真相。 | [归档](archive/feat-operator-catalog.md) |
| [x] | C++ 算子插件 (`cpp-operators`) | P1 | 支持 C++ 算子插件独立编译、动态激活、去激活和安全卸载。 | [归档](archive/feat-cpp-operators.md) |
| [x] | C++ 算子源码目录归位 (`operator-source-layout`) | P1 | 建立独立的 C++ 业务算子源码根目录，将 `npm_basic` 与通用能力插件分离，同时保持内置算子和运行时契约不变。 | [归档](archive/feat-operator-source-layout.md) |
| [x] | 内置 Python 算子自动部署 (`builtin-python-operators`) | P1 | 让部署 Worker 的用户无需上传源码、执行专用安装器或逐项激活，即可使用随包交付的标准 Python 算子；首次自动注册激活、内置源码只读、重启保留停用选择，自定义算子继续独立管理。 | [规格](archive/feat-builtin-python-operators.md) |
| [x] | 数据库平台 (`database-platform`) | P0 | 提供数据库插件、驱动、连接池、多数据库读写和 SQL 过滤闭环。 | [归档](archive/feat-database-platform.md) |
| [x] | 测试环境可重复执行与预防约束 (`test-environment`) | P1 | 面向本地开发、WSL/Docker 及后续任务的数据库与 Kafka 回归，预防连接/认证配置分散、依赖准备遗漏、网络路径不确定和环境失败误计通过；交付统一运行时配置、数据库/Kafka 及必要身份服务的隔离夹具、执行前真实连接认证与依赖预检、一致的测试入口和新测试接入规则，使新终端及重复执行无需手工拼接配置，所需依赖不可用时有界失败并准确归因，完整验收可证明全部必需用例实际执行，并区分 Kafka 元数据验证与实际读写权限。 | [归档](archive/feat-test-environment.md) |
| [x] | 当前实现统一与兼容冗余清理 (`current-implementation-cleanup`) | P1 | 面向产品尚未上线阶段的开发与维护者，消除旧接口、旧格式兼容分支及自有版本命名造成的重复维护，让实现、调用方、测试和文档统一使用当前契约；保留产品版本与构建发布身份，既有数据经备份和一次性整理后继续可查询、可恢复。 | [规格](archive/feat-current-implementation-cleanup.md) |

### 任务、通道与 Web 管理

| 状态 | Feature | 优先级 | 目标 | 归档规格 |
| --- | --- | --- | --- | --- |
| [x] | FlowSQL 产品全景宣传片 (`product-overview-film`) | P2 | 让首次评估 FlowSQL 的数据工程师和网络运维人员在约 110 秒内看清平台能做什么，能把通道、算子和 SQL 任务对应到持续运行的网络性能分析，并知道如何探索结果、核对智能诊断的依据。 | [归档](archive/feat-product-overview-film.md) |
| [x] | 长期任务管理 (`durable-task-lifecycle`) | P2 | 让持续采集与分析的用户将单条持续运行的 SQL 保存为具名任务，手动启动、停止、取消或重新运行，服务重启后仍能管理同一任务并核对历次运行的配置和结果。 | [归档](archive/feat-durable-task-lifecycle.md) |
| [x] | 长期任务自动启动与故障恢复 (`durable-task-recovery`) | P2 | 让无人值守部署按用户意愿在服务重启后自动启动长期任务，对可恢复故障有限重试。用户能核对续算依据、数据缺口和重复处理风险，无法安全恢复时由用户决定下一步。依赖长期任务管理。 | [归档](archive/feat-durable-task-recovery.md) |
| [x] | SQL 跨通道聚合与时间窗口（有限数据） (`sql-aggregation-windows`) | P2 | 让分析用户在 DataFrame 和四种数据库单表之间复用分组、聚合与固定时间窗口定义，得到可比较、可重读的指标，明确时间、空值和输入结束口径，保留等价的源端计算能力。 | [归档](archive/feat-sql-aggregation-windows.md) |
| [x] | SQL 结构化流时间窗口 (`sql-stream-windows`) | P2 | 让持续监测 Kafka 结构化事件的用户复用有限查询的指标定义，逐窗接收可核对的分析结果，区分事件时间封窗和停止时的未完成窗口，掌握迟到、位点确认及部分交付的影响。依赖 `sql-aggregation-windows`。 | [归档](archive/feat-sql-stream-windows.md) |
| [x] | DataFrame 启动恢复优化 (`dataframe-lazy-loading`) | P1 | 让持久化 DataFrame 数量多、数据量大的部署避免在进程启动和目录查询时全量读取 CSV；交付快速可用的服务与通道目录、首次访问时按需加载的数据，以及一致的并发读取、探索快照和通道管理行为。 | [归档](archive/feat-dataframe-lazy-loading.md) |
| [x] | Python 算子与 Web 管理 (`python-web`) | P0 | 打通 C++ 与 Python 算子桥接，并提供算子、任务和通道的 Web 管理入口。 | [归档](archive/feat-python-web.md) |
| [x] | Web 控制台 (`web-console`) | P1 | 提供可操作的任务、通道和系统状态管理界面。 | [归档](archive/feat-web-console.md) |
| [x] | Web 页面统一整改 (`web-ui-consistency`) | P1 | 让使用管理控制台、SQL、探索、诊断和报告的用户，在全部现有页面及独立、嵌入入口中获得简洁一致的操作体验；消除补充信息常驻挤占、控件不齐与同类操作分散的问题，保留必要目标内容、功能和操作上下文，补充信息按需查看，统一明暗主题并完成全部页面的浏览器验收后整体交付。 | [规格](archive/feat-web-ui-consistency.md) |
| [x] | Pipeline 与异步任务 (`pipeline-async`) | P1 | 支持多算子编排、异步执行、取消、超时和结构化诊断。 | [归档](archive/feat-pipeline-async.md) |
| [x] | 流式运行时 (`stream-runtime`) | P2 | 提供流式通道、流式算子、共享 source 和 Group DAG 执行能力。 | [归档](archive/feat-stream-runtime.md) |
| [x] | FlowSQL 阶段化过滤管线 (`stage-filter-pipeline`) | P0 | 支持 source 与每级 operator 输出的类型化 WHERE，以 Arrow 统一执行并允许 channel/operator 做精确谓词下推。 | [归档](archive/feat-stage-filter-pipeline.md) |
| [x] | DataFrame 过滤一致性 (`dataframe-filter-consistency`) | P0 | 让查询明细和汇总的用户对同一条件得到相同的命中行，无法完整执行的条件明确失败，防止静默多算或漏算。 | [归档](archive/feat-dataframe-filter-consistency.md) |
| [x] | SQLite 查询结果类型保真 (`sqlite-result-types`) | P1 | 让继续分析 SQLite 查询结果的用户保留表达式的实际数值类型，均值可直接参与后续计算，无法确定的类型有明确说明。 | [归档](archive/feat-sqlite-result-types.md) |
| [x] | 数据库原生查询边界 (`database-native-query`) | P1 | 让查询已登记数据库的用户使用源库支持的表达式，正常空白、别名和引号不改变执行结果，仍能将结果交给后续阶段。 | [归档](archive/feat-database-native-query.md) |
| [x] | 数据库普通聚合源端执行 (`database-aggregate-routing`) | P1 | 让单库汇总用户只取回源库计算的结果，减少明细搬运，并能区分数据库与跨来源统一计算的口径。 | [归档](archive/feat-database-aggregate-routing.md) |
| [x] | 有限聚合直连算子 (`finite-aggregate-pipeline`) | P2 | 让分析者一次提交即可将 DataFrame 聚合或有限固定窗口的汇总结果交给相容算子，避免重复读取明细和管理中间通道，结果与分步执行一致。 | [归档](archive/feat-finite-aggregate-pipeline.md) |
| [x] | 实时窗口通用化 (`stream-window-core`) | P2 | 让能提供分区进度的实时来源复用事件时间窗口，无需在解析器、调度器或窗口计算中增加来源专属判断，封窗结果和来源确认可核对。 | [归档](archive/feat-stream-window-core.md) |
| [x] | 数据流执行前预览 (`flow-execution-preview`) | P2 | 让工作台用户在提交前核对计算位置、数据搬运、阶段结构和恢复限制，识别会读取明细或占用整表内存的任务。 | [归档](archive/feat-flow-execution-preview.md) |
| [x] | 流式算子时间驱动 (`stream-time-drive`) | P0 | 让实时有状态算子在暂时无包、持续繁忙及输出背压期间仍能获得版本化时间通知并按期维护；正常 EOF 单次终结且错误/取消不伪装成 EOF，使 `npm.basic` 可按最早截止时间驱动同一任务内全部已启用模块而不受当前观察结果影响。 | [归档](archive/feat-stream-time-drive.md) |
| [x] | 配置资源通道 (`config-channel`) | P1 | 让需要跨任务复用静态规则、映射或字典的用户和算子不再绑定各自的本地配置目录；交付 JSON/YAML/XML 文件上传、具名配置通道、永久保存、重启恢复和不可变递增版本，消费者可用 `config.<name>@<revision>` 精确取得带格式、业务 Schema 与内容摘要的只读快照；不把配置通道作为普通 SQL 数据面或密钥管理系统。 | [归档](archive/feat-config-channel.md) |
| [x] | SQL 统一采集、分析与输出指引 (`sql-workflow-guidance`) | P1 | 让使用 SQL 构建采集、分析和输出流程的用户，能够依据与当前实现一致的能力说明发现可用通道与算子、选择执行入口并编写可运行语句；以现有 SELECT … USING … THEN … INTO … 语法更新愿景，补齐能力发现、示例与执行边界说明，避免旧语法和实际行为不一致造成误用。 | [归档](archive/feat-sql-workflow-guidance.md) |

### 数据标准、字典与说明

标准、字典、通道与算子契约及就地阅读能力已经交付；责任边界见[数据语义 Epic](specs/epic-data-semantics-dictionary.md)。NPM 领域内容列在“NPM 分析与结果管理”。

| 状态 | Feature | 优先级 | 目标 | 归档规格 |
| --- | --- | --- | --- | --- |
| [x] | 托管数据集元数据 (`managed-dataset-metadata`) | P1 | 让查询托管结果的用户在生产任务停止后仍可核对字段结构、实体和来源，新增专业算子无需修改数据库通道的识别逻辑。 | [归档](archive/feat-managed-dataset-metadata.md) |
| [x] | 数据集发布进度契约 (`published-dataset-progress`) | P1 | 让数据生产者按自身规则证明已提交的范围，下游可核验可读历史和完整时间桶，接入新生产者无需修改数据库通道。 | [归档](archive/feat-published-dataset-progress.md) |
| [x] | 标准与字典管理 (`data-semantics-registry`) | P1 | 让数据维护者和程序调用方集中创建、查询、补充与复用数据标准和字典，获得持久化、精确版本、历史及引用关系可追溯的统一定义；交付统一管理页面和符合 JSON Schema / OpenAPI 的 HTTP 契约，使人工编辑与程序读取使用同一份内容。 | [规格](archive/feat-data-semantics-registry.md)；[拆分边界](specs/epic-data-semantics-dictionary.md#data-semantics-registry) |
| [x] | 通道数据字典生成与绑定 (`channel-data-dictionary`) | P1 | 让接入 Kafka 结构化数据、CSV/DataFrame 和已有数据库表的用户，从实际字段配置或结构自动获得默认字典，并能补充语义、引用标准及按数据集绑定版本；结构变化时保留人工说明并显式核验差异，减少重复填写和错误沿用。 | [规格](archive/feat-channel-data-dictionary.md)；[拆分边界](specs/epic-data-semantics-dictionary.md#channel-data-dictionary) |
| [x] | 算子输入输出契约 (`operator-data-contract`) | P1 | 让内置及扩展算子的作者和使用者明确输入要求、参数影响与输出含义，通过注册或上传携带契约、调用时绑定字段角色及已声明的转换规则产生结果字典；输出版本可追溯，无法推导的语义明确保留为未知，避免中间数据失去含义。 | [规格](archive/feat-operator-data-contract.md)；[拆分边界](specs/epic-data-semantics-dictionary.md#operator-data-contract) |
| [x] | 通道与算子说明管理 (`metadata-description-query`) | P1 | 让使用者在具体通道实例上直接查看和补充数据说明、在具体算子上查看契约和维护调用说明，未来模型通过同一结构化接口发现对象并正确调用；移除独立“标准与字典”主导航，系统处理内部字典与绑定，复用已有执行契约和版本依据，使日常使用无需建立标准或手填内部身份。 | [规格](archive/feat-metadata-description-query.md) |
| [x] | 通道说明配置重构与精简 (`channel-description-refinement`) | P1 | 让维护数据库表、DataFrame 和结构化 Kafka 通道说明的用户，以紧凑字段表填写说明、必要单位、时间解释和可选关联，消除高级状态与来源表单的填写负担；系统维护内部映射并保留既有语义与精确版本，使未来程序和模型能读取明确的时间与关联信息，暂不包含复杂指标自动计算。 | [规格](archive/feat-channel-description-refinement.md) |
| [x] | 通道说明默认初始化 (`channel-description-default-initialization`) | P1 | 让配置通道字段关联的用户直接选择已知结构目标，系统建立默认说明并提供精确目标字段；已有关联优先展示管理列表，字段设置和辅助说明分别对齐，减少页面切换及误操作。 | [规格](archive/feat-channel-description-default-initialization.md) |
| [x] | 算子契约说明重构与精简 (`operator-description-refinement`) | P1 | 让 Python、内置及 C++ 算子的使用者和未来模型依据与真实实现核对后的契约，通过同一精简接口理解用途、输入、参数、输出、限制与示例，并在简洁页面直接维护说明；纠正有证据的声明错误，完整机器契约与本地文字分别保存，复杂规则按需读取、未知保持明确，Python 源码在前、契约入口在后，本次重构不要求向后兼容。 | [规格](archive/feat-operator-description-refinement.md) |
| [x] | 静态说明读取与展示优化 (`data-semantics-read-optimization`) | P1 | 让频繁阅读标准、字典和算子契约的用户、任务执行器及未来模型调用方，快速取得静态定义与同版本局部说明，消除小摘要因反复处理大契约造成的秒级等待并降低任务准备开销；通过通用分层页面完整展示字段、参数、条件和关联，提供对象内 JSON 下载，保留实时来源核验、人工补充与精确历史，使程序读取和日常阅读共用可靠内容。 | [归档](archive/feat-data-semantics-read-optimization.md)；[责任边界](specs/epic-data-semantics-dictionary.md#data-semantics-read-optimization) |
| [x] | 工作台与探索中的说明增强 (`data-semantics-consumption`) | P1 | 让频繁编写 SQL、查询及绘图的用户在使用数据时就地查阅说明，减少页面切换；复用对象描述接口提供同步 DESC 快捷查询、结果/探索字段说明及可追溯的已支持来源关系，未知表达式保持未知；作为独立体验增强，不作为普通程序或模型调用的前置条件。 | [归档](archive/feat-data-semantics-consumption.md)；[拆分边界](specs/epic-data-semantics-dictionary.md#data-semantics-consumption) |
| [x] | 统一说明 JSON 阅读窗口 (`data-semantics-json-reading`) | P1 | 让工作台与探索用户在独立弹框中阅读、复制和下载完整说明，将状态、未知属性、字段及精确依据统一为有语法高亮的 JSON，消除页面纵向铺陈和阅读割裂。 | [归档](archive/feat-data-semantics-json-reading.md) |

### 数据探索与可视化

| 状态 | Feature | 优先级 | 目标 | 归档规格 |
| --- | --- | --- | --- | --- |
| [x] | SQL 任务结果快照与图表展示 (`sql-task-result-visualization`) | P2 | 让执行有限 SQL 分析的用户在同一工作台直接阅读图表、数据与说明，并在同步、异步及历史查看时取得同一次分析的依据；交付按执行实例保存的结果集合、分页读取、算子预设与普通查询按字段绘图、明细联动，以及按现有授权显式保存为报告的能力，使来源替换或服务重启后结果仍可复核，不包含持续流实时图表或通用 BI 编辑器。 | [归档](archive/feat-sql-task-result-visualization.md) |
| [x] | 标准统计与探索算子库 (`statistical-exploration-operators`) | P2 | 让通过 SQL 分析流量指标和业务表的用户，直接复用描述统计、分布、相关、检验及机器学习探索方法，减少重复编写 Python 和手工配图；依赖任务结果快照与图表展示，交付可发现、可配置、可编排的生产算子及配套默认图表、可追查明细、明确统计口径和适用条件，算法覆盖在规格中冻结，不包含通用模型训练与部署生命周期。 | [规格](archive/feat-statistical-exploration-operators.md) |
| [x] | 基础探索与 Web 入口（SQLite，`visualization-database`） | P1 | 让需要探索 SQLite 数据表的用户，从现有 Web 顶栏“数据探索”进入独立、轻量的 Graphic Walker 工作区，使用过滤、分组和基础聚合观察柱状、折线及散点图；SQLite 原生 SQL 计算，查询有界且可取消，工作区也可直接访问并独立运行。 | [规格](archive/feat-visualization-database.md) |
| [x] | 多数据库探索兼容 (`visualization-database-connectors`) | P1 | 让 MySQL、PostgreSQL、ClickHouse 用户在同一工作区直接探索已有数据库表，获得与 SQLite 基础探索一致且可解释的核心统计能力；依赖 visualization-database，查询使用各源库原生 SQL，并保持类型、只读访问、取消及资源回收保证。 | [规格](archive/feat-visualization-database-connectors.md) |
| [x] | 数据库探索体验优化 (`visualization-experience`) | P1 | 让交互探索数据库表的用户获得充分利用页面空间的图表、按表保留的独立绘图工作页和一致的编辑入口，并能绘制常见 Decimal、识别近似精度及恢复查询错误；依赖已有基础探索与多数据库兼容能力。 | [规格](archive/feat-visualization-experience.md) |
| [x] | 图表选择与字段语义优化 (`visualization-chart-authoring`) | P1 | 让数据库探索用户在默认界面直接选择全部非地图图表，按图表需要选择字段，并仅用一个数值字段绘制由源库计算的直方图。 | [规格](archive/feat-visualization-chart-authoring.md) |
| [x] | 时间统计探索 (`visualization-statistics`) | P1 | 让需要按时间比较趋势及统计不同值数量的数据库用户，在同一工作区使用日/月时间桶与去重计数；依赖已有探索与图表选择能力，四库分别执行原生 SQL，空值及时间语义明确；直方图与数值分箱由 visualization-chart-authoring 交付。 | [归档](archive/feat-visualization-statistics.md) |
| [x] | DataFrame 探索可视化 (`visualization-dataframe`) | P1 | 让需要探索 FlowSQL 中间结果或算子结果的用户，在同一工作区对命名 DataFrame 的不可变快照观察趋势、分布与变量关系，主动刷新数据版本，且已取得的数据不会因生产任务结束而悬空；复用已有探索工作区与计算契约，首版通过同机 Arrow IPC 接入并独立计算。 | [归档](archive/feat-visualization-dataframe.md) |

### 智能化分析与诊断

让用户从问题出发，通过 Agent 发现数据、关联证据并持续调查，获得可核查的分析结论与报告。支撑这一目标的受控查询、Skills、外置与专用 Agent、跨源关联、证据报告和交互工作台已交付，见[交互式异常诊断 Epic](specs/epic-llm-skill-diagnosis.md)；[历史分析报告](../docs/archive/2026-11-25-llm-skill-diagnosis-analysis.md)保留设计依据。诊断会话及证据保存的范围独立于普通探索方案复用和长期采集任务恢复。

| 状态 | Feature | 优先级 | 目标 | 归档规格 |
| --- | --- | --- | --- | --- |
| [x] | 受控数据与 MCP 接入 (`agent-data-access`) | P1 | 让普通程序及内外 Agent 按各类通道的真实能力和获准范围取得有界、可取消、可核对且能可靠交给后续保存的结果，避免直连存储和重试重复执行；MCP 跨业务独立部署，优先由 Python 适配协议，业务与数据执行沿用 FlowSQL。 | [归档](archive/feat-agent-data-access.md) |
| [x] | 诊断证据、图表与报告 (`diagnosis-artifacts`) | P1 | 让分析用户和程序把真实结果可靠保存为有访问边界的证据、交互表图与报告，在源库变化或服务重启后仍准确重读、选择范围并导出完整 Markdown/PDF；独立于 Agent 使用，重试和并发编辑不丢失已存内容。 | [规格](archive/feat-diagnosis-artifacts.md) |
| [x] | 外置 Agent 诊断与 Skills (`diagnosis-skills`) | P1 | 让使用通用 Agent 的网络分析用户复用领域方法，通过标准工具连续调查并在产物页面或支持的内嵌图形中选择追问，得到可核查的事实、候选原因和可保存报告；真实 DNS 评测与宿主验收界定效果，共享技能和评测依据供专用 Agent 使用。 | [归档](archive/feat-diagnosis-skills.md) |
| [x] | 诊断模型配置与正式交付 (`diagnosis-model-release`) | P1 | 让外置诊断的部署者和验收人员从正式管理的模型/网关配置及可复建分发包启动宿主和复验接入，消除开发机临时配置依赖，并在不分发秘密的前提下核对配置、Skills与工具的发布身份。 | [归档](archive/feat-diagnosis-model-release.md) |
| [x] | 独立部署的专用诊断 Agent (`diagnosis-agent`) | P1 | 让部署者独立运行 FlowSQL 诊断 Agent，使程序客户端持续提问、补充和取消调查，得到按主体隔离、状态可观察、断连或重启后能核对继续且不重复写入的证据化结果；实测选择运行时，共用标准工具、Skills 和报告能力。 | [归档](archive/feat-diagnosis-agent.md) |
| [x] | 交互诊断工作台与探索联动 (`diagnosis-workspace`) | P1 | 让用户从独立工作台或探索选区进入同一会话，核对表图与结论、选择追问并编辑保存及导出报告，也能将历史证据带回探索继续分析；保持来源、筛选和观测依据准确，独立与内嵌部署共用体验。 | [归档](archive/feat-diagnosis-workspace.md) |
| [x] | 面向 Agent 的来源发现与关联证据 (`agent-source-correlation`) | P1 | 让面对多表问题的程序及内外 Agent 从已授权数据域发现来源、核对真实关联条件并取得有界关联证据，无需用户预先猜表名；保证权限、完整性、资源预算和多来源依据可复核，并可独立保存、重读与导出。 | [规格](archive/feat-agent-source-correlation.md) |
| [x] | 可观察、可干预的持续调查 (`diagnosis-investigation`) | P1 | 让诊断用户仅描述问题、时间和对象即可开始自主调查，看到实际采用的 Skill、动作目的、工具状态及证据，并能在运行中补充、暂停和继续；保证关注点不替代授权范围、过程可恢复、操作不重复，报告按需生成。 | [归档](archive/feat-diagnosis-investigation.md) |
| [x] | 问题驱动的诊断 Agent 工作台 (`diagnosis-agent-experience`) | P1 | 让 FlowSQL 用户获得已认可原型对应的正式明暗主题与连续调查体验，从问题进入、查看过程和 Skill、按需展开证据并中途纠偏；衔接真实身份与服务状态，保留独立/探索入口、历史恢复和报告编辑导出，消除选表前置及空白结果常驻栏。 | [规格](archive/feat-diagnosis-agent-experience.md) |

### 流量采集与报文处理

| 状态 | Feature | 优先级 | 目标 | 归档规格 |
| --- | --- | --- | --- | --- |
| [x] | NPI 报文头布局与安全解析 (`npi-wire-layout`) | P1 | 为通过 NPI 和 NPM 直接读取网络报文的调用方，消除任意偏移下的未对齐访问及固定字段裸偏移造成的可读性下降；交付符合协议布局的具名报文头、明确地址值转换和经真实报文验证的分层/识别结果。 | [归档](archive/feat-npi-wire-layout.md) |
| [x] | NPM 数据包契约与解析基础 (`npm-packet-contract`) | P0 | 定义统一的 packet 数据实体、采集元数据、Arrow Schema 及截断/畸形报文语义，并复用现有 NPI 分层与协议识别能力。 | [归档](archive/feat-npm-packet-contract.md) |
| [x] | NPM 离线数据包全量导入 (`npm-offline-import`) | P0 | 提供 pcap/pcapng 文件的有限流读取与回放，保留原始时间戳、捕获长度、线速长度和报文顺序，接入现有流批任务运行时。 | [归档](archive/feat-npm-offline-import.md) |
| [x] | NPM 离线文件上传与通道管理 (`npm-offline-import-web`) | P0 | 支持用户在 Web 页面上传 pcap/pcapng 文件并原子创建可执行的 `pcapfile` source 通道。 | [归档](archive/feat-npm-offline-import-web.md) |
| [x] | NPM 数据包 DataFrame 查看 (`npm-packet-dataframe-view`) | P0 | 支持将有限 `pcapfile` 数据包原样写入命名 DataFrame，并通过 Web 安全查看截断的 hex 报文内容。 | [归档](archive/feat-npm-packet-dataframe-view.md) |
| [x] | NPM 离线导入过滤 (`npm-offline-filter`) | P0 | 支持离线文件按带时区纳秒时间、MAC、IP、端口及默认双向 TCP/UDP endpoint pair 过滤，以类型化不可变规则实现任务隔离的 pcapfile 精确下推；不执行协议或应用识别。 | [归档](archive/feat-npm-offline-filter.md) |
| [x] | PCAP 文件通道持久化 (`pcapfile-channel-persistence`) | P0 | 将 `pcapfile` 通道的规范化配置持久化到 Scheduler 侧 SQLite，并在服务重启后按原名称恢复可重复执行的离线 source。 | [归档](archive/feat-pcapfile-channel-persistence.md) |
| [x] | 原生 PCAP 存储生命周期一致性 (`native-pcap-storage-consistency`) | P0 | 让原生受管 PCAP 文件与持久数据库共享运行目录生命周期，消除临时目录清理导致的启动恢复失败。 | [归档](archive/feat-native-pcap-storage-consistency.md) |
| [x] | NPM 实时采集通道抽象 (`npm-capture-contract`) | P1 | 让实时 NPM 的后端开发者和任务运行时能按同一规则交换 packet 与采集事实；交付源生命周期、观测域/队列身份、批次限额、保守时间进度、空闲/积压、缓冲归还及丢包/背压统计契约，使不同后端可独立接入并被统一验收。 | [归档](archive/feat-npm-capture-contract.md) |
| [x] | NetAdapter 常规网卡采集通道 (`npm-linux-capture-backends`) | P1 | 让 Linux 镜像口、网卡和虚拟网卡上的 NPM 用户通过Web通道管理创建、编辑、查看和删除具名 netadapter 通道，并采集同一观测域中的多张网卡，在创建配置中选择 AF_PACKET、PF_RING Classic 或 AF_XDP copy/generic-SKB；共享有界采集运行逻辑，交付完整声明范围的 packet 流、保守进度、过滤及逐输入丢包/吞吐诊断，生产 SQL 无需暴露采集技术名称；不包含 native zero-copy、DPDK 或跨观测域合并。 | [归档](archive/feat-npm-linux-capture-backends.md) |

### NPM 分析与结果管理

| 状态 | Feature | 优先级 | 目标 | 归档规格 |
| --- | --- | --- | --- | --- |
| [x] | NPM 基础分析与模块组合 (`npm-basic-analysis`) | P0 | 以同一 `npm.basic` 任务内引擎统一会话、有限采样识别和模块组合；交付离线生产 provider，并以模拟时间/采集事实验证实时周期快照、有界内存、过载和性能契约。 | [归档](archive/feat-npm-basic-analysis.md) |
| [x] | NPM 基础分析算子插件生命周期 (`npm-basic-operator-plugin-lifecycle`) | P0 | 让 `npm.basic` 作为按功能命名的 C++ 算子，通过统一多算子插件 ABI 完成上传、激活、任务租约、去激活和重启恢复。 | [归档](archive/feat-npm-basic-operator-plugin-lifecycle.md) |
| [x] | NPM TCP/UDP 会话性能分析 (`npm-session-analysis`) | P1 | 让流量分析用户在同一 `npm.basic` 任务内按 `features` 启用 Session 模块、以独立的 `observing` 选择是否前台查看类型化会话性能结果；模块复用唯一会话、方向、协议识别结果、生命周期与预算，提供带有效性依据的连接、传输时延、重传和吞吐指标，不重复会话化或把序列缺口直接宣称为网络丢包。 | [归档](archive/feat-npm-session-analysis.md) |
| [x] | NPM 通用参数入口 (`npm-basic-parameters`) | P1 | 让同一 `npm.basic` 任务既需要共享配置又组合多个模块的用户，不再为每类能力增加专用顶层 `WITH` 参数或承受配置归属冲突；交付单一 `parameters` JSON 字符串入口，以 `core` 承载流量标签化引用等任务共享配置、以扁平模块 ID 承载私有配置，严格校验信封、共享字段及已启用模块，自动忽略未启用、未加载或未知模块节点，并在任务打开时冻结拥有型配置；保留旧 Basic/Session SQL 兼容，不交付具体配置内容的业务解释。 | [归档](archive/feat-npm-basic-parameters.md) |
| [x] | 流量标签化 (`flow-labeling`) | P1 | 依赖 `config-channel` 与 `npm-basic-parameters`；让网络性能、安全等分析场景中需要按 MAC、VLAN、IP/CIDR、传输协议和端口确定会话流主归属的用户，不再由各消费模块重复匹配规则或面对多结果冲突；交付通用同进程能力插件 `libflowsql_flow_labeling.so`，当前由显式启用 `labeling` 的 `npm.basic` 任务通过固定 IID 绑定精确配置快照和任务私有 DPDK ACL matcher，为每个双向会话流产生零或一个唯一具名主标签；插件统一拥有进程级 EAL 与 DPDK 依赖，未部署插件或未启用标签化不影响其他任务，启用但 provider/运行环境不可用则在任务打开前明确失败。 | [归档](archive/feat-flow-labeling.md) |
| [x] | NPM Basic 与 Flow Labeling 可运维性及代码结构收敛 (`npm-flow-labeling-refinement`) | P1 | 依赖已交付的 `npm.basic` 与 Flow Labeling；让部署运维者和后续模块开发者不再混淆构建/启动开关、进程 EAL 内存与任务 matcher 预算，也不必在平铺源码中寻找模块；交付受限的插件启动 option、8～256 MiB 连续整数的可解释任务预算、按职责归位的 `npm_basic` 目录和 README 可达的部署/配置/性能文档，保持原有任务与分类结果不变。 | [归档](archive/feat-npm-flow-labeling-refinement.md) |
| [x] | NPM 协议模块运行时基础 (`npm-protocol-analysis`) | P1 | 为在同一 `npm.basic` 任务内扩展协议能力的模块开发者解决输入接入、事务维护与异构结果处理重复的问题；复用已有唯一解码、会话、NPI、`features`/`observing` 和任务预算，补齐模块输入与共享能力消费声明、packet/datagram/session 及独立控制事件分发、公共主标签传递、独立于会话的结果实体身份与事务时间推进、类型化结果消费者接入，使各模块按统一生命周期有界运行；依赖已交付的 `npm-basic-analysis`、`npm-session-analysis`、`npm-basic-parameters` 与 `stream-time-drive`，仅使用标签准入的模块要求 `flow-labeling`；不交付 TCP 重组、具体协议解析器或结果存储，协议关联与完成判定归各模块。 | [归档](archive/feat-npm-protocol-analysis.md) |
| [x] | NPM 多实体结果存储与查询 (`npm-result-query`) | P1 | 让需要留存和回查离线分析及后续持续分析结果的 NPM 用户，能够保存全部已启用结果模块的输出并正确查询同一实体的多个版本；交付不受 `observing` 影响的统一命名空间持久化，覆盖已有 Basic/Session 与后续协议结果，按任务运行实例、实体身份和 Schema 版本区分累计快照与独立事务，支持最新值、最终态、历史查询和保留策略，并明确有界待写与写入失败语义；依赖 `npm-protocol-analysis` 的公共结果与消费者契约，具体协议模块无需各自实现存储；生产实时场景另需 `npm-basic-realtime-integration` 与相应采集能力。 | [规格](archive/feat-npm-result-query.md) |
| [x] | NPM 共享有界 TCP 字节流 (`npm-shared-tcp-stream`) | P1 | 为同一 `npm.basic` 任务内的多个 TCP 应用协议模块解决各自处理 sequence、重传、重叠、乱序与缺口造成的重复状态和结果分歧；交付仅为命中模块所选早期唯一主标签的会话按方向共享、按需创建且任务预算有界的 TCP 有序字节视图，统一多消费者读取与缓存回收，明确连续区间、缺口、截断及方向/会话终结事实；依赖 `npm-protocol-analysis` 的消费者与生命周期契约、`npm-basic-parameters` 和 `flow-labeling`，复用唯一会话核心且不要求启用 Session 性能模块；不默认重组全部 TCP，不模拟完整 TCP 端点，消息定界与事务关联归协议模块。 | [规格](archive/feat-npm-shared-tcp-stream.md) |
| [x] | NPM DNS 事务分析 (`npm-dns-analysis`) | P1 | 为排查 DNS 响应异常的用户提供可见 UDP/TCP DNS 消息的请求/响应关联、观测时延、响应状态及明确的不完整原因；在同一 `npm.basic` 任务内保留 UDP datagram 边界、复用共享 TCP 字节流，以独立事务身份和超时维护有界状态，输出可独立观察并由统一结果存储消费的类型化结果；依赖 `npm-protocol-analysis` 与 `npm-shared-tcp-stream`，TCP 路径经共享流使用标签准入，持久化与查询由 `npm-result-query` 提供；不重复基础分析，不包含 DoT/DoH 解密与解析。 | [归档](archive/feat-npm-dns-analysis.md) |
| [x] | NPM HTTP/1 事务分析 (`npm-http1-analysis`) | P1 | 为排查明文 HTTP/1 服务响应异常的用户提供请求/响应关联、响应状态、观测时延及明确的不完整原因；在同一 `npm.basic` 任务内基于共享 TCP 字节流交付明确支持边界的消息定界、长连接事务身份与超时维护，输出可独立观察并由统一结果存储消费的类型化结果；依赖 `npm-protocol-analysis` 与 `npm-shared-tcp-stream`，经共享流使用标签准入，持久化与查询由 `npm-result-query` 提供；不解密 HTTPS、不包含 HTTP/2 或 HTTP/3，不存储无限正文或重复基础分析。 | [规格](archive/feat-npm-http1-analysis.md) |
| [x] | NPM TLS 握手分析 (`npm-tls-handshake-analysis`) | P1 | 为排查 TCP 上 TLS 连接建立异常的用户提供与 TLS 版本可见范围一致的握手元数据、有观测依据的失败事实及明确的不完整原因，避免将未观察到后续消息直接判为握手失败；在同一 `npm.basic` 任务内基于共享 TCP 字节流维护有界握手状态，输出可独立观察并由统一结果存储消费的类型化结果；依赖 `npm-protocol-analysis` 与 `npm-shared-tcp-stream`，经共享流使用标签准入，持久化与查询由 `npm-result-query` 提供；不解密握手或应用数据，不包含 QUIC 或重复基础分析。 | [归档](archive/feat-npm-tls-handshake-analysis.md) |
| [x] | NPM TLS 指纹与可见证书分析 (`npm-tls-security-metadata`) | P1 | 让调查 TLS 连接及安全配置的用户，在已有 Hello 观测基础上取得可复核的 JA3/JA3S、可见证书主题/颁发者/有效期和版本/套件事实，用于连接特征对比、证书到期与弱配置核查；同步结果查询与数据说明，明确各 TLS 版本的可见性和不完整原因，不将 TLS 1.3 加密证书视为可直接读取，不把被动观测等同证书信任验证或完整握手成功。 | [归档](archive/feat-npm-tls-security-metadata.md) |
| [x] | NPM ICMP 控制消息分析 (`npm-icmp-analysis`) | P1 | 为排查网络连通性异常的用户提供 ICMP/ICMPv6 回显关联、观测时延、错误消息及明确的不完整原因；在同一 `npm.basic` 任务内以独立控制消息身份和有界关联状态处理，允许被引用的 TCP/UDP 会话关联缺失，输出可独立观察并由统一结果存储消费的类型化结果；依赖 `npm-protocol-analysis` 的独立 packet/control-event 路径，持久化与查询由 `npm-result-query` 提供；不依赖共享 TCP 流或会话标签准入，不把 ICMP 强行归入端口会话。 | [归档](archive/feat-npm-icmp-analysis.md) |
| [x] | NPM 基础分析生产实时接线 (`npm-basic-realtime-integration`) | P0 | 让生产实时 SQL 用户在无包、繁忙和背压时仍能取得 `npm.basic` 的周期结果与正确终结状态；依赖基础分析、时间驱动和采集契约，交付同一任务独占 reader 的采集事实与版本化时间通知接线，验证 EOF、取消和任务隔离；不实现采集后端、结果持久化或分析算法。 | [归档](archive/feat-npm-basic-realtime-integration.md) |
| [x] | NPM TCP/UDP 会话周期统计 (`npm-basic-periodic-stats`) | P1 | 让分析 PCAP 与实时网卡流量的用户不必等长会话结束才查看统计；交付两类来源共用的可配置周期记录，包含每周期双向包数/字节增量与会话累计总量，以稳定会话身份串联时序，按采集时间划分周期并在正常结束时收尾，结果可经统一存储查询；不按周期重建会话或改变协议事务语义。 | [归档](archive/feat-npm-basic-periodic-stats.md) |
| [x] | NPM 运行时检视修复 (`npm-runtime-review-fixes`) | P1 | 为离线批处理和实时终态分析修复已复现的超时顺序、输出内存放大、周期空扫描与标签预算未归还问题，使目标流超时结果稳定、默认预算可交付三万会话结果且资源账目随生命周期归零。 | [归档](archive/feat-npm-runtime-review-fixes.md) |
| [x] | NPM 按 IPv4/IPv6 分析与存储 (`npm-ip-family-pipeline`) | P1 | 为用 npm.basic 分析并保存混合 IPv4/IPv6 离线或实时流量的用户，消除 IPv4 为 IPv6 最大表示、端口嵌套及字符串中间结果承担的存储成本；交付分族地址、会话、分析实体和物理数据库表，使两族在同一任务内正确处理、分别查询，并以真实容量与成本证据验收。 | [规格](archive/feat-npm-ip-family-pipeline.md) |
| [x] | NPM 分族链路吞吐与分配优化 (`npm-ip-family-throughput`) | P1 | 为用 npm.basic 分析混合 IPv4/IPv6 离线或实时流量的用户，降低分族后的逐包分配、重复会话访问、结束快照和单行结果编码成本；交付更高的处理吞吐，保留分族空间、原始处理顺序、三万会话容量、默认预算及全部启用实体的正确输出和持久化。 | [规格](archive/feat-npm-ip-family-throughput.md) |
| [x] | NPM ClickHouse 列式批量写入优化 (`npm-clickhouse-columnar-write`) | P1 | 为用 ClickHouse 留存 NPM 分析结果的用户，消除列式结果被展开为逐字段 URL 参数造成的写入开销；交付预算受控、同步可见的 ArrowStream 批量写入与连接复用，以同配置结果行/秒和字节/秒证明收益，保留 MergeTree、Schema、全部实体和失败/排空语义。 | [规格](archive/feat-npm-clickhouse-columnar-write.md) |
| [x] | NPM 数据与算子说明 (`npm-data-semantics`) | P1 | 让查询 NPM 结果的用户及未来诊断程序，从具体结果对象取得经生产实现核对的字段、时间、方向、NULL/有效性、修订及必要关联说明，减少误判和重复累计；优先复用已交付模型和机制，提供十二个实体的默认领域内容及有限 PCAP/PCAPNG→SQLite/MySQL/PostgreSQL/ClickHouse 托管结果关联，说明机制通过通用结构接口支持后端扩展；初始构建阶段不承担与当前代码的兼容，不扩展公共语义系统、协议指标或实时/容器矩阵。 | [归档](archive/feat-npm-data-semantics.md)；[拆分边界](specs/epic-data-semantics-dictionary.md#npm-data-semantics) |
| [x] | NPM HTTP/1 性能与请求特征补强 (`npm-http1-observability`) | P1 | 让排查明文 Web 服务性能及可疑请求的用户，在已有事务关联、状态和头部时延之外，取得 User-Agent、请求/响应大小及消息传输时间等可核对事实，支持访问特征、流量开销和慢事务分析；同步结果查询与数据说明，明确头部/正文/线上字节口径、缺失与截断边界，不解密 HTTPS，不以特征命中代替攻击结论。 | [归档](archive/feat-npm-http1-observability.md) |

### 基线分析与预测

| 状态 | Feature | 优先级 | 目标 | 归档规格 |
| --- | --- | --- | --- | --- |
| [x] | Baseliner 批量结果输出与性能验收 (`baseliner-output-throughput`) | P1 | 为使用 CSV/DataFrame 快照进行分钟级基线分析的用户，解决逐桶生成单行批次、逐条追加反复拼接已有结果造成的分钟级延迟；交付预算受控的批量结果输出，以真实 SQL 的批次数和同配置耗时证明收益，同时保持评估/预测数值、最终模型、取消/失败及既有持久化保证。 | [归档](archive/feat-baseliner-output-throughput.md) |
| [x] | 通用基线检测 (`baseline`) | P1 | 提供 Value、Ratio、Relation 三类基线的 bootstrap、在线 rolling、可信度和风险融合能力。 | [归档](archive/feat-baseline.md) |
| [x] | Baseline 插件检视修复 (`baseline-review-fixes`) | P1 | 为使用 Value、Ratio、Relation 进行历史预热和在线检测的调用方，修复观测顺序、训练兼容、检测口径及资源累积问题；交付一致的历史/在线处理、隔离的状态替换、完整状态释放与可选容量约束，以及纳入常规 CTest 的回归保证，保持既有公共接口和数据格式。 | [归档](archive/feat-baseline-review-fixes.md) |
| [x] | Baseline 封装算子 (`baseline-operator`) | P1 | 让分析已落库 NPM 流量数据的用户，通过显式表/字段配置持续获得实际值、预期值、上下条带和偏离结果，并按配置产出未来预测；交付 explore.baseliner 的三类基线分析、独立结果表与模型/消费位置一致持久化，使结果可查询、源表保持原始事实且重启延续学习，同时提供有限容量与在线不活跃维护；字段映射可复用于普通业务表，探索性分析算子统一归属 explore 类别。 | [归档](archive/feat-baseline-operator.md) |
| [x] | Baseliner 单表与 DataFrame 分析及输出 (`baseliner-single-source`) | P1 | 让测试指定数据库表和上传 CSV 的离线分析用户，直接通过三段数据库或 DataFrame 来源执行基线任务，在 WITH 内配置少量指标并指定模型参数出口，通过单一 INTO 指定评估/预测结果出口；交付可分别查询的最终模型与一致的分析结果，减少重复配置并保持源数据、有限快照、原持续发布进度及托管恢复保证。 | [归档](archive/feat-baseliner-single-source.md) |
| [x] | Baseline/Baseliner 生命周期与评估契约修复 (`baseliner-contract-safety`) | P1 | 为通过 Scheduler 加载并调度 Baseline 分析的用户，修复停机清理与活动任务冲突、取消与输出会话交接冲突，以及冷启动依赖诊断文本的问题；交付先排空任务再释放插件状态、在途取消结束后再关闭会话、通过插件显式状态输出有效评估结果的保证。 | [归档](archive/feat-baseliner-contract-safety.md) |

### Kafka 接入与发布

| 状态 | Feature | 优先级 | 目标 | 归档规格 |
| --- | --- | --- | --- | --- |
| [x] | Kafka 连接与认证 (`kafka-connection-auth`) | P1 | 让接入不同安全策略 Kafka 集群的部署者和通道用户，在 Web 中创建和管理可复用连接配置及具名 source/sink/both 通道，获得可验证、可诊断且可持续运行的认证接入能力，并明确配置保存、连接验证与数据读写能力的不同状态；覆盖 PLAINTEXT、SSL、SASL_PLAINTEXT、SASL_SSL，交付 TLS 服务端与双向认证、主机名校验及 PLAIN、SCRAM-SHA-256/512、GSSAPI、OAUTHBEARER，包含凭证引用、脱敏与适用的更新/续期、构建能力检查和分阶段错误诊断，供四类数据通道复用；不管理集群、账号或 ACL，不将普通配置通道用于保密资源，不承诺未经适配和验收的云厂商专用认证。 | [归档](archive/feat-kafka-connection-auth.md) |
| [x] | Kafka 结构化数据接入 (`kafka-log-source`) | P1 | 让使用外部日志、指标或业务记录的分析用户，通过 Kafka 将结构化消息转换为分析算子可消费的数据批次；依赖 kafka-connection-auth，交付具名数据 source 与明确的实体 Schema，固定字段映射、类型、单位、时间和空值语义，保留 Topic、分区和位点等消息元数据，并明确消费确认、重放及非法消息处理边界；不自动识别任意格式、实现各产品专用日志解析器或从日志恢复原始包，编码支持范围在规格中冻结。 | [归档](archive/feat-kafka-log-source.md) |
| [x] | 分析结果 Kafka 发布 (`kafka-result-sink`) | P1 | 让需要向 SIEM、告警系统或其他订阅者交付分析结果的用户，将数据库查询、DataFrame 或可对接的算子输出形成的标准结果批次发布到 Kafka；依赖 kafka-connection-auth，交付可由 SQL INTO 使用的结果 sink，携带实体与 Schema 版本、结果身份和适用的 revision，区分新增事件与更新记录，并明确有界发送、确认、重复、停止排空及失败语义；不包含 NPM 全部启用实体的直接持续发布接线，不承诺跨 Kafka、外部存储和算子状态的端到端 Exactly-once。 | [归档](archive/feat-kafka-result-sink.md) |
| [x] | Kafka 原始包接入与 NPM 分析 (`kafka-packet-source`) | P2 | 让通过 Kafka 汇聚远端探针流量的 NPM 用户，消费原始包并由现有 NPM 产生会话、协议和性能事实；依赖 kafka-connection-auth，交付具名 packet source，保留原始包与必要采集元数据，明确消费位点、重放、分区顺序、时间进度及重启后的分析连续性边界；不以五元组或统计指标替代原始包，不承诺透明迁移有状态会话或跨崩溃延续同一分析状态及端到端 Exactly-once。 | [归档](archive/feat-kafka-packet-source.md) |
| [x] | 原始包 Kafka 发布 (`kafka-packet-sink`) | P2 | 让需要将网卡采集数据送往集中分析端的分布式采集部署，通过 Kafka 发布原始包与必要采集元数据；依赖 kafka-connection-auth，交付可由 SQL INTO 使用的 packet sink、与 packet source 一致的版本化消息契约和有界批量写出，明确分区路由、发送确认、背压、发送失败及采集丢包的可观察行为；不包含探针部署管理或磁盘缓冲，不以 Kafka 持久化承诺采集端零丢包。 | [归档](archive/feat-kafka-packet-sink.md) |

---

## 长远规划

以下 Feature 暂不纳入近期主线，保留待办状态及已有规格，后续按实际需求重新评估。
通用模型目前只明确目标能力，暂不冻结算法清单、技术路线或实施细节。
native AF_XDP 零拷贝、DPDK 采集及跨进程接入继续维持 P3；表格次序不代表近期实施安排。

| 状态 | Feature | 优先级 | 目标 | 规格 |
| --- | --- | --- | --- | --- |
| [ ] | 批内新建 DataFrame 依赖 (`batch-dataframe-dependencies`) | P3 | 让需要保留中间表的分析者一次提交有依赖的有限语句，下游只读取本次成功发布的结果，失败时可定位未执行的步骤。 | [规格](specs/feat-batch-dataframe-dependencies.md) |
| [ ] | 持续 Stream 任务组托管 (`durable-stream-groups`) | P3 | 让运维人员把已有持续 Stream 拓扑作为一项长期任务保存和启停，能核对组内失败与中断影响，避免留下失管节点。 | [规格](specs/feat-durable-stream-groups.md) |
| [ ] | 探索成果保存与复用 (`exploration-workspace-persistence`) | P3 | 让数据探索用户主动将当前工作页保存到探索服务，换浏览器、换设备或服务重启后仍可从独立页或 Web 嵌入页打开同一方案，复用查询、参数和图表配置分析最新数据。来源或字段变化时明确提示，历史结果按需另行留档，保持探索独立访问与升级。 | [规格](specs/feat-exploration-workspace-persistence.md) |
| [ ] | SQL 直接来源引用与通道简写 (`sql-source-shorthand`) | P3 | 让频繁切换采集环境的 SQL 用户直接引用执行节点可见的网卡，减少逐个登记通道的操作。现阶段沿用显式创建的具名通道。出现大量动态网卡、频繁切换环境或明确的零配置需求时，再评估能否在 NetAdapter 插件内轻量实现。 | 暂不立项 |
| [ ] | 通用模型训练、评估与推理 (`model-lifecycle`) | P3 | 让需要流量分类、异常检测或模式识别的分析用户，将有价值的模型从训练和评估延续到保存、管理及重复推理，形成结果可追溯、可复用的分析能力；当前场景与契约尚需澄清，后续再确定算法范围和技术路线，不将已有 Baseline 模型能力等同通用模型平台。 | 待明确后创建 |
| [ ] | NPM 快速网卡采集通道 (`npm-af-xdp-native-zerocopy`) | P3 | 让具备 native XDP 与网卡零拷贝支持的 Linux 部署获得独立的快速直接采集入口，复用公共 packet、身份、生命周期与安全进度契约，并可验证驱动/队列能力、UMEM 回收和真实收包性能；通道名称待定（候选 netdirect），不以名称承诺固定速度。 | 待创建 |
| [ ] | NPM DPDK 运行环境与设备管理 (`npm-dpdk-runtime`) | P3 | 提供 DPDK EAL、hugepage、PCI/VFIO、NUMA、核心绑定、设备发现、能力探测和启动诊断；不包含 NPM 分析和跨进程数据面。 | 待创建 |
| [ ] | NPM 用户态高吞吐采集通道 (`npm-dpdk-capture`) | P3 | 让已配置 DPDK 运行环境的采集部署通过独立通道取得单进程持续收包能力，复用公共采集契约并可验证端口/队列范围、缓冲回收、时间戳及背压/丢包统计；通道名称待定（候选 netengine），不强制以 Linux 网卡名选择设备，不包含 Primary/Secondary。 | 待创建 |
| [ ] | NPM DPDK 跨进程零拷贝接入 (`npm-dpdk-cross-process`) | P3 | 实现 DPDK Primary/Secondary、共享 mempool/ring、mbuf 所有权回收、Scheduler/NPM 服务接入以及重启清理语义。 | 待创建 |
| [ ] | 流式历史补算 (`stream-recompute`) | P3 | 对已落地存储按时间窗口或条件执行可幂等的批处理补算，不在流式数据面实现回放。 | [规格](specs/feat-stream-recompute.md) |

---

优先级约定：P0 为核心能力，P1 为重要能力，P2 为增强能力，P3 为可选或长远规划能力，不代表近期排期。
