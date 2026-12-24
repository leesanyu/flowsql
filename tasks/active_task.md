# 即时工作台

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
