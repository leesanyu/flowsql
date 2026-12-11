# 即时工作台

- 状态：已完成本轮核查与任务补充，WIP=0；Feature 实施待办。
- 关联 Feature：[Web 页面统一整改](specs/feat-web-ui-consistency.md)（`web-ui-consistency`，产品实施待办）。
- 当前 Atomic Slice：按 `AGENTS.md` §9 核查全部前端入口和共享组件，补齐一个完整整改 Feature 的任务与验收范围。
- 用户授权：检查当前前端代码并补充重构任务；沿用规则与全部现有页面统一交付的目标，本轮仅核查与规格整理。
- 业务意图：使整改任务有实际代码依据、覆盖全部现有页面与关键操作，避免只改公共样式或少数页面后遗留差异。
- Non-Goals：不实现页面重构，不修改产品代码、接口、依赖或既有规则；不拆成多期交付，不新增业务功能；不提交或推送。
- 时间盒：2026-12-11 13:05～13:25（UTC+8），20 分钟；到时记录检查点，必要时沿当前规格整理范围续行。
- 停止条件：核查证据、单一 Feature 规格、需求池入口与本轮文档验证完成后停止，不开始实施 Task。

## 允许修改文件

- `tasks/active_task.md`
- `tasks/product_backlog.md`
- `tasks/specs/feat-web-ui-consistency.md`

已有未提交改动保留；每次 patch 后执行 `git diff --name-only`，按编辑前基线核对本轮改动边界。
本地基线和核查记录写入忽略的 `evidence/web-ui-consistency/`，不入库。

## 冻结内容

- 核查正式入口、公共样式与控件、说明/表单/结果组件，以及探索、诊断、报告的独立和嵌入形态；区分实际调用与未引用资源。
- 每项整改关联代码依据、违反的设计规则、交付结果和验收锚点；已符合规则的行为保留，不把卡片或折叠组件的存在本身认定为缺陷。
- 单一 Feature 整体验收；规格冻结目标、Non-Goals、必要前端契约、主链路、结果型任务与页面覆盖矩阵，后续实施切片写工作台。
- 从现有 CMake 注册、测试依赖清单和浏览器夹具核实可复用回归与覆盖缺口，不以全仓测试或真实外部服务替代界面验收。

## 源码核查证据

| 范围 | 代码依据 | 规则问题与整改边界 |
| --- | --- | --- |
| 主控制台 | `src/frontend/src/App.vue`、`src/frontend/src/style.css`、`src/frontend/src/router/index.js` | 管理页通过 Vue/Element Plus，探索和诊断以 iframe 保持状态；公共样式没有覆盖所有页面的标题、控件和主题参数。保留深链和状态保留，统一公共参数及嵌入边界。 |
| 概览、通道、算子 | `src/frontend/src/views/Dashboard.vue:70`、`src/frontend/src/views/Channels.vue:35`、`src/frontend/src/views/Operators.vue:40` | 概览摘要卡有独立比较意义应保留，但失败会保留初始零值；通道/算子分类项使用非键盘 div，页面容器、弹窗宽度、按钮层级及代码颜色分散。整改为统一列表/表单/操作层级，不删除导入、预览、激活、契约和历史能力。 |
| 配置/Kafka 通道 | `src/frontend/src/views/ConfigChannels.vue:37`、`src/frontend/src/views/KafkaChannels.vue:3`、`:155`、`:168` | 配置行并列五个操作，发布提示和验证长说明/技术明细常驻；将其变为简短结果加按需详情，保留版本冲突、草稿、复制引用、恢复、连接认证和真实验证边界。 |
| 说明与语义 | `src/frontend/src/views/DataSemantics.vue:28`；`src/frontend/src/components/` 下的 `ChannelDictionaryEditor.vue`、`ChannelDescriptionPanel.vue`、`ChannelRelationEditor.vue`、`SemanticValueEditor.vue`、`OperatorDescriptionTable.vue`、`OperatorContractPanel.vue` | 原生控件、标签起点和嵌套 details 不一致；字段编辑、冲突/历史、作者契约和 JSON 交换仍是目标内容，复杂来源/机器契约按需阅读。 |
| SQL、结果、拓扑 | `src/frontend/src/views/Tasks.vue:35`、`src/frontend/src/views/TaskRuntime.vue:14`、`src/frontend/src/components/TaskResultView.vue`、`src/frontend/src/utils/semanticJsonDialog.js:6` | 错误横幅/通知可能重复，运行元信息挤压拓扑，JSON 浮层写死深色；结果详情、图表和选择器是可复用基础。修复主题、状态真实性和反馈协调，保留当前/历史结果、取消、分页、图表、报告衔接。 |
| 数据探索 | `src/exploration/src/main.jsx`、`src/exploration/src/style.css`、`src/frontend/src/App.vue` | 设置、推荐和精度面板在主流中占位，展开后压缩画布；保留简洁/高级、多表、范围/精度、取消和跨入口状态，辅助内容按需显示且不得放宽既有画布空间断言。 |
| 智能诊断 | `src/workspace/app.js:69`、`:802`、`src/workspace/index.html:124`、`src/workspace/style.css` | 全局错误区域关联弱，失败工具组会自动展开；已有详情对话框、认证、会话和报告状态应复用，改为短失败状态加详情/恢复入口，不能丢追问、中断、恢复和证据。 |
| 报告及嵌入 | `src/artifacts/index.html`、`src/artifacts/style.css:57`、`src/artifacts/src/apps.js`、`src/artifacts/src/component.js` | 选区 JSON 常驻、逐块包框、浅色样式和 MCP 宿主主题衔接不完整；报告正文、图表、权限、选区追问及 Markdown/PDF 导出保持契约，网页补充信息按需显示。 |
| 资源边界 | `src/frontend/src/components/Sidebar.vue`、`HelloWorld.vue`、`src/tests/test_environment/test_product_version_frontend.py`、`src/frontend/public/diagnosis-prototype.*` | Sidebar 仍被版本前端测试转换，原型被规格作为设计引用；不能按“未出现在主导航”直接删除。实施时核清正式发布与设计引用边界并同步测试。 |

上述范围对应规格 `tasks/specs/feat-web-ui-consistency.md` 的 P01～P11；新增规格中的 T1～T5 是同一 Feature 的执行任务，不是分期发布。

## 现有回归与新增验收

- 可复用前端/浏览器回归：`test_product_version_frontend`；`test_data_semantics_browser`、`test_channel_dictionary_browser`、`test_operator_contract_browser`、`test_metadata_channel_browser`、`test_metadata_operator_browser`、`test_consumption_browser`；`test_task_result_browser`；`test_visualization_entry`、`test_visualization_delivery`、`test_visualization_dataframe_browser`、`test_visualization_experience`、`test_visualization_statistics`、`test_visualization_semantics_browser`；`test_diagnosis_workspace_auth_ui`、`test_diagnosis_workspace_theme_ui`、`test_diagnosis_workspace_process_ui`、`test_diagnosis_workspace_entry`、`test_diagnosis_workspace_conversation`、`test_diagnosis_workspace_recovery`、`test_diagnosis_workspace_delivery`、`test_diagnosis_workspace_continuity`；`test_artifact_browser`、`test_artifact_access`、`test_artifact_export_browser`、`test_artifact_renderer`、`test_artifact_export_renderer`。
- 共享契约回归按实际改动选择：`test_metadata_reading_frontend`、`test_data_semantics_consumption_frontend`（包含任务结果工具测试）、`test_diagnosis_workspace_contract`、`test_diagnosis_workspace_process_contract`、`test_diagnosis_workspace_state_contract` 以及报告模型/导出测试。`test_kafka_web_e2e`、`test_pcap_web_e2e`、`test_netadapter_web_e2e` 只证明 HTTP/业务链路，不能替代浏览器可用性验收。
- 现有覆盖缺口需在 T5 补齐：主控制台 Dashboard/通道/Kafka/算子/任务的完整浏览器操作，公共 JSON 浮层的主题/焦点，跨入口键盘、对齐、窄窗口、长错误和失败恢复；新用例须注册 CMake 和统一依赖配置后再执行。
- 实施期构建入口为 `cmake -B build src`，按影响构建 `flowsql_frontend`、`flowsql_exploration`、`flowsql_diagnosis_workspace_ui`/`diagnosis_workspace_package`、`flowsql_artifact_reader` 及必要宿主；测试通过 `tools/test.sh` 按规格冻结的筛选清单执行。本轮不运行构建和测试。
- 依赖依据：CMake 测试注册位于 `src/tests/test_environment/`、`test_config_channel/`、`test_task/`、`test_visualization/`、`test_diagnosis_workspace/`、`test_diagnosis_artifacts/`；运行时声明见 `config/testing/dependencies.json`。浏览器测试使用本地 Chromium/Node、隔离服务和 SQLite；SQL 结果需 Python Worker，诊断会话需 Agent 的脚本化模型夹具，导出需实际导出工具和中文字体。实施前从真实执行位置预检，所需依赖缺失不得计为通过。

## 验收命令与依赖

- `git diff --check -- tasks/active_task.md tasks/product_backlog.md`，另检查新增规格的空白、相对链接与未勾选状态。
- `awk '/^## 完成证据/{exit} NF{n++} END{print n+0}' tasks/specs/feat-web-ui-consistency.md`：规格尺寸及任务边界复核。
- 核对规格引用的源码入口、测试名称和构建 target；本轮仅静态核查，不将历史截图或测试结果表述为当前验收通过。
- 对照 `evidence/web-ui-consistency/` 的文档基线审查本轮 Diff，并核对 `existing-changes.json` 中除允许文件外的既有文件摘要。
- 选择依据：本轮仅核查与修改 Markdown，不运行 CMake 或产品测试；实施期验收清单在规格与工作台中区分。
- 执行位置：当前工作区；依赖本地 Git、Python 和文件读写权限，无外部服务和凭证。

## 检查点

- 2026-12-11 13:15（UTC+8）：已完成当前 Atomic Slice；四个前端应用、共享组件、独立/嵌入入口及测试覆盖核查完成，需求池增加一个待办 Feature，规格包含 P01～P11 页面范围和 T1～T5 未完成任务。
- 文档验证通过：规格在完成证据前为 77 个非空行，5 个任务均未勾选；相对链接、源码路径、35 个测试名称及 5 个构建目标已核对，空白检查通过。需求池相对本轮基线仅增加一行；允许文件外的 63 个既有改动文件摘要保持一致，无新增越界文件。
- 本轮未修改产品代码、未运行产品构建或浏览器测试，不声明页面重构完成。文档核查结果与源码摘要记录于 `evidence/web-ui-consistency/document-review.json`（未入库）；按用户本轮授权完成任务补充后停止，后续实施沿同一 Feature 推进。
