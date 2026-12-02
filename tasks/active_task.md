# 即时工作台：诊断交付本地提交

- 当前Task：C1，用户明确要求“提交代码”，授权将本会话独立诊断Agent、交互工作台及相关部署/连接修复提交到本地Git。
- 最后Atomic Slice：C1/S1，2026-12-02 15:20–15:35（北京时间），15分钟；提交清单已冻结，最后执行本地Git提交后停止。
- 业务意图：将已验收的诊断交付形成可追溯的本地提交。
- Non-Goals：不修改产品行为，不重跑已通过且源码未变的验收，不调用模型，不推送远端。
- 允许文件：本切片编辑tasks/active_task.md及src/workspace/app.js的一处暂存检查发现的行尾空格；仅做空白清理，不改行为。Git暂存/提交范围为当前已核对的诊断Agent、工作台、Web/探索联动、部署模板、测试、用户说明及任务归档改动。evidence、构建产物、私有配置/凭证及运行数据排除。
- 验收：核对git status/diff与归档证据；对照最后标准验收源码摘要检查变化；检查暂存清单、真实私有凭证未纳入及git diff --cached --check；本地commit后核验HEAD和工作区状态。无需新外部服务/权限。
- 停止条件：本地提交成功，提交内容与授权范围一致，工作区干净；不执行git push。
- 复核证据：最后标准run 20261202T063754Z-49dc6613为8选中/执行/通过、0失败/跳过/未执行；当前1311个验收源码文件摘要全部一致。F4/F5完整验收和真实模型证据沿用下方记录及归档规格，未重新调用模型。
- 提交清单：独立诊断Agent、工作台及Web/探索接入、一键部署和8081/来源连接修复、配套测试/用户说明/完成归档。89个候选路径含两份规格归档，Git识别为87个变更文件；无构建/运行数据或evidence。真实私有凭证逐值匹配及私钥模式检查均为0命中，C++版权头检查通过；暂存后发现新文件app.js一处行尾空格，清理后复核暂存diff及重建静态包。
- 最终复核：app.js与已验收源码仅一处行尾空格差异，标准UI及独立包重建通过，输出app.js/index.html/style.css与已验收字节摘要全部相同；无需重复行为测试。暂存检查通过后执行本地提交并核对工作区，不追加产品改动。
- 状态：提交准备与内容冻结完成；按用户本次明确授权执行本地提交，提交号由Git历史记录。该授权覆盖此前完成记录中的“未提交”，不包含远端推送。

## 上次来源连接修复记录

- 当前Task：D4，用户截图反馈来源无法选择；关联已归档diagnosis-workspace的页面连接体验缺陷。
- 最后Atomic Slice：D4/S1，2026-12-02 14:33–14:53（北京时间），20分钟；已完成，WIP=0，不进入其他Task。
- 业务意图：在数据来源卡片内完成连接，明确显示加载、失败与空目录状态，连接后可选择真实来源和批次。
- Non-Goals：不改变认证/授权或来源契约，不自动保存/填入浏览器凭证，不改主系统进程/端口/模型，不调用模型或新增来源。
- 已核查：8081/workspace/health为200 ready；真实Chromium初始source仅一个“请连接服务”选项且仍可点击，卡片无连接按钮。顶部连接弹窗填入既有私有凭证后14.666秒成功，19来源、DNS批次1个、零异常，凭证输入框清空。问题为未连接状态缺少就近入口与反馈，而非目录后端故障。
- 最小方案/风险：来源卡片新增连接按钮及可访问状态文本，复用同一认证弹窗；空目录禁用来源选择，连接期间显示加载并防止重复提交，失败就近显示原因和重连。仅静态UI与浏览器回归，保持保存报告部分可用及既有会话范围锁定。
- UI契约：初始显示“尚未连接服务”且来源/批次禁用；就近按钮与顶部按钮打开同一弹窗；连接中显示“正在加载数据来源”；成功显示可选来源数并启用来源；失败保留明确错误及重连入口，零可选来源与失败区分；选定来源后加载真实批次。凭证仅内存保留。
- 允许文件：src/workspace/index.html、src/workspace/app.js、src/workspace/style.css、src/tests/test_diagnosis_workspace/browser.mjs、src/tests/test_diagnosis_workspace/test_entry.py、docs/diagnosis-workspace.md、tasks/active_task.md、evidence/diagnosis-workspace/source-connect/（本地忽略）；build/output/diagnosis及静态包由标准target生成。此前所有未提交修改保留。
- 测试锚定：先扩充既有真实Chromium入口用例断言就近入口、初始禁用、失败/空目录/恢复、加载状态与批次，再实现；原有独立与内嵌交接、报告编辑/导出、窄屏检查保留。
- 验收命令：cmake --build build --target flowsql_diagnosis_workspace_ui diagnosis_workspace_package -j4；FLOWSQL_TEST_CONFIG=/root/.config/flowsql/gateway-testing-environment.json FLOWSQL_TEST_AGENT_PYTHON=/root/.local/share/flowsql/diagnosis-manual/venv/bin/python tools/test.sh integration --location native --filter '^test_diagnosis_workspace_(entry|conversation|recovery|delivery)$' --jobs 1；git diff --check及文档链接检查。先通过entry得到红灯锚定，再执行完整定向清单。
- 选择依据/依赖：entry覆盖当前来源连接、真实鼠标键盘及双入口；conversation/recovery覆盖会话锁定及重连；delivery验证独立静态包。均用既有隔离SQLite/F1/F2/Agent夹具及Chromium，entry需要中文字体/pdftotext，Agent使用已安装依赖环境、模型为确定性夹具；无需外部数据库/Kafka或付费模型。
- 运行验收：静态包更新无需重启服务；在现有8081与独立入口刷新真实Chromium，使用当前私有凭证验证就近连接、来源/批次和失败反馈，截图/摘要归本地evidence，不输出秘密。
- 停止条件：新增断言红转绿、定向四用例全绿、现有8081和独立入口真实来源可选；更新用户说明与工作台后停止，不进入其他Task。
- 状态：已完成。静态包已更新并由现有服务直接提供，未重启主系统或诊断进程；用户刷新即可看到来源旁的连接入口。
- 红灯锚定：首轮初始禁用断言失败，但用例原失败截图处理对未发生点击的undefined再抛异常；仅修正该诊断记录为null后重跑，run 20261202T063423Z-37188f0f明确失败于source.disabled的false !== true，见red-assertion.log。
- 构建/回归：UI及独立包标准target成功；标准integration run 20261202T063754Z-49dc6613为4业务+4环境检查，共8选中/执行/通过，0失败/跳过/未执行，源码与产物在验收期间稳定。入口覆盖初始/新建未连接、就近按钮、目录加载中/禁止重复连接、错误凭证、空授权目录、重新连接恢复、实际批次、内嵌交接与窄屏点击；既有报告编辑/导出、会话及恢复均通过。
- 真实入口：现有8081内嵌和18818独立页面均通过真实鼠标键盘从来源旁连接，分别11.559秒与11.959秒加载19个来源，DNS运行批次1个，零页面异常，连接后凭证输入框清空；未发送调查或新增模型调用。
- 检查与审查：JS语法检查、Python AST、既有隔离工具环境Ruff检查及格式检查、文档本地链接2项与git diff --check通过。系统python3无Ruff模块，使用现成工具执行检查，未安装/修改运行环境；仅审查本切片改动，未改依赖声明或外部契约。
- 证据：evidence/diagnosis-workspace/source-connect/下red.log、red-assertion.log、build.log、regression.log、live-browser.json、双入口连接前后截图、lint-checks.log及源码/产物manifest.json；全部忽略提交，无秘密。用户凭证和已有数据保留，无提交或推送。

## 上次主服务冲突处理记录

- 当前Task：D3，用户报告Kafka DEFAULT_STATE_ALREADY_IN_USE和Worker 18900端口占用；关联已归档diagnosis-workspace的部署验收收尾。
- 最后Atomic Slice：D3/S1，2026-12-02 14:10–14:25（北京时间），15分钟；已完成，WIP=0，不进入其他Task。
- 业务意图：释放Agent上次验收遗留的主服务实例，让用户在自己的终端启动8081主系统。
- Non-Goals：不修改Guardian/Kafka实现，不删除锁或状态，不更改凭证，不重启独立诊断五进程，不再后台启动主系统，不新增模型调用。
- 允许文件：tasks/active_task.md、docs/diagnosis-workspace.md、evidence/diagnosis-workspace/duplicate-start/（本地忽略）；此前未提交修改全部保留。
- 已核查：主Guardian 1066718的boot/start身份与上次main-process.json一致；同进程组1066718的all 1066722占有8081/18800/18803和Kafka默认状态，Worker 1066726占有18900。用户报错PID已退出，独立诊断进程均为其他进程组。Kafka代码对.owner.lock使用非阻塞flock，第二套服务因此失败。
- 最小方案与影响：核对主任务无运行态和进程组身份后，对本次验收拥有的进程组发送SIGTERM，覆盖Guardian、服务及Worker的shell子进程；等待有界退出。仅释放本次验收实例，持久数据保留，用户自行前台启动。文档说明主系统只启动一套。
- 运行契约：默认Kafka状态在HOME/.local/state/flowsql/kafka（以实际进程环境为准）；独立诊断监听18815–18820且不受本次停止影响；仅PID与记录身份一致才发信号，其他实例不处理。
- 验收命令/依赖：native /proc身份与进程组检查；真实HTTP只读任务状态检查；有界SIGTERM后检查原进程组无存活成员及8081/18800/18803/18900/18910释放；对既有.owner.lock尝试非阻塞flock并立即释放；python3 tools/diagnosis_manual.py status验证五进程健康；git diff --check及文档本地链接检查。无需编译或数据库/Kafka外部依赖，不调用模型，不重复已有模块回归。
- 停止条件：已拥有的主服务进程组退出，Kafka锁与端口释放，独立诊断健康，文档和工作台完成；若出现新用户实例则保留并验证其就绪，不将其当作残留杀掉。
- 状态：已完成。主系统保持停止，交还用户终端执行./start.sh；独立诊断保持运行。
- 完成证据：HTTP分页核对54条持久任务及7条流任务列表，均处于终态；身份复核通过后仅对本次验收进程组1066718发送SIGTERM，0.256秒退出，Guardian/all/visualization/shell/Worker无存活成员。
- 资源验证：原Kafka锁实际持有者为all 1066722；停止后对既有.owner.lock非阻塞加锁并立即释放成功。8081/18800/18803/18900/18910全部无监听，未删除锁文件、状态或数据，未再次后台启动主系统。
- 独立诊断回归：python3 tools/diagnosis_manual.py status返回0，framework/agent/exploration/workspace/web五服务正常。只读SQLite补充核对持久任务各分组计数与上次启动前一致；文档本地链接2项及git diff --check通过。
- 变更：只补充主系统单实例使用说明及本工作台，无产品代码改动，因此未编译或重复无关模块回归。证据为evidence/diagnosis-workspace/duplicate-start/下tasks-before.json、stop.json、release.json、diagnosis-status.log、task-state-after.json及docs-check.log，全部忽略提交，无秘密。

## 上次8081接线修复记录

- 当前Task：D2，修复已归档Feature的原生Web部署接线；用户追问原8081是否继续使用，按既有主入口修复延续诊断Feature及缺陷修复授权。
- 最后Atomic Slice：D2/S1，2026-12-02 13:50–14:10（北京时间），20分钟；已完成，WIP=0，不进入其他Task。
- 业务意图：8081现有智能诊断菜单直接打开已部署的工作台；18820保留为独立手测入口。
- Non-Goals：不调整现有探索上游，不重新安装前端依赖，不执行新模型调查；不启动多进程或容器部署矩阵。
- 契约：原生Web选项保留port=8081及当前配置，增加workspace_upstream=http://127.0.0.1:18818；诊断依赖一键部署已运行的18818适配服务，凭证和会话沿用同一后端。
- 允许文件：config/deploy-single.yaml、config/deploy-multi.yaml、src/tests/test_framework/test_native_deploy_config.cpp、docs/diagnosis-workspace.md、tasks/active_task.md、evidence/diagnosis-workspace/main-entry/；build/output/config中两份部署文件由标准target生成。此前未提交修改全部保留。
- 事实与最小方案：8081实际WORKSPACE_NOT_CONFIGURED，源/产物/进程选项均缺workspace_upstream；18818已ready。补齐两份共享原生Web配置，既有原生配置测试断言上游并检查同步产物；框架仅启动时解析配置，无热加载，验收后对当前本地Guardian执行一次优雅重启。
- 验收：cmake -B build src；cmake --build build --target test_native_deploy_config -j4；FLOWSQL_TEST_CONFIG=/root/.config/flowsql/gateway-testing-environment.json tools/test.sh unit --location native --filter '^test_native_deploy_config$'；clang-format --dry-run --Werror该C++；git diff --check。标准测试不需要外部数据库/Kafka。
- 运行验收：重启前分页核对批任务及流任务无运行态，记录进程身份；保持私有配置、元数据和上传目录，优雅停止当前Guardian及子服务，再以相同命令/目录/环境启动。实际HTTP验证8081诊断页/静态包/health、原探索与管理API，Chromium真实连接读取来源/会话/报告，不调用模型；本地日志和摘要归evidence。
- 停止条件：配置测试全绿，8081真实内嵌诊断连接与既有主入口就绪；若存在运行任务或具体不可自主解决的进程问题，保留配置和证据，说明阻塞，不中断用户运行任务。
- 状态：已完成。主入口为http://127.0.0.1:8081/diagnose，18820独立手测入口保留。
- 测试锚定：新增断言在单/多进程模板均按预期失败，red.log记录exit=1；补齐两份Web配置后，定向构建通过。标准unit run 20261202T055329Z-5716788c为1选中/执行/通过，0失败/跳过/未执行；clang-format、diff空白及文档链接检查通过。只验证共享原生部署配置，未启动多进程矩阵或重跑无关模块。
- 实际进程：检查时原主Guardian已退出，8081/18800/18803/18900/18910均空闲；未向原进程发送停止信号。按原start.sh标准入口启动主服务，当前Guardian PID=1066718，身份及日志位置见本地main-process.json。用户channels、meta、uploads继续使用原路径，全部持久任务分组计数/状态与启动前一致。
- HTTP：8081的/diagnose、/diagnosis/、/workspace/health、/exploration/、/api/version、/api/channels/list全部200，工作台ready。附带探测曾误用不存在的/api/channels而404，核对既有路由后改用/api/channels/list；未为该错误探测修改产品。
- Chromium：实际8081内嵌页面填写凭证连接成功，19个来源、2会话、3报告，连接11.484秒、零页面异常、连接后输入框凭证清空。未发送调查或新增模型调用。
- 证据：evidence/diagnosis-workspace/main-entry/下configure/build-red/build-green/red/regression日志、http.json、browser.json/截图、任务状态前后对比及源码/产物摘要manifest.json；证据忽略提交，无秘密。无自动提交或推送。

## 上次手测部署排查记录

- 关联Feature：已归档的diagnosis-workspace；用户反馈智能诊断WORKSPACE_NOT_CONFIGURED，并已在终端执行一键up，询问构建状态。
- 最后Atomic Slice：部署排查D1/S2，2026-12-02 13:30–13:45（北京时间），15分钟；已完成，WIP=0，不进入其他Task。
- 业务意图：核验正在执行的部署、给出可用诊断入口及明确的构建进度查看方式。
- Non-Goals：不改模型或追加付费调用；不重启用户另外启动的8081主服务；不扩大默认部署或容器矩阵。
- 允许文件：tasks/active_task.md、docs/diagnosis-workspace.md、evidence/diagnosis-workspace/deployment-check/（本地忽略）。已有Feature未提交修改全部保留。
- 已核查：8081的/diagnosis/实际HTTP503、code=WORKSPACE_NOT_CONFIGURED；运行参数及deploy-single.yaml均无workspace_upstream。用户的一键up另在执行cmake/gmake，prepare.log持续推进，默认目标Web端口18820。
- 验收：检查现有up进程及prepare.log；python3 tools/diagnosis_manual.py status；对18818/diagnosis/、18820/diagnose、18820/diagnosis/、18820/workspace/health发起真实HTTP检查。静态包与内嵌页面检查无需模型调用。
- 依赖与位置：native既有用户部署；私有运行目录/root/.local/share/flowsql/diagnosis-manual，复用其中配置但不输出凭证；构建由用户当前up进程执行，不并发启动第二次构建。
- 停止条件：一键部署五进程及HTTP检查通过，文档说明构建进度与8081/18820的区别；若当前构建失败先记录实际错误并在本切片边界内定位，必须修改产品代码时先冻结下一切片。
- D1/S1检查点（13:15–13:30）：进行中且检查点通过；确认8081缺上游，一键部署进程正常，探索npm依赖6分钟、Web依赖5分钟，工作台与Web均构建成功；用户说明补充进度查看与入口区分，本地链接和diff空白检查通过。
- D1/S2执行步骤：等待当前up完成安装/启动；执行上述status与HTTP验收，使用既有Chromium验证双入口的实际工作台加载；只读取历史和来源，不发送调查请求。
- 完成证据：用户当前up已退出并留下五个正常运行的服务；status返回0，模型仍为gpt-6.1-sol，就绪检查未调用模型。
- HTTP验收：18818/diagnosis/、18820/diagnose、18820/diagnosis/均200 HTML；18820/workspace/health为200 ready。原8081仍为503 WORKSPACE_NOT_CONFIGURED，根因是该服务无workspace_upstream；未改动或重启它，手测使用一键部署18820入口。
- 实际Chromium验收：双入口真实输入凭证并连接成功，各19个可选来源、2会话、3报告，零页面异常。第一次20秒自动观察窗口不足以覆盖大结构目录分页；网络日志证实413后自动缩页并继续200，完整连接分别33.323秒与28.905秒，未改变产品超时/断言或发送调查请求。
- 本地证据：evidence/diagnosis-workspace/deployment-check/下http.json、browser.json、双入口截图与manifest.json；均忽略提交，无私有凭证或模型Key。
- 本次只更新工作台与用户说明；文档本地链接和git diff --check通过，未运行与本次配置/使用问题无关的模块回归，未提交或推送。

## 上次Feature完成记录（历史证据）

- 用户授权：完整实施交互诊断工作台与探索联动；已按T1→T4完成并归档至[Feature规格](archive/feat-diagnosis-workspace.md)。不进入其他Feature，不提交或推送。
- 最后切片T4/W11：2026-12-02，15分钟；允许修改工作台、该Feature规格/归档、Backlog、诊断Epic、README及工作台用户说明；只整理验收/状态/链接，无产品代码改动。停止条件已满足。
- 交付：独立静态包与现有Web内嵌共用工作台；准确探索交接和新观测确认；对话/表图/选区范围内追问；历史证据只读探索；人工报告编排、修订冲突草稿和Markdown/PDF；断网、取消、Agent重启与稳定请求恢复；一键正式五进程部署。

## 验收清单与最终证据

- 定向构建：标准`cmake -B build src`；workspace/Web/visualization/exploration、独立workspace/Agent包、F2契约/存储和DataFrame目标通过。详见本地`evidence/diagnosis-workspace/w8-final-build.log`、`w9-package-final.log`、`w10-exploration-build.log`。
- 21项业务回归：workspace contract/evidence/entry/conversation/recovery/delivery；Agent contract/lifecycle/delivery；artifact store/contract/renderer/browser/export_renderer/export_browser；visualization entry/compute/client/chart/experience/dataframe_workflow。依据为当前入口、共享F4范围与事件、F2渲染/导出和已有探索/计算调用链；无其他DB/Kafka/容器依赖。
- 首轮标准run `20261202T042746Z-aab7da80`：40执行，39通过、1失败，零跳过/未执行、源产物稳定。唯一失败为新增对象选择行压缩既有探索画布高度。
- 最小修复将对象选择放入结果栏弹出面板；未修改原阈值或其他计算。重跑4项受影响业务及4个fixture，run `20261202T043351Z-b78319d0` 为8/8、零跳过/未执行、源产物稳定。既有探索25项浏览器交互通过。最终21项业务逐项通过映射及产物摘要：本地`evidence/diagnosis-workspace/acceptance.json`。
- 标准执行位置native，统一配置`/root/.config/flowsql/gateway-testing-environment.json`；Agent依赖Python通过FLOWSQL_TEST_AGENT_PYTHON运行时指定；SQLite隔离fixture、真实Chromium和socket权限，无外部数据库。标准命令见`final-regression.log`、`w10-regression.log`与归档规格。
- 原模型gpt-6.1-sol/low：真实NPM Dns.pcap、正式F1/F2/F4、一键服务、真实鼠标键盘，独立调查/图形同会话追问/探索选区内嵌共3次completed。SQLite基准1条response_only，服务端实体计数1、latency_ns=NULL；三报告含claims、候选、反证、缺口及下一步；最终UI只读检查不增加模型调用。
- 模型证据：本地`evidence/diagnosis-workspace/real-20261202T042418Z/`中的browser/fact-check/review/cost、逐运行状态/报告/证据/截图及browser-final-read.json；所有evidence均忽略提交，秘密不在Git或日志中。
- 费用估算：本Feature$0.7508912；此前保守累计$33.474819，当前$34.2257102；$50授权内剩余估算$15.7742898；实际提供方账单未知，未重复执行已通过的付费路径。
- 差异审查：Ruff、全部新增C++及既有修改行clang-format、git diff --check通过；文档/归档链接复核，无兼容层或自动提交。

## 当前可手测部署

- framework、agent、exploration、workspace、web五进程均运行；`python3 tools/diagnosis_manual.py status`可核对，`up`复用部署。
- 独立：http://127.0.0.1:18818/diagnosis/；内嵌：http://127.0.0.1:18820/diagnose；探索：http://127.0.0.1:18820/explore。
- 连接凭证在私有运行目录credentials.json；[使用说明](../docs/diagnosis-workspace.md)给出操作步骤，不依赖evidence缓存。

## 隔离记录（未进入其他Task）

- 目标：[既有图形编排](archive/feat-visualization-chart-authoring.md)。真实NPM时间戳默认mean因整数超安全范围明确拒绝；合成“行数”生成的表达式被既有计算服务UNSUPPORTED_OPERATION拒绝。复现：选择npm_dns_transaction_ipv4_final，横轴outcome、纵轴行数并绘图；见w9-real-embedded.log及real-*的failure-frames.txt。F5交接契约明确拒绝表达式，当前真实验收使用count(entity_instance_id)，未夹带该问题修复。
