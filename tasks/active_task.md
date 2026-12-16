# 即时工作台 · SQLite 查询结果类型保真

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
