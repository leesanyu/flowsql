# 即时工作台：NPM HTTP/1 Feature 已完成

- 状态：已完成；WIP=0。用户授权的 `npm-http1-observability` 已完成 T1～T4、验收并归档。
- 规格：[HTTP/1 性能与请求特征补强](archive/feat-npm-http1-observability.md)；Backlog 已标记完成并归入 NPM，愿景状态同步。
- 完成时间：2026-12-08 16:43（Asia/Shanghai）。未部署、未 git commit/push，未移动/删除目录。

## 交付与验收

- 固定 86 列：无参数 URI、独立可选 query、Host/有效 authority/UA/补充头、状态和完整长度、消息计量、采集时间与两类标签。
- `parameters.http1.save_uri_query=false` 默认不保存参数内容；true 独立保留有界前缀，两个模式同 Schema、同 URI 检索能力。
  URI 超限 NULL/too_long；保存上限不限制完整字段匹配，扫描另受整头上限约束。
- 流式增量提取不缓存整条长请求行/UA；多模式自动机按请求分类；flow 标签准入与请求规则的依赖在打开时校验。
- Arrow 使用一次对齐数据分配，输出独立拥有内容；OOM、下游错误、预算不足、部分消息与取消均有断言。
- 16 个相关测试、5 个 fixture 最新执行均通过、零环境跳过；完整清单及每例最新 run 在
  `evidence/npm-http1-observability/acceptance-runs.json`。覆盖 HTTP、匹配内核/插件、框架、NPM runtime、
  家族 Schema/输出路由、SQLite、生产数据说明/发布、专用 Scheduler HTTP SQL。
- 最终编码/模块/SQLite/真实 Scheduler runner `20261208T082840Z-7c59bc90` 5/5；
  模板 `20261208T083455Z-a7a297ba` 1/1；其他 runner 见归档。framer、事务、matcher、编码 ASan+UBSan 通过。
- 默认 ON 配置及受影响 targets 编译成功；OFF+BUILD_TESTING=OFF 生产配置成功；本 Feature 专用测试受可选插件 TARGET 条件保护。
- 所有 33 个修改/新增 C++ 文件 clang-format 与版权检查通过，JSON/YAML、86 字段、文档本地链接、
  Backlog 其他 Feature 行不变与 git diff --check 通过；已按本次 diff 完成一轮 P0/P1 审查。

## 性能与文档

- `benchmark_npm_http1` 可独立复建；-O3/CPU 2/三次中位数，32 组最终工况。48 KiB query 解析约
  369.35→70.94 μs，流→事务→Arrow 约 369.02→90.63 μs；短请求旧 22 列约 18.08 μs、当前 86 列约 21.22 μs。
  Arrow 数据分配从中间实现 204 次降至 1 次；所有工况预算和 pool 归零。不代表抓包/重组/存储或生产容量。
- [NPM](../docs/npm.md)包含配置、86 字段、SQL 和测量口径；[Flow Labeling](../docs/flow-labeling.md)包含 scope/字段/操作/依赖。
- 原始日志、旧源码及驱动、三次样本、源码/产物摘要、复建快照和完整切片工作台在 `evidence/npm-http1-observability/`，Git 忽略、不入库。

## 已隔离的跨任务问题

- `test_scheduler_e2e.cpp:2364` 在 HTTP 前要求普通 packet→dataframe 响应只有 4 字段；当前生产响应已包含语义上下文/列/检查。
  runner `20261208T080013Z-f199f8bf` 7/8，保留失败，不放宽断言。目标：Scheduler 测试维护；本 Feature 的完整 HTTP SQL 链路由专用真实插件测试通过。
- OFF+BUILD_TESTING=ON 在既有 `test_config_channel/CMakeLists.txt:230`、`test_data_access/CMakeLists.txt:88`
  因 operator_contract_host/access_analysis_host 无条件依赖插件失败；这两个文件未修改，日志保留。
  不声称广测试或 OFF 全测试配置通过；未运行无关数据库/Kafka、部署/容器矩阵或全仓测试。

## 前序工作记录

## 已完成 Atomic Slice：按业务目标调整章节名称

- 状态：已完成；WIP=0。关联 Feature Task：无，用户授权的章节命名调整。
- 时间盒：2026-12-08 14:04～14:14（Asia/Shanghai），10 分钟。
- 业务意图：将需求池章节命名为“智能化分析与诊断”，在引言中说明面向用户的分析诊断目标。
- Non-Goals：不调整 Feature 内容、状态或分类，不修改功能代码，不提交或推送。
- 允许修改文件：`tasks/active_task.md`、`tasks/product_backlog.md`；保留此前三份文档的未提交修改。
- 验收：每次 patch 后 `git diff --name-only`；`git diff --check`；核对新标题与目录锚点一致、旧锚点无引用，
  全部 Feature 行保持原样。纯文档调整，无构建或业务测试依赖。
- 步骤与停止条件：同步标题、目录和引言，检查通过后记录完成并停止。
- 完成证据：章节与目录已同步为“智能化分析与诊断”，引言突出问题驱动的分析、调查及可核查结论。
  标题/锚点核对通过，旧锚点无引用，100 条 Feature 行及顺序保持原样，`git diff --check` 通过。

## 已完成 Atomic Slice：同步当前能力与文档分类

- 状态：已完成；WIP=0。关联 Feature Task：无，用户授权的文档刷新。
- 时间盒：2026-12-08 13:59～14:19（Asia/Shanghai），20 分钟。
- 业务意图：刷新愿景中数据字典、探索、诊断及 NPI/Labeling 的实际能力与规划边界；
  将需求池待办章节里的已完成 Feature 移到已完成能力的对应分类。
- Non-Goals：不实现功能、不更改 Feature 状态/优先级/目标、不扩展规划范围、不删除历史规划示例，
  不重新运行部署验收，不提交或推送。保留本会话此前两份任务文档的未提交修改。
- 允许修改文件：`tasks/active_task.md`、`tasks/product_backlog.md`、`docs/vision.md`。
- 验收：每次修改后执行 `git diff --name-only`；`git diff --check`；Python 断言核对迁移前后全部 Feature 行
  完整一致且仅出现一次、待办章节无已完成条目、分类正确、目录锚点/本地链接/Markdown 围栏有效；
  愿景与已核查的专业说明一致，未交付能力保持规划标识。
- 选择依据/依赖：纯 Markdown 调整，无受影响构建 target 或业务测试；仅依赖仓库内容和本地 Python，
  校验快照保存在 `/tmp/flowsql-vision-refresh/`，不需要外部服务或网卡权限。
- 步骤：冻结迁移前清单 → 已完成 Feature 归类 → 愿景更新 → 文档断言及 Diff 审查 → 完成记录。
- 停止条件：两项用户要求完成且校验通过；不进入新 Feature 实现。

### 完成证据

- 愿景已同步数据标准与字典、交互探索、受控数据和诊断 Agent 的已交付能力，更新 Baseline、Kafka、
  NPI/Labeling、协议分析和采集验证边界，并区分当前 SQL、近期待办与长远规划；历史示例继续标注为规划素材。
- 待办章节中的 22 项已完成 Feature 已归入框架、任务管理、数据标准、受控诊断和 NPM 五类；
  新增“数据标准、字典与说明”“受控数据与诊断”两个分类及目录入口。
- 2026-12-08 14:03（Asia/Shanghai）文档验收通过：与本轮修改前快照逐行核对，100 条 Feature
  内容、状态、优先级及规格链接均原样保留且无重复；常规待办 7 项、已完成 84 项、长远规划 9 项，归类正确。
  三份文档的本地链接、目录锚点及 Markdown 围栏有效，`git diff --check` 通过，修改文件均在允许清单内。
- 本轮仅修改文档，未构建、运行功能或部署测试，未提交或推送。

## 前序已完成记录

## 已完成 Atomic Slice：能力边界核实与 Backlog 对齐

- 状态：已完成；WIP=0。关联 Feature Task：无，本轮为用户授权的规划整理，不启动功能实现。
- 时间盒：2026-12-08 13:47～14:17（Asia/Shanghai），30 分钟。
- 业务意图：核实 NPI/Labeling 的协议与应用匹配边界、三种 NetAdapter 后端的真实部署验收范围，
  将用户确认的协议分析、统计算子、SQL 能力/简写和探索复用纳入待办，将通用模型和规则告警纳入长远规划。
- Non-Goals：不修改生产代码、公共接口或测试，不启动采集或模型调用，不把规划语法当成现有能力，
  不扩展高速采集排期，不将历史验收表述为当前产物复测，不提交或推送。
- 允许修改文件：`tasks/active_task.md`、`tasks/product_backlog.md`。
- 验收：`git diff --check`；每次 patch 后 `git diff --name-only`；使用 Python 断言核对新增 Feature
  的唯一标识、待办/长远归属、状态和 Markdown 本地链接；只读解析 NetAdapter 历史 JSON，核对实际用例数量与结果。
- 选择依据/依赖：只修改规划文档，无 CMake target 或业务回归受影响；源码、现有测试及历史验收记录只读核查，
  不需要数据库、Kafka、网卡权限或外部服务，不运行全仓测试。
- 步骤：核查字段白名单/调用路径及历史证据 → 更新 Feature 级目标与下一步顺序 → Diff 审查与规划断言 → 记录完成证据。
- 停止条件：用户指定规划全部落位、能力与部署边界有可复核依据且文档检查通过后停止；新 Feature 全部保持待办。

### 核查结论与完成证据

- NPI 负责特征协议识别；Labeling 负责用户定义的流量归属。`FlowLabelFacts` 与
  `flow_labeling_plugin.cpp::ParseLogicalField` 仅提供地址、传输协议、端口、VLAN、MAC 和观测域事实。
  模板中的 `transport_protocol=6/17` 可与 IP 条件组合；NPI 的 HTTP/DNS 识别结果、HTTP Host/URL 均不在匹配字段中，
  未知匹配字段会在解析时失败。当前“协议＋IP”只覆盖传输层协议；此结论不是把自定义应用能力整体判为未实现。
- SQL 现有来源解析读取已登记通道；`NetAdapterPlugin::Get` 在缺少名字时返回空，自动创建需要增加执行前准备能力。
  简写建议沿用现有 SQL、优先已登记来源，只在实际提交执行时按部署默认配置准备来源并展示展开结果；
  任务作用域创建作为候选方案，持久化策略在规格中冻结。SQL 检查/预览保持只读，出口仍遵循实际 packet 契约。
- 部署历史证据已只读核对：`build/netadapter-validation/t5-completion-evidence.json` 与
  `t5-sustained-25/summary.json`，以及全部 24 个原始用例 JSON，三后端各 8/8 且退出码均为 0。
  2026-10-05（北京时间）的环境为 WSL2 6.6.87.2、隔离 veth，持续工况每项 47 秒、25 tick/s、64/1500 字节，
  不是物理网卡高速容量证明。另读取三后端 smoke 原始日志：AF_PACKET 双接口，PF_RING 正常/异常退出各三次，
  AF_XDP 双 TAP 共四个 RX 队列各 600 包及 UMEM 回收。Docker 有部署接线说明，本次未取得三后端容器实采完整验收证据。
- 规划结果：7 项常规待办，其中 HTTP/1 与 TLS 补强列为下一步；通用模型和规则告警加入长远规划，
  探索复用从长远移至常规待办，高速采集维持 P3。所有新登记能力保持 `[ ]`，没有新建实施规格或修改功能代码。
- 2026-12-08 13:50（Asia/Shanghai）检查通过：Python 断言核对 7 项常规待办、9 项长远待办的唯一标识与归属，
  84 条已完成 Feature 原样保留，98 个本地链接及 Markdown 围栏有效；`git diff --check` 与允许文件检查通过。
  仅核查历史证据，本轮没有重新构建、运行采集或部署测试，没有提交/推送。规划调整见[需求池](product_backlog.md)。

## 既有完成记录

## 已完成 Atomic Slice：Skill 数量标签

- 关联：已归档 F8 T2 的展示缺陷修复；时间盒 15 分钟，本反馈已完成，当前 WIP=0。
- 事实：当前部署 `/agent/skills` 返回 3 个已安装且 available=true 的 Skill；输入框数字读取会话 adopted_skills，新调查重置为 0。原“Skills 0”标签混淆了目录与采用数量。
- 意图/契约：按钮显示“Skill 库 · 已采用 N”，N 继续表示当前调查实际采用数量，点击仍打开真实安装目录；不修改 HTTP 或会话契约。
- Non-Goals：不调整 Skill 安装、选择、运行行为及模型调用，不增加独立 Feature，不改变其他布局。
- 允许文件：`tasks/active_task.md`、`src/workspace/index.html`、`docs/diagnosis-workspace.md`；修改前工作台与文件快照在 `evidence/diagnosis-agent-experience/skill-count-label/`。保留全部既有未提交改动。
- 验收：`cmake --build build --target diagnosis_workspace_package -j2`；`FLOWSQL_TEST_AGENT_PYTHON=/tmp/flowsql-manual-tests-1w0yms1f/bin/python tools/test.sh integration --location native --config /root/.config/flowsql/gateway-testing-environment.json --filter '^test_diagnosis_workspace_process_ui$' --jobs 1`；检查实际部署 HTML 和格式/diff。
- 选择依据/依赖：仅 UI 标签变化，复用现有浏览器断言覆盖实际采用数 1、目录 3 个及响应式页面；本机隔离 fixture、随机端口、已缓存 Chromium、Agent 测试 Python，无外部数据库及真实模型费用。静态文件来自 build/output/diagnosis，构建后 HTTP 可直接读取。
- 停止条件：上述检查通过并记录证据；失败自主修复，不扩大业务范围。
- 完成证据：静态包构建通过；标准浏览器回归 run `20261204T165738Z-b103a050` 选中/执行/通过 2/2，零跳过，覆盖采用数量、Skill 目录与响应式布局；Prettier 与 diff 检查通过。18818、18820、localhost:8081 的实际 HTML 均为新标签，刷新生效，无需重启及模型调用。证据在本切片缓存目录。

## 已完成：F8 问题驱动诊断 Agent 工作台

- 用户授权范围F6→F7→F8已连续完成；F8 T1–T4完整验收并归档至[规格](archive/feat-diagnosis-agent-experience.md)，Backlog与Epic标记完成。当前WIP=0；未执行git commit/push。
- 正式入口：http://localhost:8081/diagnose；独立入口：http://127.0.0.1:18818/diagnosis/；手测内嵌入口：http://127.0.0.1:18820/diagnose。现有Guardian及其他角色保留，已优雅重载主角色；无活动批任务被中断，7个原已停止流任务保留。
- 现有手测状态先私有备份再一次性整理为当前格式：3调查/4消息/10证据/4报告/1选区保留ID、内容、事件；报告与证据摘要一致，当前F1验证来源引用；没有补造旧Skill或过程记录，没有运行时兼容层。
- 原型的信息结构、明暗主题、真实登录、过程/Skill/中间证据、跨来源调查、运行中补充、待输入/暂停继续、直接选区追问、草稿及窗口恢复、历史分页、按需报告及人工编辑/MDPDF全部按冻结清单验收。
- 连续调查完整回归run20261204T155455Z-61fa33f7 14/14；直接选区共享契约run20261204T154945Z-36724053 16/16；身份收尾run20261204T161122Z-28f34000 2/2；最新部署Agent契约（92例含manual）/分发run20261204T162836Z-68611f0e 4/4。均零跳过；其他必需回归清单及前序修复记录见归档证据。
- 原模型gpt-6.1-sol/low在安装包和真实浏览器中的三表SQL、运行中纠偏/澄清、实际Skill、按需报告/MDPDF及内嵌run20261204T160221Z-bdbb2172 2/2通过；5行关联/112和51已知金额及11条claims核对、内容人工审阅通过。本轮估算$1.0374308，累计$37.1075638/授权$50；实际账单未知。
- 已显式build/install/up；实际18818/18820/localhost:8081登录、3旧调查和报告阅读、主题/刷新通过。两次重复up分别约1.21/1.20秒，进程身份及prepare.log不变，未构建或安装。
- 最终d.ts TypeScript校验、状态Node 3/3、Node/Ruff/clang-format/diff及本地链接检查通过。F8规格完成证据前100个非空行。构建有既有Arrow Close返回值和第三方npm弃用提示，未混入无关修复；未默认运行全仓或容器矩阵。
- 本地证据：evidence/diagnosis-agent-experience/（Git忽略），完整切片快照workbench-*.md；私有备份路径由deployment-backup.json定位，秘密未入库。没有移动/删除目录。
- 当前使用方式见[工作台说明](../docs/diagnosis-workspace.md)和[Agent/命令说明](../docs/diagnosis-agent.md)。
