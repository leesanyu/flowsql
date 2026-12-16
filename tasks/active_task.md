# 即时工作台 · 数据库普通聚合源端执行

## 已完成 · 整体验收与归档

2026-12-16，用户授权完成 [database-aggregate-routing](archive/feat-database-aggregate-routing.md) 全部 T1～T3，按顺序完成，WIP = 0。单库普通查询只传输源库结果，显式窗口和 DataFrame 保持统一口径。排除跨库、成本优化、表达式改写、失败重算、有限聚合直连算子、页面与部署变更。无原有 Git 改动。工作台旧快照与本次命令日志、摘要均在本地未入库 OUT 即 evidence/database-aggregate-routing/。

最终原生运行 `20261216T091025Z-46993932` 完成并通过全部 22 项业务测试和 14 项环境检查，零失败、跳过、漏跑。1440 份源码和 276 份产物摘要一致。accept-build.log、accept-doctor.log、accept.log、verified.log、batches.log 记录构建、三库预检、完整执行与四库 56 条批次结果。变动行 clang-format、版权头、Python 语法和 git diff --check 通过。未改动的 test_dataframe_workflow.cpp 在重建时有既有的 Arrow 返回值编译警告。未运行全库、其他后端的探索、真实 Kafka、浏览器和部署矩阵。已同步说明、需求池和后续依赖，按授权归档后停止，未提交。

每轮允许本工作台、当前规格及上述缓存。根目录原生执行，按 config/testing/dependencies.json 声明用例，FLOWSQL_TEST_LOCATION=native，FLOWSQL_TEST_CONFIG 复用由统一配置派生的 evidence/database-native-query/implementation/environment.json 和已启动受管三库，外部测试执行前按所选范围重新 doctor。可复用同目录 bin 中的 GNU as/ld 临时文件转写以降低挂载盘开销。CMake 入口 cmake -B build src，增量构建用已配置的同名 /fast target，变更接口时核对并重建依赖对象。每次补丁 git diff --name-only 与新增文件检查，git diff --check、变动行 clang-format 检查。失败留在当前任务，验收后记录证据再冻结下一轮，整体验收归档后停止。

## T1 · 解析与绑定规则（20 分钟）

允许 tasks/product_backlog.md、src/framework/core/sql_parser.cpp、src/tests/test_framework/test_sql_aggregation.cpp。契约沿用 SqlStatement 及 AggregateQuery，只有 DataFrame 聚合、显式固定窗口及 Kafka 窗口使用 aggregation。已登记三段数据库来源的普通查询使用 DatabaseQuery，绑定时仍要求有效通道。先用断言核对分组、HAVING、COUNT、过滤、别名、原生窗口和统一窗口，再改解析器。不改驱动、调度或结果。根目录 cmake --build build --target flowsql_common/fast test_framework/fast test_dataframe_filter/fast test_semantic_context/fast -j8，ctest --test-dir build -R '^(test_framework|test_dataframe_filter|test_semantic_context)$' --output-on-failure -j1，覆盖解析、统一计算、过滤与投影归属。仅本机临时资源，无外部数据库。通过后继续 T1 调度。

T1 当前错误待修复。t1-before.log 复现 AVG 分流，t1-parser.log 中 main.cpp:4523 仍要求 SQLite 使用本地未分组列规则，test_semantic_context.cpp:61 发现原生投影缺失单位。仅增加 src/tests/test_framework/main.cpp、src/common/semantic_context.hpp、src/tests/test_config_channel/test_semantic_context.cpp，保持 DataFrame 拒绝断言，复用现有可归属的聚合投影继承原单位，避免附加统一分组语义。重建 test_semantic_context 的依赖对象并复跑同一清单，调度切片重建共享头的其余消费者。

解析切片已完成。t1-fix.log 4/4，原生聚合按源库校验，普通投影保留单位，统一窗口仍绑定到原计划。

## T1 · 调度与结果依据（20 分钟）

允许 src/services/scheduler/scheduler_aggregation.{h,cpp}、scheduler_routes.cpp（同目录）及 src/tests/test_scheduler_e2e/test_scheduler_e2e.cpp。数据库统一计算入口只接收固定窗口，AggregateExecution 只含 plan 和 source_sql，删除按单函数重写和标量重算路径。以已绑定来源生成 native_sql/source 和去通道前缀的源 SQL，统一计算为 finite_aggregation/local；算子结果沿用阶段依据。先头文件和调度断言，后实现。保留窗口的必要投影、存储类型检查、预算和取消，不改原生驱动。
根目录 cmake --build build --target flowsql_scheduler/fast flowsql_task/fast flowsql_visualization/fast test_visualization_dataframe_workflow/fast test_scheduler_e2e/fast test_scheduler_mutation_guard/fast -j8，按 .o.d 复核 semantic_context.hpp 的剩余消费者并通过对应 build.make 重编；taskset -c 0-3 ctest --test-dir build -R '^(test_scheduler_e2e|test_scheduler_mutation_guard|test_visualization_dataframe_workflow)$' --output-on-failure -j1。覆盖真实临时 SQLite、已登记来源同步与异步、共享语义、模拟流与算子，均为本机临时资源。通过后勾选 T1 进入四库实测。

本轮同时允许仅格式化上轮 test_semantic_context.cpp 新增的两行（clang-format-diff 提示换行），重建并复跑该同名用例。

T1 已完成。t1-scheduler.log 6/6，含实际 SQLite 分类、同步执行和三语句异步批任务，调度约束与共享投影回归。t1-shared.log 为共享消费者重建，未改动的探索测试已有忽略 Arrow 返回值的编译警告，未改该测试。

## T2 · 四库传输与精度实测（25 分钟）

仅允许 src/tests/test_database/test_native_query.cpp。复用 test_native_query 的 database_driver 互斥夹具、临时 SQLite、原生受管 MySQL、PostgreSQL、ClickHouse 的 driver 配置，需专用测试表建、插、读、删权限。契约为在单次驱动调用处记录 SQL、每批 IPC 或 Arrow 行数，以同一表上直接查询对照原生与透传结果。覆盖两条报告 SQL、COUNT、分组大小写及尾空格、NULL、空集、整数精度、查询失败；先固定可验证的传输行为，后续切片在 T2 内完成 SQLite 空值和 Decimal 保真。不改测试环境和其他业务路径。
根目录 tools/test.sh doctor --location native --filter '^test_native_query$' --jobs 1；cmake --build build --target test_native_query/fast -j8，taskset -c 0-3 ctest --test-dir build -R '^test_native_query$' -V -j1。驱动失败必须只调用一次，不发布结果。通过或取得明确需修复的类型证据后冻结 T2 下一轮。

T2 传输切片已完成。t2-doctor.log 三库认证及查询正常，建表写入清理由实际夹具核实。t2-reads.log 2/2，四库加入 HAVING 前后均为一批一行，COUNT(*)=5；原生与透传同值，MySQL 大小写与尾空格样本为 2 组，其余库 3 组。无效字段执行一次，无结果。

## T2 · SQLite 空集与动态值（25 分钟）

既有 test_sql_workflow_finite 要求空输入整数 SUM 可空，原生读取器只绑定 COUNT/AVG，未定表达式在全空时报错。允许 src/framework/interfaces/idatabase_result_binding.h、src/services/database/drivers/sqlite_{batch_reader.h,driver.cpp}、src/services/scheduler/scheduler_stream_executor.cpp、src/tests/test_database/{test_sqlite_result.cpp,test_native_query.cpp}。先在已有真实驱动用例重现，后以结果列序号传递简单单表 SUM/MIN/MAX 的声明依据，只在无实际非空值时使用，由驱动读取列声明；非空按 SQLite 实际存储类型交付，未知表达式仍失败。不改 SQL、不另查明细或失败重试。
沿用 T2 三库配置和专用夹具。使用上轮 doctor 和同一环境，重跑 tools/test.sh doctor --location native --filter '^test_native_query$' --jobs 1；按 binding-consumers.log 和生成的 build.make 重建该头文件全部消费者。cmake --build build --target flowsql_database/fast flowsql_scheduler/fast flowsql_npm_basic/fast test_native_query/fast test_sqlite/fast test_framework/fast test_scheduler_mutation_guard/fast test_baseliner_production/fast -j8。taskset -c 0-3 ctest --test-dir build -R '^(test_native_query|test_sqlite|test_framework|test_scheduler_mutation_guard)$' -V -j1。覆盖真实驱动、探测与接口、SQL 解析和调度直编。共享元数据绑定和适配器其他使用方在整体验收复核。通过后进入 T2 精度。

T2 SQLite 已完成。t2-sqlite-before.log 复现第 2 列 total 全 NULL，t2-sqlite.log 5/5。整数声明实际值 2.5、空集和全空结果均按预期，一次执行。t2-shared.log、t2-sqlite-objs.log 和链接记录覆盖全部结果绑定契约调用方。

## T2 · 原生精度与四库任务结果（25 分钟）

仅允许 src/services/database/relation_adapters.h、src/tests/test_config_channel/test_semantic_queries.py。MySQL 和 PostgreSQL 原生 SUM(BIGINT) 返回 Decimal，驱动当前映射为 double。旧断言中 9007199254740995 无法精确映射，要求在驱动逐值核对，不能精确交付时报列名、错误阶段，不发布或重算；保留可精确交付的原映射和 ClickHouse 列式类型。SQLite 以实际 SUM 原生行为验证，保留窗口拒绝违规明细的用例。先用任务 HTTP 验证，再更改共享读取器。四库同一逻辑样本，测试表用原有隔离夹具创建、清理，环境与 T2 相同，database_driver、semantics_http 锁、本机回环 HTTP、真实 Python Worker 与临时 SQLite。
根目录 tools/test.sh doctor --location native --filter '^(test_native_query|test_semantic_queries|test_database|test_mysql|test_postgres|test_clickhouse)$' --jobs 1。按 build.make 重建三处 relation_adapters.h 依赖；cmake --build build --target flowsql_database/fast test_native_query/fast test_database/fast test_mysql/fast test_postgres/fast test_clickhouse/fast test_sqlite/fast test_operator_contract_host/fast test_visualization_connectors_fixture/fast -j8。taskset -c 0-3 ctest --test-dir build -R '^test_semantic_queries$' --output-on-failure -j1，再以相同命令 -R '^(test_native_query|test_semantic_queries|test_database|test_mysql|test_postgres|test_clickhouse|test_sqlite)$' -V。覆盖映射读写、四库真实调度和结果依据、透传、统一窗口与 DataFrame。通过后进入 T3。

T2 已完成。t2-decimal-before.log 确认大整数经 MySQL Decimal 映射仍误报成功，t2-decimal.log 2/2。t2-db.log 13/13，含四库原生、结果依据和驱动，t2-format.diff 为空。MySQL、PostgreSQL 可精确表示的 1.25 保留，无法按现有 double 映射精确交付的大整数与均值明确失败；SQLite、ClickHouse 直接交付精确整数和。四库窗口按相同数据验证类型、行和桶边界，源端异常后无重读。

## T3 · 工作流与探索对照（20 分钟）

允许 src/tests/test_sql_workflow/test_sql_workflow.py、src/tests/test_visualization/test_dataframe_native.py。使用已有临时 SQLite、回环 Web、Scheduler 和独立探索服务、真实插件及已有静态包，无新增服务和页面。复用 sql_workflow、flow_labeling_eal、visualization_dataframe_transfer 锁。仅调整现有隔离夹具中的数据与断言，验证两条均值、COUNT、显式 DataFrame、空集、溢出、原生错误和下游 SUM，按相同筛选和分组核对直查、FlowSQL、数据库探索六项原始统计。其他后端的探索走独立参数化接口，未改动，此处不扩大矩阵。
根目录 cmake --build build --target flowsql/fast flowsql_visualization/fast flowsql_database/fast flowsql_scheduler/fast flowsql_task/fast flowsql_web/fast flowsql_npm_basic/fast flowsql_baseliner/fast -j8。taskset -c 0-3 ctest --test-dir build -R '^(test_sql_workflow_finite|test_visualization_dataframe_native)$' --output-on-failure -j1。成功后进入用户说明与整体验收。

T3 工作流和探索对照已完成。t3-before.log 证实此前空集 SUM 的旧标签断言，t3-flows.log 4/4。任务详情和结果中两种数据库均值及显式 DataFrame 结果均能接 SUM=15.0；零行与源库、本地溢出可区分，失败保留旧目标。相同条件下 SQLite 直查、原生任务、探索原始分组均为 3 行、2 个有效值、和 30、均值 15、最小 10、最大 20。

## T3 · 用户说明、完整验收与归档（25 分钟）

允许 README.md、docs/{sql-workflow,framework}.md 的计算位置、类型和示例，tasks/product_backlog.md、tasks/archive/feat-database-aggregate-routing.md、tasks/specs/feat-{finite-aggregate-pipeline,flow-execution-preview}.md 的前置链接和当前规格归档链接。验收使用上述全部构建产物、夹具及相同配置。另有受管三库内专用基线测试库 production 角色与 database_baseliner 锁，按夹具读写与清理权限运行 test_baseliner_production（编入共享通道适配器并读取计数和托管结果）。NPM 临时 SQLite 验证绑定，Kafka 仅本机模拟，覆盖共享解析器流窗口和数据库结果出口；Task 与算子回归覆盖结果与明确失败，探索沿用隔离 SQLite；无真实 Kafka、页面或部署变更。未要求全库测试。
- 根目录 cmake --build build --target test_kafka_execution/fast test_kafka_sink_scheduler/fast test_task_result_execution/fast test_operator_contract_execution/fast test_npm_result_sqlite/fast test_baseliner_production/fast -j8。其余本轮已经从同一源文件重建。
- tools/test.sh doctor --location native --filter '^(test_native_query|test_semantic_queries|test_database|test_mysql|test_postgres|test_clickhouse|test_baseliner_production)$' --jobs 1
- taskset -c 0-3 tools/test.sh all --location native --filter '^(test_framework|test_dataframe_filter|test_semantic_context|test_semantic_queries|test_scheduler_e2e|test_scheduler_mutation_guard|test_database|test_native_query|test_mysql|test_postgres|test_clickhouse|test_sqlite|test_kafka_execution|test_kafka_sink_scheduler|test_task_result_execution|test_operator_contract_execution|test_visualization_dataframe_workflow|test_visualization_dataframe_native|test_npm_result_sqlite|test_baseliner_production|test_sql_workflow_docs|test_sql_workflow_finite)$' --jobs 1
- 核对 summary.json 选中、执行、通过、零跳过、源码和产物摘要。审查本次 diff，变动行 clang-format、Python 语法检查、git diff --check、任务及相对链接检查。通过后勾选 T3、移动单个规格文件、更新前置和需求池状态，WIP 归零停止。不提交。

本轮复核中发现 ResultColumns 按投影序号传递 SQLite 声明依据，通配符展开后可能错位，且表名含 SQL 引号时可能无法读取空集声明。仅增加 OUT/probe.py，沿用 test_sql_workflow_finite 的运行时和资源锁，taskset -c 0-3 python3 -B tools/test_environment/runner.py case --name test_sql_workflow_finite -- python3 -B "$OUT/probe.py" "$PWD"，以临时 SQLite 的直接查询和 Web 结果验证这两类原生输入。若复现，先取得当前运行完整记录再修复并重复最终清单。

T3 用户文档已更新，最终验收第一轮运行中，probe-before.log 中引用表、引用字段、限定字段的空集均无法拿到声明，SELECT *, SUM(ms) 与 AVG(ms) 均将声明错绑到 app。当前状态为错误待修复。待标准运行结束后再改源文件。

## T3 · SQLite 原生分组投影复核（20 分钟）

仅允许 src/framework/interfaces/idatabase_result_binding.h（列位置注释）、src/services/database/drivers/sqlite_batch_reader.h、src/common/semantic_context.hpp、src/services/scheduler/scheduler_stream_executor.cpp、src/tests/test_sql_workflow/test_sql_workflow.py。契约按结果序号绑定，通配符后的列按距尾部的位置定位；复用现有单列语义解析以处理引号、限定词和别名。不改变原始查询、其他驱动或执行位置。先补上述五个复现的真实执行断言，复核空集、分组值和类型及未定表达式错误。
按生成的 .o.d 和 build.make 重编语义投影、SQLite 驱动与调度两种构建的消费者。cmake --build build --target flowsql_scheduler/fast flowsql_task/fast flowsql_database/fast flowsql_visualization/fast test_sqlite/fast test_visualization_dataframe_workflow/fast test_semantic_context/fast test_scheduler_mutation_guard/fast -j8；在上轮相同依赖下运行 probe.py，taskset -c 0-3 ctest --test-dir build -R '^(test_sql_workflow_finite|test_sqlite|test_semantic_context|test_visualization_dataframe_workflow|test_scheduler_mutation_guard)$' --output-on-failure -j1。成功后沿用上面冻结的完整清单，重建关联目标并复验，再按同一条件归档。

首轮 20261216T090321Z-f13bdab5 36/36，含环境检查，零跳过。补充复现尚待修复，未收口。

补充复核已完成。probe-after.log 五条全部成功，t3-bind.log 8/8，覆盖空集和通配符分组结果的列名、位置、类型与数值。首轮汇总 22 项业务测试及 14 项环境检查全部通过，前后 1440 份源码和 276 份产物摘要一致。

## T3 · 最终验收与归档（20 分钟）

复用 T3 用户说明和整体验收轮次列明的允许文档、规格、命令、完整 22 项测试与依赖。补充修改后重链受 SQLite 驱动影响的 test_mysql、test_postgres、test_clickhouse、test_visualization_connectors_fixture，均以对应 /fast 目标执行。重跑 doctor 和同一标准入口，核对实际运行、覆盖、摘要与本次改动。全部通过后归档停止。
