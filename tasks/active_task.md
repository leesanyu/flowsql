# 即时工作台

2026-12-24 · WIP=0 · 文档整理 / Atomic Slice：已完成 Feature 分类归位，已完成

- 业务意图：将需求池待办区中已完成的窗口后算子组合、非网络指标持续消费，分别移入“任务、通道与 Web 管理”和“基线分析与预测”，同步待办说明。
- Non-Goals：不改功能实现、既有验收结论、归档规格和未完成 Feature 的状态，不提交。
- 允许文件：tasks/active_task.md、tasks/product_backlog.md；保留进入本轮时已有的其他工作区差异。
- 验收：核对待办区无已完成项、两项各出现一次且章节正确、条目内容及归档链接不变；运行本地链接检查和 git diff --check。仅文档条目移动，无受影响构建或运行时测试。
- 依赖：本地 Python 与 Git，无外部服务。时间盒10分钟；上述检查通过后记录完成并 WIP=0 停止。
- 完成：两项已归入对应章节，待办区只保留两项未完成需求；条目唯一、内容和归档链接保持一致，本地链接检查与 git diff --check 通过。已更新15项近期主线全部完成的说明；本轮仅修改上述两份文档，未提交。

2026-12-24 17:52 · WIP=0 · [非网络指标持续消费](archive/feat-published-metrics-poll.md) 已完成并归档

- 连续授权范围 T1–T3 全部完成。新增 PostgreSQL 门店结算生产者、发布适配器和可运行配置，正式加载/原数据库分页/托管结果与模型/位置、完整桶及范围隔离通过；跨进程恢复与持续进程完全对照，九类失效拒绝且保存状态不变。
- 冻结影响验收 `20261224T094441Z-406b7bcc` 13/13（业务6、环境6、共享夹具1），含 NPM poll、普通 snapshot 和独立发布契约。加强原前缀重读、非空预测并直接使用交付 JSON 后，最终 `20261224T095021Z-ca9a143d` 6/6，零失败/跳过/遗漏；两轮间仅零售测试二进制变化。标准日志、构建、性能两轮样本和切片工作台保存在被忽略的 evidence/published-metrics-poll/。
- 222份共享源码摘要变化0。格式、JSON/YAML、本地链接、规格尺寸和diff检查通过；边界为原生受管Docker数据库及所选用例，不声明全仓、HTTP/浏览器/镜像或1000店完整建模已验证。详见功能说明中的性能计时口径。
- 最终允许范围：生产者实现/SQL、插件注册、部署与任务样例、对应测试/依赖声明、用户说明及任务归档；共享框架、数据库、元数据、Scheduler、Baseliner和算法均无改动。未提交或推送。

2026-12-24 · WIP=0 · [窗口后算子组合](archive/feat-stream-window-pipeline.md) 已完成并归档

- 业务意图：让固定时间窗口的封窗行和停止尾窗行，在来源确认前经显式声明的无状态逐批算子变换后交付 Kafka 或数据库，保留窗口身份并可核对变换/出口失败范围。
- Non-Goals：不改窗口水位、分区分配、来源位点和检查点算法；不支持跨批状态、改行数、多实体输出、算子恢复或 Baseliner 在线建模。
- 允许修改文件：`src/framework/interfaces/istream_window.h`、`src/services/builtin/{builtin_registry_plugin.h,builtin_registry_plugin.cpp,plugin_register.cpp,CMakeLists.txt}`、`src/services/scheduler/{scheduler_plugin.h,scheduler_routes.cpp,scheduler_stream_executor.cpp,scheduler_stream_window.h,scheduler_stream_window.cpp}`、`src/tests/test_task/test_task_result_execution.cpp`、`docs/sql-workflow.md`、`tasks/{active_task,product_backlog,midterm-assessment}.md`、`tasks/archive/{feat-stream-window-pipeline,feat-window-database-sink}.md`。
- 验收命令：`cmake -B build src`；`cmake --build build --target test_task test_framework flowsql_builtin flowsql_scheduler -j$(nproc)`；定向运行 `test_task` 与 `test_framework` 中窗口/聚合用例；`clang-format --dry-run -Werror`、`git diff --check`。
- 时间盒：30 分钟；停止条件：接口、绑定前置检查、逐批变换、窗口身份/行数校验及失败阶段完成并有定向测试证据；超出范围的问题只记录。

- 完成：接口、内置直通能力、窗口逐批变换、窗口身份/行数/结构校验、取消唤醒、错误阶段摘要及文档已交付。`test_task_result_execution`、`test_kafka_execution`、`test_window_database_sink`、`test_framework`、`test_task` 全部通过；格式和 diff 检查通过。未执行需要外部受管 Kafka/数据库认证的 native/docker 矩阵。

2026-12-20 16:54 · WIP=0 · [活动窗口检查点恢复](archive/feat-window-checkpoint-recovery.md) 已完成并归档

- T1 快照、预算和存储通过 t1.log 2/2。T2 通过 t2-repeat.log 8/8（含 3 个环境检查）、real2.log 1/1。真实双分区 Kafka 进程异常退出后，第 3 代从 [2,1] 到 [5,4]，首窗 5/4/100/25/10/40，逐行对照一致。证据缓存 evidence/window-checkpoint-recovery/。
- 本轮验证缺失快照和主动停止后重新打开任务目录，记录可操作诊断、边界和证据。仅结构化 Kafka 独占 after_success 到 Kafka 事件固定窗口，无算子或跨分配恢复。无数据库恢复、历史重放或全库测试。
- 允许 src/tests/test_kafka_log_source/kafka_source_real.cpp、docs/{durable-tasks,sql-workflow,kafka}.md、tasks/{active_task,product_backlog}.md、tasks/{specs,archive}/feat-window-checkpoint-recovery.md。保留进入时已有差异。
- 已配置 cmake -B build src，沿用 T1/T2 构建目标，重建受新增测试、共享库或头文件变更影响的 cmake --build build --target kafka_source_real test_framework test_window_database_sink test_baseliner_recovery -j16。运行 clang-format --dry-run -Werror、git diff --check。
- 受管配置 --config /tmp/flowsql-test-0/flowsql_transfer_1219/environment.json --location native，tools/test.sh doctor 与 tools/test.sh all --jobs 1 均用 --filter '^(test_framework|test_kafka_execution|test_kafka_reader|test_sql_stream_windows_native|test_task_result_execution|test_durable_job_store|test_durable_jobs|test_baseliner_recovery|test_window_database_sink|test_window_database_sink_native)$'。Kafka 认证及元数据、独占读写、测试主题和组由受管 fixture 隔离并加锁；数据库用受管项目 MySQL、PostgreSQL、ClickHouse 的声明角色和测试库，从原生进程验证真实认证和所需权限。
- 选择依据为聚合及窗口执行、Kafka 读取及跨进程窗口和非窗口重启、任务结果及长期任务持久契约、共享窗口执行路径的数据库出口、规格要求的 Baseliner 独立恢复。核对 summary 全部执行并通过，环境跳过为零。30 分钟到点记录检查点，验收后归档停止，明确阻塞则记录。
- T3 核查发现 JobRecovery 对 window_checkpoint 显示空白且无法读取 manifest，JobEditor 提示所有活动窗口待核对，直接影响本任务的可见诊断。补充允许 src/frontend/src/components/{JobEditor,JobRecovery}.vue、src/tests/test_task/durable_jobs_browser.mjs。仅修改任务管理和长期任务共用编辑器的限制提示、长期任务及历次运行的恢复详情，复用 UiDetails，不调整页面骨架。主要操作为保存设置、打开恢复详情核对代次、实际起点、批次和交付、关闭返回原列表。
- 用 cmake --build build --target flowsql_web -j16，原生 Chromium、Node、受管临时 Task/Web/Scheduler，浏览器资源锁。最终筛选追加 test_durable_jobs_browser，完整清单 ^(test_framework|test_kafka_execution|test_kafka_reader|test_sql_stream_windows_native|test_task_result_execution|test_durable_job_store|test_durable_jobs|test_durable_jobs_browser|test_baseliner_recovery|test_window_database_sink|test_window_database_sink_native)$。检查明暗主题 1440 和 390 像素、空/正常/长文本、加载/失败重试、禁用、键盘与关闭后布局，截图纳入 evidence/window-checkpoint-recovery/。非目标为其他页面和通用样式变动。

## 完成检查点

- T3 构建与预检通过。最终按含浏览器的清单执行，summary.json 中 16 项选中、执行、通过一致，含 5 项环境检查，零失败、跳过和遗漏。真实 Kafka 缺失快照及停止后重启均无派发、投递或提交。故障注入和跨进程验证的分工见归档。
- 源码及二进制前后摘要一致。clang-format、Node 语法及 git diff --check 通过。浏览器操作与明暗主题、桌面和窄窗口截图检查通过。Vite 构建保留大于 500 kB 的分块提示。仅声明选中范围，未执行全仓测试。未提交或推送。
