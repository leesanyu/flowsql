# 即时工作台

## 当前范围

- 状态：两个 Atomic Slice 均已完成，WIP=0；用户本次界面调整已验收，已授权创建本地 Git 提交，不推送。
- 用户授权：长期任务并入 SQL 工作台，编辑器下方以「任务历史 / 长期任务」页签切换，两边均能搜索。
- 关联：已归档 durable-task-lifecycle 的界面调整；不重新打开该 Feature，不进入恢复等后续 Feature。
- 业务意图：在同一工作台执行 SQL、查历史、管理长期任务；搜索覆盖全部记录并保留独立的分页上下文。
- Non-Goals：不改变任务执行、停止、恢复、持久定义或结果保留语义；不改其他页面。
- 连续执行：先完成历史搜索契约，再完成界面与浏览器验证；WIP=1。前次交付及用户原有改动保留，快照在 evidence/durable-task-workbench/。

## 已完成切片：历史服务端搜索

- 内部存储契约与调用方已同步，原始完整 SQL 和任务 ID 搜索、分页、状态交集、字面特殊字符及无效类型测试通过。
- 构建：search-build.log / search-rebuild.log；修改范围 clang-format 零替换（changed-format.json），diff 空白检查通过。
- 标准入口：tools/test.sh all --filter '^(test_task|test_durable_job_store)$' --jobs 1，4 项选中/执行/通过（含 2 项预检），零失败、零跳过。
- 汇总：evidence/test-environment/20261213T120616Z-2f933c8c/summary.json；首次失败系测试 ID 子串与其他 ID 重叠，保留日志并用不重叠 ID 验证同一断言。

## 已完成 Atomic Slice：工作台页签与双列表搜索

- 时间盒：30 分钟；状态：已完成，WIP=0。
- 允许修改：tasks/active_task.md；src/frontend/src/App.vue、components/Sidebar.vue、router/index.js、views/Tasks.vue、views/Jobs.vue、api/index.js；src/tests/test_task/durable_jobs_browser.mjs、test_durable_jobs_browser.py；docs/durable-tasks.md、docs/sql-workflow.md。前端路径均相对 src/frontend/src/，浏览器测试路径均相对 src/tests/test_task/。
- 界面契约：SQL 编辑器持续保留；下方 Element Plus Tabs 的任务历史/长期任务两个页签。移除顶端和侧栏长期任务菜单及独立 /jobs 路由；/tasks?tab=jobs 可直接打开长期任务页签。
- 列表契约：历史按 ID/SQL 搜索，长期任务按名称搜索；输入提交/回车/清空重置到第一页，分别保存已应用条件和页码；保存定义后同工作台切换并打开详情。搜索或翻页不打断正在执行 SQL 的结果跟踪。
- 复用：Element Plus Tabs/Input/Table/Pagination、JobEditor、UiFeedback、UiDetails、TaskResultView；Jobs 作为工作台嵌入视图，暴露 open(job) 并接受 active:Boolean 控制后台刷新。
- 测试先行：扩展现有真实浏览器断言，覆盖无菜单、两页签、双侧搜索/清空/分页及上下文保留，保留既有保存失败、冲突、运行快照、删除、重启断言。
- 浏览器验收：SQL 工作台、长期任务抽屉/弹窗；检查正常数据、空结果、长名称、加载、读取失败与重试、禁用保存、键盘；1440×1000 / 390×844 明暗主题；人工查看截图、确认宽度/对齐/主内容与辅助信息布局。
- 构建：cmake --build build --target flowsql_frontend test_durable_jobs -j$(nproc)。前切片 Task 与存储测试产物已重建。
- 最终验收：tools/test.sh all --filter '^(test_task|test_durable_job_store|test_durable_jobs|test_durable_jobs_browser|test_task_result_browser)$' --jobs 1；差异检查。
- 范围依据：修改任务历史存储查询、工作台及长期任务视图，覆盖对应 API/存储、真实浏览器和既有任务结果浏览器；不涉及 Scheduler 执行语义，不执行无筛选全仓测试。
- 依赖：统一运行时配置和 dependencies.json 原生夹具；本地临时 SQLite、隔离 DataFrame/ring、Scheduler/Task/Web 插件与端口、既有 Python Worker、Node/Chromium，使用原有 task_store / visualization_browser 锁，无外部数据库/Kafka。
- 停止条件：冻结清单全绿且截图复核、文档同步、diff 审查后 WIP=0 收口；按用户后续授权创建本地提交，不推送。

## 完成证据

- Task、存储测试、长期任务 API 测试与前端全部构建通过：search-build.log / search-rebuild.log / workbench-build.log；最终前端 workbench-layout-build.log。
- 首轮完整清单 10 项全部执行/通过（5 个功能项、5 个预检），零失败/跳过：evidence/test-environment/20261213T121201Z-f9bc6c5c/summary.json。
- 窄屏截图复核发现固定操作列覆盖其他列，已取消固定列并保留表内横向滚动。生产页面最后修改后复跑两个实际受影响的浏览器，4 项全部执行/通过，零失败/跳过：evidence/test-environment/20261213T121900Z-c6650234/summary.json；日志 browser-final-tests.log。其余三个 C++ 用例及后端没有再修改，沿用本轮完整清单证据。
- 两份通过汇总的源码及产物前后摘要完全一致；五个必需功能项均已按最终影响范围验证，没有用跳过或放宽断言收口。
- 浏览器验证：无独立菜单、页签与方向键切换、回车/点击搜索和清空、全记录过滤后分页、各自上下文及 SQL 草稿保留、过滤列表外的异步结果继续更新、两侧读取失败及重试、加载/空结果/长名称/禁用保存。
- 保留原有真实保存失败、修订冲突、两次运行快照、删除及历史保留、进程重启中断且零自动派发验证；原有任务结果浏览器也已在最终页面上重新通过。
- 已人工查看 1440×1000 和 390×844 明暗主题、两种列表、长名称、读取错误及窄屏横向滚动后操作截图；无列重叠或页面横向溢出，SQL/列表保持主要内容，错误通过既有辅助组件呈现。
- 本地证据（不入库）：evidence/durable-task-workbench/；截图 browser/，最终历史窄屏及操作截图为 history-dark-390.png / history-actions-dark-390.png，明亮主题对应文件同样已检查。
- 文档已同步 docs/durable-tasks.md / docs/sql-workflow.md；修改范围 clang-format、Node/Python 语法与 diff 空白检查通过；scope-check.json 确认原有无关 tracked diff 未改变。
- 中间失败保留在 search-tests.log / browser-recheck.log：前者为测试 ID 子串重叠，后者为搜索前后行数相同导致自动化提前选择旧行。均核查实际数据/截图后修正用例，增加目标身份和加载完成断言，最终重新通过。
