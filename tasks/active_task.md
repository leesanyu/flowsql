# 即时工作台 · 数据库原生查询边界

### 已完成 · T3 最终回归和归档（25 分钟）

2026-12-16，数据库原生查询边界 T1～T3 全部完成，规格已归档，需求池与后续规格前置链接已同步。最终原生验收 20261216T083410Z-9cdebaa7 选中并通过 16 项测试和 9 项环境检查，无失败、跳过或漏跑。源码和产物前后摘要一致，最终性能测量与回归使用同一解析库。变动行 clang-format、未跟踪测试文件格式和 git diff --check 通过。原始样本及 66 项摘要见未入库的 evidence/database-native-query/implementation/，结论见归档规格。未运行无关模块、真实 Kafka 和部署矩阵。按授权在本 Feature 收口。

WIP = 0，关联 [database-native-query](archive/feat-database-native-query.md) T3。用户可核对四库表达式、引号、算子边界与错误，完成受影响调用方回归后归档。允许本工作台、本规格及其归档文件、tasks/product_backlog.md、tasks/specs/feat-database-aggregate-routing.md 的前置链接、docs/sql-workflow.md、未入库 OUT。不改聚合策略、DDL、驱动能力、其他 Feature 实现或前端页面。使用此前相同的原生统一配置与受管三库 driver，database_driver 与 semantics_http 隔离锁、临时 SQLite、本地插件、回环 HTTP、内存 Kafka 夹具，无真实 Kafka、浏览器或镜像矩阵。
根目录以 CMake 生成的依赖文件重建受影响对象，cmake --build build --target test_kafka_execution/fast test_kafka_sink_scheduler/fast test_clickhouse/fast test_sqlite/fast test_operator_contract_host/fast test_operator_contract_execution/fast test_task_result_execution/fast -j8，复用本次 T1、T2 及 T3 最终代码已重建产物。tools/test.sh doctor --location native --filter '^(test_database|test_native_query|test_clickhouse|test_semantic_queries)$' --jobs 1。taskset -c 0-3 tools/test.sh all --location native --filter '^(test_framework|test_dataframe_filter|test_scheduler_e2e|test_scheduler_mutation_guard|test_database|test_native_query|test_clickhouse|test_sqlite|test_semantic_context|test_semantic_queries|test_kafka_execution|test_kafka_sink_scheduler|test_task_result_execution|test_operator_contract_execution|test_sql_workflow_docs|test_sql_workflow_finite)$' --jobs 1。覆盖解析与过滤、调度分类与批任务、数据库与列式调用、SQLite 类型、语义归属、窗口及结果出口、算子契约、任务结果和说明中的有限数据用法。核对 summary 的实际执行、失败、跳过和摘要；变动行 clang-format、git diff --check、git diff --name-only、未跟踪文件、任务和相对链接检查。失败留在本任务，全部通过后仅移动规格文件、标记完成并停止。

T3 最终性能与资源已完成。paired-micro.log、memory.log 和 final-summary.log 均按完整负载通过，短查询、长 CASE 降低 96.67%、94.22%，四倍阶段增长最多 4.04 倍，六组交付比率 98.81%～102.48%。同机同库同核，已清理专用表，final-perf.sha256 的 66 项校验通过。

### 已完成 · T3 最终代码性能与资源（25 分钟）

WIP = 0，关联 [database-native-query](archive/feat-database-native-query.md) T3。只允许本工作台和 OUT 下独立副本。重新编译探针、短查询和长链计时程序，同一批原版与当前交付程序分别加载保留库和最新构建库。逐轮交替测量全部六组，独立 CPU 稳定性采样在计时外。沿用上轮 T3 性能清单、门槛、配置、原生 driver 和 database_driver 资源锁。tools/test.sh doctor --location native --filter '^test_native_query$' --jobs 1，bash "$OUT/bench.sh" setup，python3 -B "$OUT/memory-gen.py"、bash "$OUT/build-extra.sh" current memory、bash "$OUT/build.sh" current micro，bash "$OUT/memory.sh"、bash "$OUT/paired-micro.sh"、taskset -c 2 python3 -B "$OUT/cpu-ready.py" 和 bash "$OUT/stable.sh"（最终交付样本标识 final），python3 -B "$OUT/compare.py" final，bash "$OUT/bench.sh" drop。失败核查，不调整阈值。核对 Git、样本和摘要，完成后继续 T3 同一整体验收清单。

T3 补充边界已完成。t3-parentheses-before.log 和 t3-parentheses-after.log 确认跨通道及残缺目标在提交前拒绝，同库子查询保留。t3-boundary.log 3/3，含四库零次提交和同库分组断言。格式与空白检查无差异。

### 已完成 · T3 括号内关联和残缺目标（25 分钟）

WIP = 0，关联 [database-native-query](archive/feat-database-native-query.md) T3。首次 25 项通过后对照失败契约，探针对 JOIN (mysql.other.b)、JOIN (b JOIN mysql.other.c USING (ms)) 和 INTO dataframe..foo 返回无错误，存在跨通道和残缺目标被下发风险。仅允许本工作台、src/framework/core/sql_parser.cpp、src/tests/test_framework/main.cpp、src/tests/test_database/test_native_query.cpp 和未入库 OUT。先补同库与跨库、嵌套及目标测试，再用已有游标识别括号关系和名称段，不解析方言表达式或更改执行位置。
在此前同一原生环境和夹具下执行 cmake --build build --target flowsql_common/fast test_framework/fast test_native_query/fast -j8、tools/test.sh doctor --location native --filter '^test_native_query$' --jobs 1 和 taskset -c 0-3 ctest --test-dir build -R '^(test_framework|test_native_query)$' --output-on-failure -j1。保持 diff 与格式检查。成功后在最终代码上沿用 T3 全部性能、资源与回归清单，失败继续处理。

T3 文档及首次回归完成，尚未归档。docs/sql-workflow.md 已补四库说明。20261216T082651Z-5e222401 共 25/25，跳过 0，前后摘要一致。审查发现另有括号关联未被测试覆盖，补齐前不勾选 T3。

### 已完成 · T3 用户说明与整体验收（25 分钟）

WIP = 0，关联 [database-native-query](archive/feat-database-native-query.md) T3。用户可核对四库表达式、引号、算子边界与错误，完成受影响调用方回归后归档。允许本工作台、本规格及其归档文件、tasks/product_backlog.md、tasks/specs/feat-database-aggregate-routing.md 的前置链接、docs/sql-workflow.md、未入库 OUT。不改聚合策略、DDL、驱动能力、其他 Feature 实现或前端页面。使用此前相同的原生统一配置与受管三库 driver，database_driver 与 semantics_http 隔离锁、临时 SQLite、本地插件、回环 HTTP、内存 Kafka 夹具，无真实 Kafka、浏览器或镜像矩阵。
根目录以 CMake 生成的依赖文件重建受影响对象，cmake --build build --target test_kafka_execution/fast test_kafka_sink_scheduler/fast test_clickhouse/fast test_sqlite/fast test_operator_contract_host/fast test_operator_contract_execution/fast test_task_result_execution/fast -j8，复用本次 T1、T2 已验证产物。tools/test.sh doctor --location native --filter '^(test_database|test_native_query|test_clickhouse|test_semantic_queries)$' --jobs 1。taskset -c 0-3 tools/test.sh all --location native --filter '^(test_framework|test_dataframe_filter|test_scheduler_e2e|test_scheduler_mutation_guard|test_database|test_native_query|test_clickhouse|test_sqlite|test_semantic_context|test_semantic_queries|test_kafka_execution|test_kafka_sink_scheduler|test_task_result_execution|test_operator_contract_execution|test_sql_workflow_docs|test_sql_workflow_finite)$' --jobs 1。覆盖解析与过滤、调度分类与批任务、数据库与列式调用、SQLite 类型、语义归属、窗口及结果出口、算子契约、任务结果和说明中的有限数据用法。核对 summary 的实际执行、失败、跳过和摘要；变动行 clang-format、git diff --check、git diff --name-only、未跟踪文件、任务和相对链接检查。失败留在本任务，全部通过后仅移动规格文件、标记完成并停止。

T3 性能与资源验证已完成。paired-micro.log 短 SQL 和 CASE 分别降低 96.9%、94.5%，阶段四倍增长最高 3.85 倍。memory.log 每条扫描一次，三库峰值 612/621/627 字节在 1 行和 25 万行一致。按进程交替及第一次逐轮交替受到宿主波动，详见 paired-summary.log、alternate-summary.log。核对 14 个未改对象及独立负载采样后完整逐轮复测，stable-summary.log 与重新核对结果相同，六组 98.31%～103.34%。原版库校验通过，专用表完成清理。保留全量样本和 t3-perf.sha256。

### 已完成 · T3 性能与资源验证（25 分钟）

WIP = 0，关联 [database-native-query](archive/feat-database-native-query.md) T3。以实施前实测及保留的原版为对照，检查规格规定的六种 SQL 开销、三库六种交付吞吐、单次扫描与边界分配峰值。仅允许本工作台、本规格和未入库 OUT 缓存，不改产品、测试门槛或运行方式。沿用 T1 原生环境、统一配置、逻辑核 2、三库 driver 及 database_driver 锁，独占 requests 和 requests_peak 表的创建、读写及清理权限。等待构建与其他测试结束再计时。
根目录 tools/test.sh doctor --location native --filter '^test_native_query$' --jobs 1，bash "$OUT/build.sh" current micro 和 current data，按同一编译命令编译独立非计时探针。运行 bash "$OUT/paired-micro.sh"、bash "$OUT/bench.sh" paired original current、python3 -B "$OUT/compare.py" paired、bash "$OUT/memory.sh"。固定每组 3 个预热进程各 21 轮，按全部样本的中位数计算，逐轮核对行数、类型、唯一性及一次调用。出现机器负载波动先对照分进程分布，必要时两进程逐轮交替复测全部六组，保留所有原始结果。用同一代码副本插桩统计单次解析、扫描游标和生成前后计数，统计分句至生成 SQL 的 C++ 活跃分配峰值，排除驱动与结果。核对源码和产物摘要，git diff --name-only。达标后再进入 T3 文档和 Feature 回归，失败分析后继续当前任务。

T2 已完成。四库直读和透传均按原文下发一次，负例验证零次和执行失败不发布结果。解析错误停止扫描，过滤语法先于读取，ClickHouse 格式子句独立成行。三库 doctor 通过，调度夹具隔离后 t2-ctest-retry.log 7/7、t2-e2e-repeat.log 1/1，格式检查无差异。

### 已完成 · T2 驱动提交边界（25 分钟）

WIP = 0，关联 [database-native-query](archive/feat-database-native-query.md) T2。四库从真实调度入口核对原文、目标和单次驱动调用，拒绝和失败无成功输出。原生读取前绑定合法来源并解析算子过滤，保留数据库输入算子的两段式通道、普通聚合位置和 Arrow 路径。不做方言求值或接入其他后端。允许本工作台、本规格、src/tests/test_database/{CMakeLists.txt,test_native_query.cpp}、config/testing/dependencies.json、src/services/scheduler/scheduler_stream_executor.cpp、src/framework/core/sql_parser.cpp、src/tests/test_framework/main.cpp、src/services/database/drivers/clickhouse_driver.cpp（核验末尾行注释与 Arrow 格式拼接）。先注册原生 driver 夹具，增加真实通道记录端与结果断言，再改读取路径。
根目录 cmake -B build src，cmake --build build --target flowsql_common/fast flowsql_database/fast flowsql_scheduler/fast test_framework/fast test_native_query/fast test_database/fast test_scheduler_mutation_guard/fast -j8。使用同一 FLOWSQL_TEST_CONFIG、原生插件、临时 SQLite、专属表和 database_driver 锁。tools/test.sh doctor --location native --filter '^test_native_query$' --jobs 1，taskset -c 0-3 ctest --test-dir build -R '^(test_native_query|test_framework|test_database|test_scheduler_e2e|test_scheduler_mutation_guard)$' --output-on-failure -j1。核对四库表达式、拒绝、下发文本、次数，覆盖框架和调度调用方。每次补丁 git diff --name-only 及未跟踪文件、git diff --check 与变动行 clang-format。失败先解决，通过后 T3。

T2 验收补充。t2-first.log 四库通过，t2-ctest.log 调度用例重跑在 4180 行失败，其默认结果库含上次 native_batch 的 (0,0..2)、(1,0)，与唯一键冲突。仅追加 src/tests/test_scheduler_e2e/test_scheduler_e2e.cpp 将调度结果指向本例已有临时目录，cmake --build build --target test_scheduler_e2e/fast -j8，复跑完整 T2 及 ctest --test-dir build -R '^test_scheduler_e2e$' --output-on-failure -j1。测试框架注释同步当前接口命名。

T1 调度接入已完成。异步由队列持有已分类的语句，工作线程重检通道并沿用执行身份，调度器四处数据库读取全部改用同一份区间。39 个头文件依赖对象已重编，补齐夹具回调后构建通过。t1-scheduler-test.log 2/2，含真实 SQLite 分类、同步、异步多语句、JOIN 与阶段过滤、未登记来源及拒绝查询，format-scheduler-check.diff 为空。

### 已完成 · T1 调度接入（25 分钟）

WIP = 0，关联 [database-native-query](archive/feat-database-native-query.md) T1。分类与同步使用分句后的 SqlStatement，批任务队列持有解析结果，执行时重新检查通道。同步迁移 SqlPart 与 DatabaseQuery 调用方；不改外部路由、任务存储、流执行策略和驱动。允许本工作台、本规格，src/services/scheduler/scheduler_{plugin,batch_runtime}.{h,cpp}、scheduler_{routes,stream_executor,stream_group_runtime,stream_group_planner}.cpp，src/tests/test_scheduler_e2e/test_scheduler_{mutation_guard,e2e}.cpp。先接口、断言，后实现。
原生根目录按变更头文件从 CMake 生成的 build.make 强制重建依赖对象，cmake --build build --target flowsql_scheduler/fast flowsql_task/fast test_scheduler_mutation_guard/fast test_scheduler_e2e/fast -j8。使用上轮同一环境、临时 SQLite、受管本地插件和回环端口；taskset -c 0-3 ctest --test-dir build -R '^(test_scheduler_mutation_guard|test_scheduler_e2e)$' --output-on-failure -j1，核对分类、同步和异步、阶段与目标、既有流组、队列和取消行为。沿用改动范围和格式检查。通过后标记 T1，进入 T2，失败在当前范围内处理。

T1 解析契约和原文生成已完成。新增直调生产接口的断言覆盖引号、注释、嵌套、JOIN、跨通道及 512 段链。初版探针见 edge-before.log，修正嵌套 FROM 归属、逗号关联和平台过滤后，t1-build.log、t1-refine.log 构建完成，t1-ctest.log 4/4 通过。

### 已完成 · T1 单次扫描与语句契约（25 分钟）

WIP = 0，关联 [database-native-query](archive/feat-database-native-query.md) T1。以语句持有的原文和半开字节区间描述查询、关联关系前缀、平台阶段与目标。单次前向识别引用、注释、括号、CASE、原生子句和过滤；聚合与语义投影复用识别结果。不执行数据库、不调整聚合路由或扩充本地表达式。允许本工作台、src/framework/core/sql_parser.{h,cpp}、src/tests/test_framework/main.cpp、src/common/semantic_context.hpp、src/tests/test_database/test_plugin_e2e.cpp。先头文件、再断言、再实现。保留语义上下文使用的原生片段。
原生根目录 cmake -B build src，cmake --build build --target flowsql_common/fast test_framework/fast test_dataframe_filter/fast test_semantic_context/fast -j8，ctest --test-dir build -R '^(test_framework|test_dataframe_filter|test_semantic_context)$' --output-on-failure -j1。测试用临时文件、隔离 SQLite、统一环境配置，不连接三库；驱动入口的单语句断言随三库回归。每次补丁 git diff --name-only，检查未跟踪文件，git diff --check 与 clang-format 检查改动行。可使用 OUT/bin 让同版 GNU as 和 ld 在本地临时文件随机写、再顺序复制目标到挂载盘，保留编译选项。验收通过后继续调度接入，失败在本范围解决。

基线已完成。OUT/original、baseline.sha256、environment.log、build-original.log、build-micro-retry.log 保存原版源码、库、二进制及编译参数。原生端口由系统分配，统一配置派生独立受管项目 flowsql_native_query_1216。首次因 MySQL 冷启动超时，正式服务就绪后 doctor 三库通过，原生 ctest -R '^test_database$' 2/2 通过。受管表创建读写与 before-summary.log 三库六组 378 轮、before-micro.csv 六组 66 轮已核对；另在同一实例交替复测以消除宿主负载变化。

### 已完成 · T1 实施前基线（25 分钟）

2026-12-16，WIP = 0。关联 [database-native-query](archive/feat-database-native-query.md)。为 T1～T3 固定未修改实现与受管三库交付对照。本轮不改产品、聚合路由、测试入口或其他特性。允许本工作台、需求池及本规格状态，日志、快照及测量程序仅入未跟踪的 OUT=evidence/database-native-query/implementation。
原生从 config/testing/environment.json 派生独立受管项目及相对路径基准，使用 driver、database_driver 锁、Docker 与专用测试表建读写删权限。tools/test.sh integration 和 doctor 均用 --location native --filter '^test_database$' --jobs 1。核对实际连接、配置、版本和清单，保存 git、sha256sum、编译参数与源码，按规格以 taskset -c 2 运行原版解析和三库测量程序，核验 3×21 轮两路径、每轮 25 万个 int64 结果与执行数，原版保留供后续交替测量。每次补丁后 git diff --name-only，git diff --check，保留原有工作台及规格增量。越界或失败先解决，正式基线齐备再进入 T1 契约。

### 已完成 · 调整主测试数据库（10 分钟）

2026-12-16，WIP = 0。关联[数据库原生查询边界](archive/feat-database-native-query.md) T1～T3。以受管 MySQL、PostgreSQL、ClickHouse 验证原生查询与交付性能，隔离 SQLite 补充功能回归。保留原性能门槛、待办状态和既有工作区增量。不进入实施，不改其他特性、产品、测试或运行时配置，不提交。

允许修改 `tasks/active_task.md` 和 `tasks/specs/feat-database-native-query.md`。在仓库根目录原生只读核对测试说明、依赖清单、数据库驱动和通道适配路径，无构建、外部服务或凭证依赖。三库已在数据库测试清单中，覆盖行式读取和列式读取两条实际交付路径。

每次补丁后执行 `git diff --name-only` 和 `git status --short --untracked-files=all -- tasks`。用 `python3 -B` 核对主测范围、驱动标识、样本长度、性能阈值、任务状态、相对链接及历史内容。执行 `awk '/^## 完成证据/{exit} NF{n++} END{print n+0}' tasks/specs/feat-database-native-query.md` 和 `git diff --check -- tasks/active_task.md tasks/specs/feat-database-native-query.md`。只审查本轮增量，越界或检查失败留在本切片处理，通过后记录并停止。

规格检查通过。51 个非空行，三库标识和六组交付对照、性能阈值、任务、历史内容、链接及空白已核对。按 MySQL 示例重建的短查询和长 CASE 分别为 82 和 61,427 字节。未运行产品测试或实测三库性能，实施前分别采集基线。

### 上次已完成 · 刷新原生查询性能规格（15 分钟）

2026-12-16，WIP = 0。关联[数据库原生查询边界](archive/feat-database-native-query.md) T1～T3。只补充边界扫描、原文区间复用、单次执行和性能验收，明确短查询、复杂条件、多阶段过滤与大结果交付的对照口径。保留 P1 待办，三个任务均不勾选。不改产品、测试、聚合路由或数据传输，不提交。

允许修改 `tasks/active_task.md` 和 `tasks/specs/feat-database-native-query.md`。在仓库根目录原生执行，仅读取需求池、相关规格和本地 `evidence/database-native-query/analysis/` 分析样本。无构建、外部服务或账号依赖。

每次补丁后执行 `git diff --name-only` 和 `git status --short --untracked-files=all -- tasks`。用 `python3 -B` 核对任务、功能边界、性能阈值、样本长度、相对链接、需求池和下游前置引用。执行 `awk '/^## 完成证据/{exit} NF{n++} END{print n+0}' tasks/specs/feat-database-native-query.md` 和 `git diff --check -- tasks/active_task.md tasks/specs/feat-database-native-query.md`。只审查本次增量，发现越界或验证失败留在本切片处理，通过后记录并停止。

规格检查通过。47 个非空行，任务状态、引用、功能边界、性能阈值及空白已核对。按规格重建的短查询、长 CASE 和四档阶段链长度均与本地样本一致，SQLite 直传和经算子的既有样本各为 3 组 × 21 轮。只更新本工作台与规格，未构建或运行产品测试。实施前须保存真实基线，本轮未做性能验收。

## 上次已完成 · SQLite 查询结果类型保真

2026-12-16，[本特性](archive/feat-sqlite-result-types.md)已通过验收并归档，WIP = 0。保留聚合路由、其他驱动的类型映射和 DataFrame 整表物化。未提交，未启动后续需求。

### 已完成 · 整体验收与归档（10 分钟）

T1、T2、T3 全部完成。只移动本特性规格文件，更新本工作台、需求池对应行与剩余数、`tasks/specs/feat-database-aggregate-routing.md` 的前置链接。核对任务状态、链接、非空行数、`git diff --check`、`git diff --name-only`、未跟踪文件和改动前摘要，保留原工作区增量。

### 已完成 · T3 原生复验（25 分钟）

运行 `20261216T065847Z-eb4ab26c` 的 12 个测试与 8 个环境检查全部通过，零跳过、零漏执行。源码与产物前后摘要一致。证据缓存在 `OUT=evidence/sqlite-result-types/implementation`，未入库。见 `final-rebuilt-build.log`、`final-doctor-test.log`、`final-test.log`、`final-summary-check.log`、`final-static.log` 和 `final-specific.log`。

- 构建入口为 `cmake -B build src`。各切片重建数据库、NPM、调度及 SQLite 测试，补建 `cmake --build build --target test_baseliner_production/fast test_operator_contract_host/fast test_visualization_connectors_fixture/fast test_database/fast test_scheduler_e2e/fast test_kafka_sink_scheduler/fast test_task_result_execution/fast test_operator_contract_execution/fast -j8`。基线测试调用方按当前接口强制重编。目录、配置插件两项测试依赖按相同目标追加 `-O1 -g0` 重建以满足既有激活超时，摘要见 `deps.sha256`。
- 原生专用测试项目 `flowsql_sqlite_types_1216` 从统一配置派生，只改项目标识和相对路径基准。使用同一配置的受管三库、临时 SQLite、回环端口、共享目录与清单资源锁。测试覆盖数据库驱动、语义、基线、调度、任务快照、算子、模拟发布、说明及探索。无真实 Kafka 或页面修改。
- `export FLOWSQL_TEST_CONFIG="$PWD/$OUT/environment.json"; tools/test.sh doctor --location native --filter '^(test_database|test_semantic_queries|test_baseliner_production)$' --jobs 1` 检查 driver 和 production 两类连接，读写及建表权限由夹具验证。
- `export FLOWSQL_TEST_CONFIG="$PWD/$OUT/environment.json"; taskset -c 0-3 tools/test.sh all --location native --filter '^(test_sqlite|test_npm_result_sqlite|test_database|test_semantic_queries|test_baseliner_production|test_sql_workflow_docs|test_sql_workflow_finite|test_visualization_dataframe_native|test_scheduler_e2e|test_kafka_sink_scheduler|test_task_result_execution|test_operator_contract_execution)$' --jobs 1` 执行所选清单。首轮 19/20，唯一失败在基线测试夹具。按栈修正其结构读取、私有目录和异步编号，单独 CTest 默认容器复验与最终原生复验均覆盖 43 个场景及重启恢复。

### 已完成 · 分项证据

- T1 单游标探测、零采样绑定、表结构共用与托管结果。原始读取器先留存并核对摘要，原测试 1/1。新增断言复现类型失真后完成读取和调用链绑定，见 `t1-count-test.log`、`t1-npm-test.log`。
- T2 行数与数据量边界、取消、SQLite 错误、类型冲突及原目标保留。见 `t2-boundary-test.log`、`t2-workflow-test.log`。
- T3 三路径 AVG → SUM、数值算子、同一探索快照与外部确认计数。见 `t3-typed-test.log`、`t3-sink-test.log`。真实读取器的对照程序、构建选项、各轮样本和摘要均留存在本地证据目录，结果见归档。

### 上次已完成 · 刷新读取性能规格（15 分钟）

2026-12-16，WIP = 0。仅对[本特性](archive/feat-sqlite-result-types.md)的 T1～T3 补充单次读取、探测资源和性能验收边界。保留 P1 待办及三个未勾选任务，不进入实施，不调整聚合路由、其他驱动或整表传输，不提交。

允许修改 `tasks/active_task.md` 和 `tasks/specs/feat-sqlite-result-types.md`。仓库根目录原生执行，仅读取现有源码、需求池、相关规格和本地分析记录。无构建、外部服务或账号依赖。每次补丁后执行 `git diff --name-only`，核对未跟踪规格和既有改动摘要。

用 `python3 -B` 核对状态、任务、契约、预算边界、性能对照、相对链接及未跟踪文件空白，执行 `awk '/^## 完成证据/{exit} NF{n++} END{print n+0}' tasks/specs/feat-sqlite-result-types.md` 和 `git diff --check -- tasks/active_task.md`。只审查本轮增量，验证失败留在本切片处理，全部通过后记录并停止。

规格检查通过。51 个非空行，三个任务均待办，4 处链接、需求池和聚合路由的反向引用、预算及性能条款、空白和修改范围均已核对。原分析样本位于 `evidence/sqlite-result-types/reader-analysis/`（本地未入库），仅用于设计对照。实施前需保存未修改的真实读取器作为基线。本轮未构建、未执行产品测试或性能验收，未提交。

## 上次已完成 · DataFrame 过滤一致性

2026-12-16，[本特性](archive/feat-dataframe-filter-consistency.md)已通过验收并归档，WIP = 0。只改普通有限 DataFrame 来源过滤及其调用方、测试、说明。排除语法扩展、数据库方言、报文与流窗口、探索协议、`IN` 优化和页面调整。不提交。

### 已完成 · 整体验收和归档（25 分钟）

T1、T2、T3 已全部验收。`final-build.log` 构建通过，`final-doctor.log` 三库原生查询就绪。`20261216T052601Z-61782e5f` 的选中、执行和通过清单均为 11 个测试与 6 个环境检查，失败、跳过、未执行均为 0。`final-summary-check.log` 核对源码和产物前后摘要一致，`final-static.log` 记录格式、版权和 Python 检查。规格移入归档，需求池条目归入已完成能力并同步待办数量，有限聚合直连算子的前置链接已更新。未执行未选模块或真实 Kafka 测试，未提交。

验证 T1 至 T3 的完整契约，允许工作台、`tasks/specs/feat-dataframe-filter-consistency.md` 及其同名归档文件、`tasks/product_backlog.md` 对应行和 `tasks/specs/feat-finite-aggregate-pipeline.md` 的前置链接。只移动本规格文件。既有隔离测试项目及证据缓存沿用 T1，其他规划和目录不动。失败则查明后留在对应任务修复，全部通过才归档并停止。

原生复用各切片已编译产物，补建 `cmake --build build --target test_operator_contract_execution test_catalog_lazy_loading test_database -j8`。`OUT=evidence/dataframe-filter-consistency/implementation`，`export FLOWSQL_TEST_CONFIG="$PWD/$OUT/environment.json"`。用 `tools/test.sh doctor --location native --filter '^test_database$' --jobs 1` 复核独立项目三库驱动，再运行 `tools/test.sh all --location native --filter '^(test_dataframe_filter|test_framework|test_database|test_scheduler_e2e|test_kafka_sink_scheduler|test_task_result_execution|test_operator_contract_execution|test_sql_workflow_docs|test_sql_workflow_finite|test_visualization_dataframe_native|test_catalog_lazy_loading)$' --jobs 1`。

选中框架解析、绑定、掩码及复制计数，数据库调用方，调度转发、模拟发布和算子原通道身份，任务结果与用户说明，真实 Web、冷加载及同快照探索。除三库外均用清单原生本机插件、端口、内存、临时 SQLite、CSV 和共享目录及声明的资源锁。无需真实 Kafka、镜像或页面验收。核对摘要的选中、执行、通过清单和源码及产物前后摘要。`git diff --check`、`git diff -U0 -- src | clang-format-diff -p1 -style file`、新增 C++ 文件 `clang-format --dry-run --Werror`、Python AST、版权、链接、规格尺寸、任务与范围检查。只审查本次增量。

### 已完成 · T3 任务反馈与用户说明（20 分钟）

普通来源过滤的 Web 同步响应及 `/api/tasks/result` 约定为零命中 `completed` 且有列，失败 `failed`、`source_filter`、`SOURCE_FILTER_FAILED`，明示 syntax、binding 或 execution，旧目标不变。先写 Web 和任务插件断言，再同步过滤说明。以当前 Arrow 可绑定但没有相等计算内核的半精度字段验证实际执行失败。沿用原有任务字段，不调整通用任务协议、聚合错误或页面。

允许工作台、规格、`src/tests/test_sql_workflow/test_sql_workflow.py`、`src/tests/test_task/test_task_result_execution.cpp`、`docs/sql-workflow.md`。原生执行 `cmake --build build --target test_task_result_execution -j8`，`ctest --test-dir build -R '^(test_task_result_execution|test_sql_workflow_docs|test_sql_workflow_finite)$' --output-on-failure`，复用 T2 Web 产物、运行时清单声明的本地插件、SQLite、临时文件和资源锁，无额外外部依赖。沿用格式、范围和错误闸门，核对完成后冻结整体验收。

`t3-build.log` 构建成功。首次运行 Web 与任务通过，必验文档测试仍查找已删除的规划标题“任务生命周期管理”。依据当前 `docs/vision.md` 核对长期任务已可用、两项规划各自标注，并增加过滤说明断言。`t3-ctest-confirmed.log` 6/6 通过，覆盖空结果结构、零计数、空表及非空表八次非法提交、真实计算错误、任务详情和原结果保留。格式检查无差异。

### 已完成 · T2 Web 实表与同快照探索对照（20 分钟）

允许工作台、规格、`src/tests/test_sql_workflow/test_sql_workflow.py` 和 `src/tests/test_visualization/test_dataframe_native.py`。在原生 Web 任务入口执行四种查询，回读实际命名表。对照同一来源的分页明细、计数与探索快照，覆盖冷加载及替换后的新旧快照隔离。不改探索协议或页面。沿用两个现有测试和运行时清单的原生 SQLite、临时目录、HTTP、本地共享目录、插件及资源锁，无外部数据库。`cmake --build build --target sql_workflow_runtime flowsql_visualization -j8`，`tools/test.sh integration --location native --filter '^(test_sql_workflow_finite|test_visualization_dataframe_native)$' --jobs 1`。原有格式与范围检查继续，测试脚本用 Python AST 检查。通过后勾选 T2，转 T3 任务状态及说明。

Web 运行时已编好，探索构建仍在独立的 npm 安装环节。先用 `ctest --test-dir build -R '^test_sql_workflow_finite$' --output-on-failure` 提前核对同一 Web 夹具及完整目标表读回，沿用标准包装和环境检查，构建结束后仍按冻结清单复验。

Web 提前检查 2/2。探索服务源码未改，构建仍在安装静态资源依赖，先用已有探索产物和新调度器执行 `ctest --test-dir build -R '^test_visualization_dataframe_native$' --output-on-failure` 定位分页或冷加载问题。此轮只作快速反馈，最终验收仍用本次构建的产物。

构建成功。首轮联合测试 `20261216T051437Z-73432c9a` 在获取快照时报告数据面未配置。探索客户端初始化时校验共享目录，改为先等源端就绪并核对目录权限和锁，再启动探索。复验探索 2/2，联合 `20261216T051858Z-0bf97c7c` 4/4 无跳过，AST 和空白通过。Web 实表、冷加载及 520 行分页对照通过，替换后分别核对旧快照 520 行和新快照 8 行。

独立问题留给 DataFrame 预览显示。`catalog_plugin.cpp` 普通预览调用 `GetRow`，`dataframe.cpp` 的 `ExtractValue` 将空值转成类型默认值。可预览含 NULL 的整数字段核查。这里按非空行标识、`IS NULL` 和实际 Arrow 数组验收过滤，未改展示。

### 已完成 · T2 调度投影与完整交付（25 分钟）

按输出列执行直接查询与转发，保留别名和元数据，算子仍接收全列。`ChannelAdapter::WriteFromDataFrame` 的零行短路会把已知结构的空结果变成失败，关系写入器本身按 Schema 建表并接受空批。因此同步修改该适配入口并验证真实 SQLite 空表及原有转发，不改数据库驱动。允许工作台、规格、`src/services/scheduler/scheduler_stream_executor.cpp`、`src/framework/core/channel_adapter.cpp`、`src/tests/test_kafka_result_sink/test_kafka_sink_scheduler.cpp`。原生 `cmake --build build --target test_scheduler_e2e -j8` 构建调度器及共用插件，随后 `cmake --build build --target test_kafka_sink_scheduler/fast test_framework/fast -j8` 使用已构建依赖，`tools/test.sh unit --filter '^(test_framework|test_kafka_sink_scheduler|test_scheduler_e2e)$' --jobs 1`。覆盖变更适配层、模拟发布、算子输入和调度转发。临时目录、原生插件、SQLite、本机端口、内置报文夹具，不连接外部服务。格式、范围和失败闸门同前，结果全绿后转到 Web 和探索验收。

T2 调度切片完成。`t2-scheduler-build.log`、`t2-scheduler.log`，摘要 `20261216T050403Z-f13123bc` 3/3 无跳过。全列发布、直通、别名和说明保留、SQLite 空表回读、调度回归通过。格式和空白通过。

### 已完成 · T2 列式执行与直接投影（25 分钟）

先冻结 `DataFrameFilter::Bind(schema, condition, columns)`，空列清单代表整行。执行测试计数真实的解析、绑定、掩码、复制列和 DataFrame 逐行访问，验证两批复用、16 列窄投影和乱序 NULL 数据与聚合逐行对照。只在测试目标编译计数，生产不加回调或计时阈值。允许本工作台、`src/framework/core/{filter_executor.h,filter_executor.cpp,filter_expression.cpp,filter_binding.cpp,dataframe.cpp}`、`src/tests/test_framework/{CMakeLists.txt,filter_counts.h,test_dataframe_filter.cpp}`。根目录 `cmake -B build src`、`cmake --build build --target test_dataframe_filter test_framework -j8`、`tools/test.sh unit --filter '^(test_dataframe_filter|test_framework)$'`。仅原生内存夹具，无外部依赖。沿用范围、格式和错误闸门，检查点通过后再切到 T2 调度和数据库零行交付。

T2 执行器完成。首次构建早于 CMake 生成结束，生成完成后重跑成功。`t2-configure.log`、`t2-built.log`、`t2-core.log` 摘要 `20261216T045713Z-18615387` 2/2 无跳过。两批解析/绑定/掩码为 1/1/2，逐行取值和追加均 0。掩码仅复制 name，整行为 16 列，含 NULL 和 AND 文本的乱序样本逐行匹配聚合掩码。格式、空白通过。

### 已完成 · T1 调度入口与失败隔离（25 分钟）

在真实来源读取后统一调用 `DataFrameFilter::Bind`、`Apply`。错误归入 `source_filter`，在算子工作、注册与出口交付前失败，兼顾已声明算子的原通道身份检查。不扩展原来不支持 WHERE 的路径。允许本工作台、本规格、`src/services/scheduler/{scheduler_stream_executor.cpp,scheduler_routes.cpp}`、`src/tests/test_kafka_result_sink/test_kafka_sink_scheduler.cpp`。先用已有工厂、通道和临时 SQLite 验证写入器零创建、无新表、原对象不变与空表成功，再接通调度。原生执行 `cmake --build build --target test_kafka_sink_scheduler -j8`、`tools/test.sh unit --filter '^test_kafka_sink_scheduler$'`，夹具为本地模拟会话，不访问 Broker，不改测试配置。沿用范围及格式闸门，T1 全绿后勾选并续行。

首次调度测试在过滤前报告 `operator is deactivated`，按既有算子接口在测试目录启用直通算子。刚完成依赖构建，本次仅测试源改动使用 `cmake --build build --target test_kafka_sink_scheduler/fast -j8` 再执行原测试命令。

T1 完成。`t1-activated-build.log` 与 `t1-activated.log`，摘要 `20261216T045054Z-e1223e37` 1/1，32 组非法条件交付路径组合、零行直通与既有发布回归通过，零跳过。增量格式和空白通过。

### 已完成 · T1 框架条件校验（25 分钟）

统一普通 DataFrame 条件解析、按真实结构绑定和空表校验，失败保持原批次并在交付前停止。先冻结公共头文件，再写断言及实现。允许本工作台、需求池、本规格、`src/framework/{interfaces/idataframe.h,core/{filter_executor.h,filter_executor.cpp,dataframe.cpp}}`、`src/tests/{test_framework/main.cpp,test_database/test_plugin_e2e.cpp}`。本轮先验证框架和直接调用方，调度器入口验证后才勾选 T1。

仓库根目录原生执行 `cmake --build build --target test_framework test_database -j8`、`tools/test.sh unit --filter '^test_framework$'`。数据库插件套件含直接调用和过滤写库测试，用 `tools/test.sh doctor` 和 `tools/test.sh integration` 选 `--location native --filter '^test_database$' --jobs 1`。沿用 `config/testing/{dependencies,environment}.json`、受管 MySQL、PostgreSQL、ClickHouse 和资源锁，需要 Docker 与本机端口权限，禁止操作业务数据。证据存 `evidence/dataframe-filter-consistency/implementation/`，标准测试摘要沿用 `evidence/test-environment/`。

各切片允许对应构建产物和忽略的本地证据。每次补丁后 `git diff --name-only` 并核对新增文件，按启动前副本区分已有规划改动。检查本轮 C++ 增量格式及 `git diff --check`。失败或越界先处理，再记录检查点并冻结下一切片。全程只验收实际受影响路径，完整清单在收口前冻结。

T1 检查点 · 框架用例通过。默认项目 doctor 无法连接，受管初始化报告 ClickHouse 同名卷归属未确认（`t1-integration.log`）。保留原卷和原服务，从统一配置仅替换项目名 `flowsql_df_filter_1216` 并解析相对引用，存入本地 `implementation/environment.json`。数据库命令均通过 `FLOWSQL_TEST_CONFIG` 选用该配置，先由 integration 受管初始化并执行统一预检，再复核 doctor，依赖及权限不变。

T1 框架切片已完成。`t1-build.log` 编译成功，框架摘要 `20261216T044036Z-897c12be` 1/1，独立项目摘要 `20261216T044143Z-c7e83156` 2/2（含环境检查），三库 doctor 复查通过。未跳过，增量格式与空白通过。调度入口未验收，T1 暂不勾选。

## 上次已完成 · DataFrame 过滤性能约束

2026-12-16，独立文档切片已完成，关联[过滤一致性 T2](archive/feat-dataframe-filter-consistency.md)。WIP = 0，时间盒 15 分钟。
只补充同一查询复用已绑定条件、按列过滤和直接投影避免无用复制的契约与验收。保留完整输入绑定、聚合和算子语义。
不实现 Feature，不改任务状态、需求池或 `IN` 算法，不设机器相关的耗时阈值，不提交。

允许修改 `tasks/active_task.md` 和 `tasks/specs/feat-dataframe-filter-consistency.md`，本地对照存于忽略的 `evidence/dataframe-filter-consistency/spec-20261216/`。
每次补丁后执行 `git diff --name-only` 和 `git status --short -- tasks`，按修改前副本核对未跟踪的规格及工作台增量。
在仓库根目录用 `python3 -B` 核对契约、验收、链接、空白、任务状态和原有内容，用 `awk` 统计规格非空行，执行 `git diff --check -- tasks/active_task.md`。
纯文档核对，无构建和外部依赖。越界或校验失败时留在本切片处理，通过后记录证据并停止。

文档校验通过。规格共 31 个非空行，新增两条执行约束和两项验收，分别核对跨批复用次数、宽表投影的实际复制列。
原有四项验收保留，三个任务仍待办。五处链接及锚点、空白和增量检查通过，需求池摘要与修改前一致。本次未改产品代码，未运行产品测试，未提交。

## 上次已完成 · 中期评估规划调整

2026-12-15，独立文档任务。按用户确认的检视意见调整[需求池](product_backlog.md)和相关规格，保留[八章原文](midterm-assessment.md)。不实施 Feature、不勾选任务、不改告警、既有其他规划、产品与使用说明，不提交。

规划调整完成，WIP = 0。各切片时间盒 15 分钟，仅修改本工作台、需求池和本次调整涉及的规格。原有 16 项拆分出托管数据集元数据、实时窗口通用化两项，撤销探索口径单独立项，现为 15 项主线与 2 项长远规划。

- 需求池已调整。三阶段分别为 2、5、8 项，另 2 项 P3。告警及其后原有内容逐字保留。
- 过滤与类型两份规格已检查。明确独立探测预算、内部辅助列、空输入与原生及本地两条计算路径，补入同快照探索对照。
- 源端与有限本地聚合两份规格已检查。普通数据库汇总接算子仅作回归，补入同源数据库与本地聚合的可比口径。
- 探索口径已转入过滤、类型、源端和有限聚合四处回归，移除独立规格，未标记完成。预览已区分前置依赖和可选信息。
- 元数据与进度已拆分。分别覆盖停采只读查询和无托管目录的持续消费，周期行校验归生产者，互不设前置。
- 非网络指标持续消费已改用真实生产者的发布证据验收，SQLite 仅作示例，未冻结通用存储格式。
- 窗口通用化与算子组合已拆分。前者要求测试通道走实际调度路径，后者独立验证一个无状态变换，写库联测归后交付项。
- 三份交付与恢复规格已检查。窗口恢复与写库各自只前置窗口核心，搬运和写库共用四类交付计数，明确远端读取、快照及整窗发布限制。

总验收通过。仓库根目录执行 `python3 -B` 和 `awk` 核对 17 份规格、51 个未勾选任务、9 条无环前置关系、78 处链接与片段。P0 至 P3 分别为 1、6、8、2 项，每份规格 25～32 个非空行。首次检查未识别 P3 的“待办，长远规划”格式，按原有两种状态格式分别复核通过。各次 `git diff --name-only` 与 `git status --short --untracked-files=all -- tasks` 均在范围内，`git diff --check -- tasks` 和新增文件空白检查通过。中期报告、无关规格和其他需求与调整前一致。仅验证规划文档，未构建或执行产品测试，未提交。

## 上次已完成 · 保存中期评估八章原文

2026-12-15，独立文档切片已完成，WIP = 0，时间盒 15 分钟。仅允许 `tasks/active_task.md` 和 `tasks/midterm-assessment.md`。将报告正文换为对话中第一章至第八章原文，保持标题、措辞、图表、示例与估算，仅相对链接按报告目录定位。不追加前言、章外说明或规划摘要，不更改需求池、规格、产品与服务，不提交。

仓库根目录执行 `python3 -B` 核对八章顺序、分节、表格、代码围栏、图示、文内链接及既有引用，核对需求池和规格摘要不变。每次补丁执行 `git diff --name-only` 并检查未跟踪文件，完成时执行 `git diff --check -- tasks/active_task.md` 并单独检查报告空白。无构建及外部依赖。核对通过后记录并停止。

核对通过。报告包含 8 章、20 张表、7 张 Mermaid 图、13 段 SQL 和 14 项人日估算。25 处文内引用的目标文件及行号或标题、需求池与规格的 5 处反向引用均已检查。需求池和全部规格的汇总 SHA-256 与修改前一致，报告空白与工作台 diff 检查通过。未提交。

## 上次已完成 · 中期评估与能力边界规划

2026-12-15，独立文档任务已完成，WIP = 0。交付[中期评估报告](midterm-assessment.md)、[需求池](product_backlog.md)与 16 份待办规格。用户授权保存评估、拆分需求并完成规格。只交付规划，不实施、不改用户指南、不动告警与既有待办的范围，不提交。所有切片在仓库根目录由当前用户执行，无编译、浏览器、外部服务或测试账号依赖。

总验收已完成，时间盒 10 分钟，仅更新本工作台。评估与价值准入时间盒 20 分钟，范围为本工作台、报告和需求池。其后每个时间盒 15 分钟，分别只允许本工作台和对应两份规格。

各切片每次补丁后执行 `git diff --name-only` 和 `git status --short --untracked-files=all -- tasks`，检查本次增量。规格切片用 `python3 -B` 校验编号、任务数、状态、锚点案例与相对链接，用 `awk '/^## 完成证据/{exit} NF{n++} END{print n+0}'` 逐份检查尺寸。收口时执行 `git diff --check -- tasks`，另查未跟踪文件空白，复核本轮范围、前置关系和既有内容保留。遇到越界或验收失败先停在当前切片处理，全部文档通过后停止，WIP 归零。

- 评估与价值准入已完成。对照 9 次接口查询、4 次上下游查询、2 次 SQLite 查询，报告和需求池 16 个新增标识一一对应，既有目标行全部保留。
- 规格切片 1 已完成。`dataframe-filter-consistency`、`sqlite-result-types` 共 6 个待办任务，规格结构、状态、尺寸与引用通过。
- 规格切片 2 已完成。`database-native-query`、`database-aggregate-routing` 共 6 个待办任务，规格结构、状态、尺寸与引用通过。
- 规格切片 3 已完成。`operator-execution-policy`、`published-dataset-progress` 共 6 个待办任务，规格结构、状态、尺寸与引用通过。
- 规格切片 4 已完成。`database-batch-transfer`、`finite-aggregate-pipeline` 共 6 个待办任务，规格结构、状态、尺寸与引用通过。
- 规格切片 5 已完成。`stream-window-pipeline`、`published-metrics-poll` 共 6 个待办任务，规格结构、状态、尺寸与引用通过。
- 规格切片 6 已完成。`flow-execution-preview`、`window-database-sink` 共 6 个待办任务，规格结构、状态、尺寸与引用通过。
- 规格切片 7 已完成。`window-checkpoint-recovery`、`exploration-query-parity` 共 6 个待办任务，规格结构、状态、尺寸与引用通过。
- 规格切片 8 已完成。`batch-dataframe-dependencies`、`durable-stream-groups` 共 6 个待办任务，规格结构、状态、尺寸与引用通过。

规划总验收通过。`python3 -B` 核对新增 P0/P1/P2/P3 各 1/8/5/2 项，48 个 Feature Task 均未勾选，9 条前置依赖无环，108 个本次文档链接与片段可定位。每份规格 25～32 个非空行。初次引用检查误将 `HTTP 接口` 原文当作锚点，改按 Markdown 标题规范化后全数通过。表格、空白、既有需求行和前序工作台记录保留检查通过。`git diff --check -- tasks` 通过，2 个已跟踪文件与 17 个新增 Markdown 文件在范围内。未改产品代码、未执行产品测试、未提交。

## 上次已完成 · 恢复本机默认服务启动

2026-12-15，独立运维切片已完成，关联已归档的[长期任务恢复](archive/feat-durable-task-recovery.md)，WIP = 0，时间盒 15 分钟。目标是让本机 `./start.sh` 稳定启动并保留现有记录。不改产品、部署配置或守护策略，不加兼容层，不操作其他实例或外部数据源。

- 允许本工作台、`build/output/meta/flowsql_meta.db` 及 SQLite 自管日志、本机默认服务启动的正常运行文件、私有备份 `~/.local/state/flowsql/backups/`、临时测试库和忽略的 `evidence/native-startup-repair/` 非敏感证据。只按当前 Task 插件契约整理 `durable_jobs` 和 `durable_job_runs` 两张空表。库占用、备份校验失败、两表非空或无关记录变化时停止写入并查明原因。
- 在仓库根目录以本机用户执行 `fuser`、`ss`、`python3` 的 SQLite 断言和 `build/output/flowsql --role all --plugins libflowsql_task.so:db_path=...` 副本对照。先复现退出码 1 和 `no such column: anchor_id`，备份并校验后在副本验证，再事务整理实际库。核对所有表记录、其他对象定义、索引、触发器、完整性及外键。沿用现有产物，无代码改动及外部测试依赖。
- 使用 `./start.sh` 和构建输出的 `config/deploy-single.yaml` 在本机验证 Web、长期任务列表、探索和 Worker 可用，观察至少 30 秒，断言子进程稳定、没有重启。仅停止本次验证启动的实例，复查端口和历史记录。每次补丁执行 `git diff --name-only`，结束执行 `git diff --check -- tasks/active_task.md`，记录结果后停止，不提交。

副本复现 Task 插件启动失败、退出码 1，建索引缺少 `anchor_id`。守护进程会在退出后等待一秒重启。实际默认库是 `build/output/meta/flowsql_meta.db`。已在私有备份目录保存并逐字节校验 `flowsql_meta-before-startup-20261215-151736.db`。先在副本重建两张空表并验证插件正常运行，再对原库独占事务执行当前建表语句。整理前后 20 张表的全部记录和无关对象定义一致，索引、触发器、完整性与外键均通过。

首次整体验证因临时检查脚本变量重名提前结束，修正后重新完整执行。就绪后观察 36.8 秒，三个受管子进程 PID 不变，零重启，Web 首页、健康、长期任务列表、探索页面及能力、Python Worker 健康共五轮 30/30 返回 200，内容断言通过。验证实例退出码 0，五个端口全部释放。停机后含 WAL 核对全部 20 张表，64 条任务及相关历史逐行一致，仅服务正常注册刷新算子时间与 `builtin.passthrough` 的组件摘要，后者与本机插件一致。证据见本地 `evidence/native-startup-repair/{repair,check,after-stop}.log`。仅工作台有跟踪差异，未提交。

## 上次已完成 · 忽略本地视频目录

2026-12-15，独立配置切片已完成，WIP = 0，时间盒 10 分钟。仅改根目录 `.gitignore` 和本工作台，保留原片及 README。仓库根目录 `git check-ignore -v --no-index` 验证 `/docs/videos/` 匹配原片和子目录，未匹配相邻路径或其他同名目录。`git ls-files` 确认目录中无已跟踪文件，`git status --short --ignored` 显示 `!! docs/videos/`。每次补丁核对 `git diff --name-only`，`git diff --check -- .gitignore tasks/active_task.md` 通过，未提交。

## 上次已完成 · README 内嵌产品介绍视频

2026-12-15，README 内嵌视频和 Windows 宿主机补验均已完成，WIP = 0。补验时间盒 10 分钟，仅更新本工作台。使用 `powershell.exe -NoProfile -NonInteractive` 在内存中请求 GitHub Markdown 视频段落与播放器媒体，核对完整响应字节数及 SHA-256，检查 `git diff --name-only` 和 `git diff --check -- README.md tasks/active_task.md` 后停止。不改网络设置，不存临时媒体地址，不提交或推送。

本次文档切片仅改本工作台和 `README.md`，将用户给出的 GitHub 视频附件地址单独放在产品介绍与导航之间，移除导航原有视频文件链接。不改视频、产品代码。

仓库根目录执行 `python3` 断言附件地址唯一、前后空行、位置正确、原相对链接已移除，核对其余 README 内容未变。用 `urllib` 或 `curl` 匿名读取附件并对照本机上传版摘要，无法读取则记录错误与未验证范围。每次补丁执行 `git diff --name-only`，结束检查 `git diff --check -- README.md tasks/active_task.md`，记录结果后停止。

直接匿名访问附件地址返回 404，补充核对实际播放路径。只将用户给出的视频段落传入 GitHub Markdown 渲染接口，检查生成的视频控件，读取播放器媒体源比对 SHA-256。用本机 Playwright 和 Chromium 在内存中预览该段落，检查播放、拖动进度与暂停，不保存临时媒体地址，不变更文件范围。

README 断言与 diff 检查通过。GitHub 返回带控件的播放器，Chromium 分段请求返回 206，实测开始播放、跳到 21 秒继续播放、暂停，时长 110 秒，1920×1080。WSL 分段比对完成 6/12 后超时，改用 Windows 完成全量核对。GitHub Markdown 和播放器媒体均返回 200，完整 MP4 为 9,948,662 字节，SHA-256 与本地上传版一致。两端直接匿名打开附件地址均返回 404，渲染预览可正常播放。未发布到仓库首页。

## 上次已完成 · 产品介绍视频 GitHub 上传版

2026-12-15，独立媒体切片已完成，WIP = 0，时间盒 15 分钟。由 `docs/videos/Overview.mp4` 生成小于 10,000,000 字节的 MP4，保留 110 秒、1080p、25 fps、H.264 与 AAC 立体声。仅写本工作台、`evidence/product-overview-film/github-upload/` 内的转码与核对材料及交付副本 `/mnt/data/FlowSQL-Overview-GitHub.mp4`。不覆盖原片，不上传、不改 README 或产品代码。

在仓库根目录用本机 `/tmp/flowsql-film/ffmpeg`、`python3` 断言大小、时长、格式和帧数，`ffmpeg -xerror` 全片解码，抽查 SQL、表格、图表和字幕，核对音频与 `sha256sum` 原片摘要、`cmp` 交付副本。每次补丁检查 `git diff --name-only`，最终 `git diff --check -- tasks/active_task.md` 通过后停止。无外部服务依赖。

验收通过。上传版 9,948,662 字节，完整解码 2,750 帧，音轨每声道 5,280,000 个采样。`acceptance.log`、`audio.log`、`ssim.log` 和 `compare.png` 记录本地检查，已对照 SQL、结果表、图表数值与中文字幕。原片摘要不变，交付副本逐字节一致。未上传或验证 GitHub 页面播放。

## 上次已完成 · README 产品介绍视频入口

2026-12-15，独立文档切片已完成，WIP = 0，时间盒 10 分钟。仅修改 `README.md` 和本工作台，在顶部导航用相对链接引用 `docs/videos/Overview.mp4`。未改视频、产品代码和已归档规格。仓库根目录 `python3` 断言链接唯一且目标文件非空，`file` 确认 MP4 格式，`git diff --name-only` 和本次改动的 `git diff --check` 核对通过。视频尚未纳入 Git 跟踪。

## 上次已完成 · 长期任务自动启动与故障恢复

2026-12-15，已完成并归档，关联 [durable-task-recovery](archive/feat-durable-task-recovery.md)。用户授权完整 Feature，按 T1 → T4 顺序，WIP = 1。每段完成后记录证据并冻结下一段，时间盒到期记录检查点后继续。只在整体验收并归档后停止，遇到授权内无法解决的实际阻塞则留证。保留既有用户改动，原工作台与需求池快照存于本地 `evidence/durable-task-recovery/`。

- 目标是用户明确启动的持续任务在无人访问时按策略安全恢复，意愿、重试预算和连续性可核实。排除有限任务、任务组、定时调度、跨节点协调、回放及新增通用检查点。只用受管或临时测试资源，不操作业务数据，不提交。
- 共用允许文件为本工作台、当前规格、需求池、本地忽略的 `evidence/durable-task-recovery/` 及标准构建、测试证据缓存。每次 patch 后执行 `git diff --name-only`，核对新增文件与原始变动，结束检查 `git diff --check` 和触及的 C++ 格式。根目录原生执行 `cmake -B build src`、`cmake --build build -j8 --target <目标>`、`tools/test.sh all --filter '^(<用例>)$' --jobs 1`。用例同名目标，浏览器用例另列。依赖与配置来自 `config/testing/{dependencies,environment}.json`，核对实际通过清单，零跳过。

## T1 · 运行意愿与唯一登记（20 分钟）

允许 `src/services/task/{task_store_sqlite.h,durable_job_store.cpp,task_store_sqlite.cpp}` 、`src/services/task/durable_job_runtime.cpp` 的唯一登记调用及 `src/tests/test_task/test_durable_job_store.cpp`。沿用定义 revision，策略为 auto_start、max_retries、retry_interval_s。新建停止，登记与 running 意愿同一事务，控制匹配活动身份后先写 stopped，终态同事务产生决定。定义保留最新判定身份、状态、重试次数及到期时间，运行冻结策略、触发、前次身份与证据。历史清理不得丢失恢复依据。验收 `test_durable_job_store`，覆盖临时 SQLite 重开、竞争、控制、终态和清理，无外部服务。通过后继续 T1 后台与接口。

已完成。`20261215T044022Z-3975678b` 通过 2/2（含环境检查）。首次测试定位同秒清理按标识字典序误删新运行，改为同秒按登记顺序保留。未发现待整理的本地 task_store.db。

## T1 · 后台核对与启动入口（25 分钟）

仅允许 `src/common/{iplugin_readiness.h,loader.hpp}`、`src/tests/test_framework/test_plugin_loader.cpp`，`src/services/task/{task_plugin.h,task_plugin.cpp,durable_job_api.cpp,durable_job_runtime.cpp,task_store_sqlite.cpp,durable_job_store.cpp}` 及 `src/tests/test_task/test_durable_jobs.cpp`。全批启动完成后放行后台轮询，停止前收回，启动不等待恢复。后台按原身份核实，自动启动必须匹配修订、绑定与执行服务给出的恢复依据。API 返回策略、意愿、决定、历次触发与连续性，风险确认绑定原身份。非目标是改变临时 SQL、通用调度顺序或猜测丢失的提交。验收 `test_plugin_loader|test_durable_jobs|test_durable_job_store|test_task`，本机临时 SQLite、测试插件及可控 Scheduler，覆盖未就绪、重启、停止、取消、未启用、历史互斥与普通任务。进程实证在 T4 使用同一宿主夹具复核。切片内可用同名可执行文件或对应 `ctest --test-dir build -R ... --output-on-failure` 定位错误。

T1 完成。标准汇总 `20261215T045004Z-032dabd6` 7/7，零跳过。独立子进程重开原库，受控执行服务核对派发与前次身份。原身份仍存在、执行服务未就绪、控制请求已落库、未启用策略、自然结束均未多派发。通过加载器全批就绪、正常关机顺序与普通任务回归。后续真实恢复能力按 T2 验证。

## T2 · 绑定核对、实时报文与 NPM（30 分钟）

允许 `src/framework/interfaces/ijob_recovery.h`，`src/services/task/{plugin_register.cpp,task_plugin.h,durable_job_runtime.cpp,durable_job_store.cpp}`、`src/services/scheduler/{job_recovery.h,scheduler_routes.cpp,scheduler_stream_executor.cpp}`，`src/tests/test_scheduler_e2e/{CMakeLists.txt,test_netadapter_web_e2e.cpp,test_scheduler_e2e.cpp}`。Scheduler 根据真实通道与算子声明校验前次绑定，按本次执行身份向 Task 记录实际来源时间、交付、运行与风险；只对能独立开新运行的实时采集放行，其他场景暂不放行。用受控后端、临时 SQLite 和实际插件核对缺口、运行隔离、手动控制，`cmake -B build src`（有 CMake 改动时）、同名目标及 `ctest --test-dir build -R '^(test_netadapter_web_e2e|test_scheduler_e2e|test_durable_jobs)$' --output-on-failure`；最终统一标准入口复验。无真实网卡、外部服务或生产数据。仅通过后继续 T2 的 Kafka 和基线。

补充实证 `unshare --net python3 evidence/durable-task-recovery/live.py`。在全新网络命名空间用临时 veth 和测试库验证真实 AF_PACKET + NPM 的跨进程恢复，核对两次运行标识与数据库，主机网络与业务库不变。仅终止测试自己创建的子进程。

已完成。`t2-live.log` 4/4。`live.log` 验证未固定实例标识时数据库身份改变会拒绝，`live-stable.log` 用相同 dataset_instance_id 在独立网络命名空间重启宿主，验证前后两个 NPM run_id 和缺口未知端点。

## T2 · Kafka 位点与交付（30 分钟）

允许 `src/framework/interfaces/{ikafka_recovery.h,ikafka_connection_service.h}`，`src/channels/kafka/{kafka_control.cpp,kafka_client.h,kafka_client.cpp,kafka_reader.h,kafka_reader.cpp}`、`src/services/scheduler/{job_recovery.h,scheduler_stream_executor.cpp,scheduler_routes.cpp}` 和 `src/tests/test_kafka_log_source/{kafka_source_real.cpp,test_kafka_reader.cpp}`。契约为只读核对消费组和所有分区已提交位点，打开时校验实际分配、指定起点和禁止重置。结构化无状态直传先写交付未知，确认输出并完成提交后才记录各分区下一位置。窗口、原始包、缺少确认或位点不匹配均不派发。排除跨系统事务、回放与新增窗口持久化。验收构建 `kafka_source_real test_kafka_reader test_kafka_execution`、单测同名 CTest 和 `tools/test.sh doctor --location native --filter '^test_sql_stream_windows_native$'`、`tools/test.sh integration --filter '^test_sql_stream_windows_native$' --jobs 1`。延用该夹具的原生 PLAINTEXT 受管认证与元数据预检、独占 source/sink 资源及独立 Topic、组，不改认证矩阵，不使用业务环境。测试前准备仅限统一配置中的受管依赖与缓存。通过后继续托管基线。

阶段证据。原生受管 Kafka 首次准备超时，复用已验证的缓存按原预算重试，`kafka-doctor2.log` 认证与元数据就绪；`20261215T051354Z-6763a82f` 真实 Kafka 1/1，两个宿主进程分别使用同一任务库，第二次只消费新增的一条消息，确认实际两分区起点，窗口、无提交、交付未知和位点不一致被拒绝。单测发现无宿主加载读取器时崩溃，GDB 定位 `Plugin::CreateReader` 对空查询器的访问，已改为按宿主是否提供接口启用恢复。复跑本切片单测，真实测试纳入最终复验。

因变更 `KafkaChannelDescription` 与共享 `Client`，最终另构建并运行 `test_kafka_control|test_kafka_connection_auth|test_kafka_sink_scheduler|test_kafka_packet_sink_scheduler|test_kafka_packet_npm`，对应通道发现、客户端和其余读取该结构的调度适配器，均为本机临时资源及模拟服务，无新增外部身份矩阵。

已完成 Kafka 切片，`kafka-units2.log` 2/2、`kafka-recheck.log` 1/1，新增共享契约回归在最终清单核对。

## T2 · 托管基线与恢复前复核（30 分钟）

允许 `src/framework/interfaces/icheckpoint_recovery.h`、`src/operators/baseliner/{baseliner_operator.h,baseliner_operator.cpp,durable_store.h,durable_store.cpp}`、`src/services/scheduler/{job_recovery.h,scheduler_routes.cpp,scheduler_stream_executor.cpp}`、`src/services/task/{durable_job_runtime.cpp,durable_job_store.cpp}`、`src/tests/test_baseliner_contract/test_baseliner_recovery.cpp`、`src/tests/test_scheduler_e2e/test_scheduler_e2e.cpp`。只读检查已发布代次、来源保留范围和配置，恢复前复核写入租约，实际打开后记录代次和进度，缺失或不相容不得冷启动。复核算子组件身份和 NPM 未知交付，不新增检查点格式。验收 `test_baseliner_recovery|test_baseliner_operator|test_scheduler_e2e` 同名目标、按名 CTest，终验统一标准入口。前者使用受管原生 MySQL、PostgreSQL、ClickHouse 及 SQLite，在统一夹具初始化与真实认证预检、资源锁下运行其既有连续计算对照及新检查点断言。`tools/test.sh doctor --location native --filter '^test_baseliner_recovery$'`、如需准备使用统一 fixture.prepare_databases 和实际探测。其余为本机临时 SQLite 与测试插件。只在 T2 完整验收后进入 T3。

默认测试项目的 ClickHouse 同名卷缺少当前夹具归属证明（`db-prepare.log`），不操作既有卷。数据库矩阵使用 `evidence/durable-task-recovery/environment.json`，从统一配置派生专用项目 `flowsql_recovery_1215` 和未占用的本机发布端口，凭证只从受保护的运行时引用读取，准备、诊断和测试统一指定 `FLOWSQL_TEST_CONFIG`。Kafka 继续用已通过预检的原生夹具。待本切片验收后处理共享回归 `test_kafka_sink_scheduler` 链接失败，`kafka-shared-build.log` 第 62 行显示单独编译 task_store_sqlite.cpp 的目标漏链 EnsureJobSchemaNoLock。

已完成。`db-prepare-new.log` 在隔离项目验证三种数据库原生来源与写入角色。首次直接 CTest 使用夹具默认 Docker 位置，GDB 用原生位置复现，第 5 代旧写入租约尚有效时重复创建算法任务，改为到期后二次核验。`FLOWSQL_TEST_LOCATION=native` 复验 `base-tests2.log` 3/3，含真实数据库对照。`base-scheduler.log` 1/1，`live-bound.log` 在组件身份和 NPM 交付复核后再次通过。

## T2 · 共享调用方回归（20 分钟）

只允许 `src/tests/test_kafka_result_sink/CMakeLists.txt`，该目标显式编译 Task SQLite 实现但遗漏同一存储拆出的长期任务实现，只补齐该目标源文件，不改生产链接。`cmake -B build src` 并构建 `test_kafka_sink_scheduler test_kafka_packet_sink_scheduler test_kafka_packet_npm`，对以上三个和已构建的 `test_kafka_control test_kafka_connection_auth` 按名执行 CTest，沿用上段声明的本机资源。全部通过后勾选 T2。

共享回归 4/5，`npm-gdb.log` 证明包来源契约检测被测试标识中的空格阻断，运行身份校验直接返回 invalid result execution identity，未进入 NPM。为验证本次原始包不可自动恢复与普通包执行契约，允许补正 `src/tests/test_kafka_packet_source/test_kafka_packet_npm.cpp` 的两次提交标识，不改业务与期望，重建该目标并复跑原清单。

T2 已完成。`kafka-shared2.log` 5/5，包含两种原始包来源契约冲突诊断。重启、Kafka、托管基线按上述证据验收。

## T3 · 故障分类与有限重试（30 分钟）

允许 `src/services/task/{task_plugin.h,task_plugin.cpp,task_store_sqlite.cpp,durable_job_store.cpp,durable_job_runtime.cpp,durable_job_api.cpp}`、`src/services/scheduler/{scheduler_routes.cpp,job_recovery.h}`，`src/tests/test_task/{test_durable_jobs.cpp,test_durable_job_store.cpp}`、`src/tests/test_scheduler_e2e/test_netadapter_web_e2e.cpp`。时钟注入提供秒级时间。只接受有执行器证明尚未消费和交付的暂时来源错误，原有连续性前提不可降级。到期重新核对，按上次身份撤销等待，重启遵循原预算与开关。不按错误文案猜测暂时性，不重发未知提交。构建并按名 CTest 验收 `test_durable_jobs|test_durable_job_store|test_task|test_netadapter_web_e2e`，使用测试时钟、受控采集后端和临时 SQLite，验证实际故障、重启、并发、停止、禁用、耗尽与永久错误。通过后继续 T4。

T3 完成。`retry.log` 7/7。`retry-state.log` 覆盖时钟前移、重启开关、两次耗尽、人工启动重置、并发撤销与未知输出等；`retry-source.log` 覆盖真实 Scheduler + Task + 受控网卡首次 ENETDOWN，下一次成功采集。

## T4 · 长期任务页面与跨进程操作（30 分钟）

允许 `src/frontend/src/{api/index.js,components/JobEditor.vue,components/JobRecovery.vue,views/Jobs.vue}`、`src/tests/test_task/{durable_jobs_browser.mjs,test_durable_jobs_browser.py}` 和本地隔离实证。SQL 工作台保存及长期任务页编辑策略、列表识别状态与停止、详情和本次运行查看恢复依据、核对后重新运行。复用 Element Plus 表单、表格、抽屉、确认框与 UiFeedback、UiDetails，长信息按需打开。沿用列表空态、加载、长文本、冲突、禁用、编辑、删除和普通历史回归，补充等待撤销、键盘操作、重启风险、实际恢复缺口。冻结 1440、390 像素及原夹具已有宽度，明暗主题，检查主页面与浮层滚动和操作可达性。排除导航和其他页面重构。构建 `flowsql_frontend flowsql_web flowsql`，运行 `ctest --test-dir build -R '^test_durable_jobs_browser$' --output-on-failure`，本机 Chromium、Node、临时测试宿主、SQLite 和受控等待记录，另用前述隔离 veth `live.py` 在后台恢复后启动 Chromium 验证 NPM 详情，检查实际截图和控制台。验收后继续使用说明和整体回归。

页面切片完成。`ui-build2.log`、`ui2.log` 2/2（含环境检查）。`live-tcp2.log` 记录两个相同配置的独立宿主，隔离网卡使用 `WHERE transport_protocol = 6` 仅接收夹具的 TCP 流量。两次运行先有实际会话行，再打开 Chromium，断言缺口起点等于上次进度、终点等于实际采集起点，运行标识不同且页面均可读。复核 `browser/review.png`、撤销等待和确认弹窗，控制台无异常。无过滤输入的 `live-browser3.log` 另见 NPM 批次处理失败，故障已正常进入待核对，算子处理本身超出本项范围。

## T4 · 跨进程验收发现的 NPM 终态冲突（20 分钟）

`live-browser.log` 已复现 NPM 将 `run_status=incomplete` 写入运行证据、Task 仍为 running 时被中断，自动处理误把算子故障当成宿主退出。仅允许 `src/services/scheduler/job_recovery.h` 和 `src/tests/test_scheduler_e2e/test_scheduler_mutation_guard.cpp`。不改变普通 NPM 处理或其他恢复策略。先用既有直接编译 Scheduler 的本地单测断言上次为 writing 且元数据已知时允许新开，未完成、未知或已结束均待核对。按目标构建 `test_scheduler_mutation_guard flowsql_scheduler test_netadapter_web_e2e`，`ctest --test-dir build -R '^(test_scheduler_mutation_guard|test_netadapter_web_e2e)$' --output-on-failure`，无新外部依赖。`unshare --net python3 evidence/durable-task-recovery/live.py --browser` 以同一隔离夹具复验正常重启和页面，终验回归 Scheduler 与实际 Kafka、基线。通过后更新说明并整体验收。

已完成。新增检查在 `guard-red.log` 复现未完成记录仍产生恢复计划，修复后 `guard.log` 2/2。`live-final.log` 再次验证 NPM 运行写入、不同结果标识、毫秒缺口、同一任务的两条历史、键盘打开浮层及明暗截图。

## T4 · 使用说明、整体回归与归档（30 分钟）

允许 `README.md`、`docs/{durable-tasks,versioning,vision}.md` 中长期任务相关内容、`src/services/task/durable_job_runtime.cpp` 的头文件排序、`tasks/archive/feat-durable-task-lifecycle.md` 的关联链接、当前规格和对应归档文件、工作台与需求池。保留已有其他变动。不增加新功能、部署矩阵、历史兼容层或全库验收。依据前述各切片的实际改动和共享接口，复查下列清单。全部通过、截图及 diff 核对完成后勾选 T4，将该规格文件归档并标记需求池完成，停止。

- `cmake -B build src`，`cmake --build build -j8 --target` 构建以下同名目标，浏览器对应 `flowsql_frontend flowsql_web flowsql`，真实 Kafka 对应 `kafka_source_real`。`git diff --check`，`clang-format-diff -p1 -style file` 检查改动 C++ 及 `clang-format --dry-run --Werror` 检查新头文件，`node --check` 浏览器脚本，检查文档链接与状态。
- `tools/test.sh all --location native --filter '^(test_plugin_loader|test_task|test_durable_jobs|test_durable_job_store|test_task_result_execution|test_netadapter_web_e2e|test_scheduler_e2e|test_scheduler_mutation_guard|test_kafka_reader|test_kafka_execution|test_kafka_control|test_kafka_connection_auth|test_kafka_sink_scheduler|test_kafka_packet_sink_scheduler|test_kafka_packet_npm|test_sql_stream_windows_native|test_durable_jobs_browser)$' --jobs 1`。覆盖启动门控、Task 存储/控制/重试、历史删除与结果生命周期、调度及网卡、Kafka 共享契约与真实重启、Web。`test_task_result_execution` 因任务删除和结果退役顺序而选入，使用本机临时资源。其余沿用上述依赖与锁，原生受管 Kafka 用默认统一运行时配置。
- `FLOWSQL_TEST_CONFIG="$PWD/evidence/durable-task-recovery/environment.json" tools/test.sh all --location native --filter '^(test_baseliner_recovery|test_baseliner_operator)$' --jobs 1`，使用前述隔离项目与受管数据库，再核对读取、写入、检查点恢复及连续计算对照。逐项核对两份 summary，含运行环境检查，禁止跳过。


T4 和 Feature 已完成并归档，WIP = 0。`final-configure.log`、`final-build.log` 成功，`final-core.log` 22/22 和 `final-baseline.log` 3/3。检查两组 `summary.json` 的选中、实际运行和通过清单与工作台完全一致，19 个业务用例与 6 个环境检查零跳过，1,433 份源文件与 274 份产物摘要在两组前后一致。`git diff --check`、变更 C++ 行与新头格式、版权、Node 语法和文档示例检查通过。已核对明暗和宽窄截图、风险确认、错误恢复和键盘操作。已同步长期任务使用说明、README、部署说明及愿景的对应段落，保留原有其他编辑。未运行全库、其他 Kafka 身份或镜像矩阵，未操作业务数据和原有数据库卷，未提交。
