# 即时工作台：无活动切片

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
