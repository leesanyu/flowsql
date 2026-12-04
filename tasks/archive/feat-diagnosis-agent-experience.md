# Feature：问题驱动的诊断 Agent 工作台（diagnosis-agent-experience）

状态：`[x]` T1–T4 完整验收并归档；优先级 P1；创建日期：2026-12-03；完成日期：2026-12-05。
所属[诊断 Epic](../specs/epic-llm-skill-diagnosis.md)：F8；依赖 [F6](../archive/feat-agent-source-correlation.md)、[F7](../archive/feat-diagnosis-investigation.md)，复用已交付 F2/F5。
用户于 2026-12-03 认可[交互原型](../../src/frontend/public/diagnosis-prototype.html)，作为正式页面的信息结构、视觉与交互基准。

## 业务意图与 Non-Goals

让 FlowSQL 用户在统一明暗主题中从问题开始调查，理解 Agent 正在做什么、采用什么 Skill、得到哪些证据，
随时补充线索或调整关注点，并按需打开证据详情和生成报告；首次进入无需先猜表名、手填服务地址或反复配置凭证。

- 不把原型定时器、示例数据、演示下一步或硬编码结论接入正式页面；可保留独立原型供设计对照。
- 不另建 Agent、图表引擎、报告存储或全平台登录/RBAC；真实语义以 F6/F7/F2 契约为准。
- 不重做仪表盘/通道/SQL/探索页面；不移除独立工作台、探索往返、证据阅读、报告编辑及 Markdown/PDF 导出。
- 不将切换 iframe 技术作为验收目标；使用既有嵌入桥接同步主题和上下文即可，产品体验由实际行为验收。

## 原型冻结与正式化边界

| 原型认可项 | 正式页面要求 |
| --- | --- |
| FlowSQL 导航与明暗主题 | 复用主站主题 token、字体、按钮、边框及密度；内嵌只保留一个品牌/导航头；独立入口提供自身主题开关。 |
| 可收起的调查历史 | 支持真实分页、切换与恢复，显示问题、阶段及时间；报告按需列出摘要，不逐条读取完整报告。 |
| 中央对话与调查记录 | 问题、计划、已采用 Skill、阶段动作、证据和判断按调查顺序呈现；运行中仍可输入。 |
| 紧凑上下文 | 数据域、时间、关注对象按需展开；唯一域自动选择，来源由 Agent 发现，不要求选择具体表/批次才能提问。 |
| 证据就地出现 | 已保存的中间表图在对应步骤可见；点击打开详情，默认无常驻空白结果栏。 |
| 详情抽屉 | 展示真实来源、查询、时间、说明修订、关联条件、覆盖率及限制；窄屏覆盖显示且能关闭/返回。 |
| Skill 可见 | 名称、用途、采用原因、实际步骤与产物可查看；未安装/不适用的方法不能显示为已执行。 |
| 继续交互与报告 | 补充、待输入回答、暂停/继续、证据追问、按需报告都由服务状态驱动；保存/编辑/导出保留真实修订。 |

默认空态只有清晰问题入口和少量可执行示例；去除长期占位的说明框、内部修订/事件编号与重复连接提示。
技术细节放在可展开的证据/运行详情中；错误、权限与缺少数据必须就地解释并提供可执行恢复路径。
完整 Markdown 回答和证据引用可阅读/点击；渲染需过滤不可信 HTML/链接，不把模型内容当作页面指令。

## 核心数据与集成契约

```ts
interface WorkspaceBootstrap {
  auth_state: 'authenticated' | 'login_required' | 'setup_required';
  principal?: { id: string; display_name: string };
  domains: AccessDomain[]; capabilities: string[];
  services: {
    data?: { state: 'ready' | 'unavailable' | 'unauthorized'; source_count?: number; code?: string };
    agent?: { state: 'ready' | 'unavailable' | 'unauthorized'; code?: string };
  };
}
interface InvestigationDraft {
  draft: string;
  selected: { selection_id: string; evidence_id: string; report_id?: string } | null;
  context: Record<string, unknown> | null;
  scopeEdited: boolean;
  pending: {
    path: string; body: { request_id: string; text: string };
    inputText: string | null; contextDraft: unknown;
  } | null;
  control: { sid: string; action: string; body: { request_id: string } } | null;
}
type WorkspaceMessage =
  | { type: 'diagnosis-ready' }
  | { type: 'diagnosis-theme'; payload: { theme: 'light' | 'dark' } }
  | { type: 'diagnosis-handoff'; payload: ExplorationHandoff }
  | { type: 'diagnosis-session'; payload: { session_id: string } }
  | { type: 'diagnosis-return'; payload: { session_id: string | null } };
```

- F7 是会话、计划、Skill、活动及待输入状态的唯一来源；F2 是保存证据、选区和报告的唯一来源；页面不独立推断终态或另算统计值。
- 页面将 accepted 的补充显示为“待应用”，收到 applied 后再更新关注点；等待、执行、失败、取消、暂停、完成明确区分。
- 历史切换递增 generation，晚到结果不能覆盖新会话；草稿/待确认请求按会话保存，重试复用原 request_id。
- 事件窗口失效时重建真实活动投影并恢复光标，保留输入草稿与所选证据；不全量重绘输入区打断用户操作。
- 来源目录按需发现/分页，详情按需加载；历史报告只请求摘要，展开后才取完整内容，避免列表 N+1。
- 中间证据可直接 `save_selection {request_id,evidence_id,rows,fields?}`，无需创建报告；与报告选区的report_id/report_revision/block_id分支互斥。服务端从保存证据重建值和字段来源，不接受客户端values/context_revision。返回selection_id，工作台只绑定身份并将其加入focus.selection_refs；NULL/精确整数及关联输入来源保持。
- 会话草稿/选区/未知发送及控制请求按主体与会话隔离，创建回执只确认原槽位；程序触发报告的inputText为null，不清空仍在输入的问题。
- 探索选区进入时保留准确数据语义，将选区作为关注点；后续仍可在授权域内发现其他来源。

### 身份、连接与部署

当前主站的 admin/在线文字不能作为已认证身份。正式工作台通过同源 bootstrap 取得真实连接状态和可用能力。

当前HTTP契约为 `GET /workspace/bootstrap`、`POST /workspace/login {principal,secret}`、`POST /workspace/logout {}`。部署通过 `auth_file` 指定独立私有配置，声明来源origin、Cookie传输模式、有效期及主体到F1/F7环境凭证的绑定；登录凭证至少32字节。每次登录轮换随机会话，浏览器只收到HttpOnly Cookie，服务重启后明确重新登录。普通工具/控制请求不再接受浏览器Bearer身份，POST要求Origin与当前Host及配置完全一致。主站代理保留Host/Origin/Cookie及Set-Cookie；HTTPS部署必须Secure，本地HTTP仅允许loopback。

- 上游地址及 F1/F7 凭证由部署侧配置，前端不接收这些秘密；绑定必须把同一工作台主体映射到明确的上游主体。
- 浏览器使用受限工作台会话；已认证进入后自动恢复，刷新不再输入两套 Token。尚无会话时使用一次明确的诊断登录，不伪造主站 SSO。
- 登录与会话交换必须验证部署配置的主体凭据；服务端保存上游委托，Cookie 为 HttpOnly，按部署传输配置 Secure/SameSite、过期与注销，并验证写请求的同源/CSRF 边界。
- 本地受信部署和 HTTPS 部署的行为在配置与测试中明确；不得为去掉连接表单而匿名代发高权限请求。
- 缺少部署配置显示 setup_required 并指向管理员说明；网络失败、身份失效和数据域为空分别呈现，不都称为“未连接”。
- 独立与内嵌入口共用主体和能力契约，桥接只接受已配置 origin 与实际父窗口；主题消息不能携带身份或权限。
- build/install/up 的职责拆分保留；正式交付同步单实例部署模板与说明，不恢复 up 隐式构建/安装。

## 主链路

1. **从问题开始**：主站或独立入口 → 同源 bootstrap/必要的一次登录 → 唯一域自动采用 → 输入问题 → 展示真实计划/Skill/活动 → 中间证据就地出现 → 打开详情或补充线索 → 按需生成、编辑及导出报告。
2. **从证据继续**：探索选区或历史会话 → 恢复上下文与活动 → 选择证据追问/调整关注点 → F7 确认应用且保留关联来源 → 暂停/继续/刷新后仍可回看 → 历史证据回到探索。

## Feature Task

- [x] **T1：交付真实身份与宿主上下文衔接，使用户进入诊断后获得一致主题和明确连接状态，无需反复填写服务地址与两套凭证。**
  验收：bootstrap/登录/过期/注销/权限绑定、无秘密下发、同源写入保护；主站明暗同步、独立主题、单一页头和部署模板。
- [x] **T2：交付以问题和调查过程为中心的主界面，使用户能看见实际采用的 Skill、查询进展和中间证据。**
  验收：原型信息结构落地；无表名启动；真实活动/状态/Markdown/Skill；默认无空白右栏；证据按需详情，桌面和窄屏可操作。
- [x] **T3：交付不中断上下文的连续调查，使补充、选区追问、待输入、暂停/继续和历史恢复保留正确的多来源范围。**
  验收：运行中输入、消息待应用/已应用、明确提问回答、关联选区、探索往返、会话隔离、刷新/断网/窗口重建及分页历史。
- [x] **T4：交付按需报告与正式部署验收，使认可的原型体验在真实服务上完成调查、复核、保存和分享。**
  验收：真实 F1/F2/F7 三来源链路、用户中途纠偏、按需 MD/PDF 与人工修订冲突、独立/内嵌入口及当前使用说明；正式页面无模拟流程。

## 验收矩阵与依赖

| 场景 | 关键断言 |
| --- | --- |
| 视觉与信息结构 | 1440px、2048px 明暗主题与 390px 窄屏；无横向溢出、重复品牌头或空白常驻证据栏；键盘可操作且焦点可返回。 |
| 问题驱动 | 仅输入问题即可开始；无具体表名/run 必填；域与关注点可见，Agent 真正发现三个关联来源。 |
| 过程与 Skill | 页面中的步骤/状态/技能/证据逐条对应服务记录；queued 不显示完成；失败可见；实际 Skill 详情而非固定徽标。 |
| 运行中纠偏 | 输入始终可用；待应用与已应用清晰；暂停不误示完成；关联证据追问后仍可查询其他获准来源。 |
| 恢复与列表 | 刷新恢复活动/会话；切换不串话；事件窗口失效不丢依据；列表分页不遗漏且不逐份读取完整报告。 |
| 身份与连接 | 未登录不能查询；刷新会话有效；上游 Token 不进入页面/存储/日志；配置缺失、身份失效、断网与空域分别处理。 |
| 证据与交付 | 数值/来源/查询与后端一致，候选不冒充根因；报告按需生成、冲突不覆盖；MD/PDF 内容一致且保留全部来源。 |

- 标准入口：`tools/test.sh unit|integration --filter '<工作台冻结的受影响用例>'`；构建只选工作台、前端、实际改变的代理/服务及分发 targets。
- 必需回归：工作台契约/入口/对话/恢复/分发、宿主桥接、探索交接/选择、F2 渲染/编辑/导出和身份边界；不默认全仓测试。
- 浏览器夹具使用真实 F1/F2/F7、隔离数据与确定性模型验证交互；另以已授权真实模型完成产品场景，二者证据分别记录。
- 浏览器检查覆盖鼠标、键盘、IME 输入、弹层焦点、主题刷新和失败恢复；不能仅检查 DOM 文案存在。
- 原型 29 项检查是设计参考，不能替代正式服务端权限、跨源执行和真实模型验收。
- 证据放在 `evidence/diagnosis-agent-experience/`，正式用户说明维护既有诊断说明并由 README 链接。

## 完成证据

- T1：受限Cookie、主体委托、真实bootstrap、登录过期/注销、同源写入保护、无上游秘密下发、主站/独立主题与部署配置通过。最终调用方run `20261204T145305Z-a843a7f7` 12/12零跳过；身份并发收尾复测 `20261204T161122Z-28f34000` 2/2通过。
- T2：中央调查记录、Markdown安全、真实Skill/活动与中间证据、按需详情/报告、历史摘要分页、1440/2048明暗主题和390窄屏、八类图表及编辑导出通过。完整清单各项最新记录见本地 `workbench-details.md`；收尾Skill排版/process_ui与连续调查当前通过 `20261204T160840Z-baebaddd`，其中身份夹具初始化时序问题修复后的通过记录见上项。
- T3：运行中待应用→已应用、暂停/继续、真实待答问题、中文IME/换行、按会话草稿、迟到结果隔离、直接证据选区及NULL追问、刷新/断网/进程中断、真实409窗口重建和24条会话分页通过。共享选区契约run `20261204T154945Z-36724053` 16/16；完整连续调查回归 `20261204T155455Z-61fa33f7` 14/14；均零跳过。
- T4：从安装包启动的真实F1/F2/F7与原gpt-6.1-sol/low，在正式浏览器无选表启动，运行中纠偏、必要澄清、真实Skill和三表左关联、按需报告、MD/PDF及主站内嵌全部通过。run `20261204T160221Z-bdbb2172` 2/2零跳过；独立SQL逐行核对5条销售及112/51已知金额汇总，11条claims核对与内容人工复核通过，保留NULL/未知客户/反证和非事务快照限制。本轮估算$1.0374308，含此前累计$37.1075638，低于用户$50授权；实际账单未知。
- 已显式build/install/up更新现有手测实例；私有备份后一次性整理3会话/4消息，10证据/4报告/1选区的身份与内容摘要保持，来源引用由当前服务验证。原Guardian保留并重载8081主角色，其他角色与7个已停止流任务保持；18818/18820/localhost:8081实际登录、旧调查/报告、主题和刷新检查通过，未调用模型。重复up两次约1.2秒，进程身份及prepare.log不变。最终Agent契约（含manual命令92例）和独立分发run `20261204T162836Z-68611f0e` 4/4零跳过。
- 构建成功，改动范围Node/Ruff/clang-format/diff检查通过；既有Arrow Close返回值编译提示及第三方npm弃用提示未扩展为本次修改。未默认执行全仓或容器矩阵；正式包未接入原型演示数据。所有过程证据在 `evidence/diagnosis-agent-experience/`，私有备份路径仅由本地清单定位，均未入库。当前说明见[交互诊断工作台](../../docs/diagnosis-workspace.md)。
