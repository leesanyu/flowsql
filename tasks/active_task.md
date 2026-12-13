# 即时工作台

## 文档恢复

- 用户授权按对比清单 A1～A8、B1～B12、C1～C10 恢复当前产品的能力契约和使用说明。独立文档任务，无新增 Feature。README 不设行数目标，保留入门主线。
- 范围外：不改实现、运行配置、接口、测试逻辑和需求状态，不恢复历史别名或旧格式，不实操生产部署或访问用户数据，不提交 Git。
- 契约依据：当前源码、配置、机器可读 Schema、随仓库示例和断言。历史版本 51993a5 只用来查漏。入口按问题选型，参数与失败边界在对应专题维护。
- 证据放在 `evidence/docs-contracts/`（不入库）。用户原有改动已单独留存范围和摘要。每次 patch 执行 `git diff --name-only`，只允许基线和已冻结的文件。
- 每片 30 分钟。每片以 `python3 evidence/docs-contracts/check.py` 核对当片文档的链接、锚点、表格、示例语法与关键契约，执行 `git diff --check`。通过后记录、冻结下一片，最终核对全部清单再收口。
- 最终原生回归用 `tools/test.sh all --location native --filter '^(test_sql_workflow_(docs|discovery|finite|stream)|test_native_deploy_config|test_visualization_dataframe_native)$' --jobs 1`。这些测试直接读取受影响的 Markdown 或执行其中的请求。使用 `config/testing/{environment,dependencies}.json`、本机已有构建、隔离临时目录、SQLite、环形通道、测试抓包、本地服务端口及既有资源锁。无需外部数据库、Kafka、真实网卡、模型、容器启动或浏览器。按 summary 核对实际执行、零失败零跳过，验证原有无关修改未变。

## 已完成 · 入口和 SQL

- 允许修改 `tasks/active_task.md`、`README.md`、`docs/sql-workflow.md` 和上述本地证据。
- 校准来源分类、异步和长期任务资格，恢复两张矩阵、过滤、共享、执行、失败与结果读取契约。用现有断言核对同源迟加入、超时与取消及结果读取 Schema，保留 E01～E06、C01～C05。
- 构建 `cmake --build build --target sql_workflow_runtime test_native_deploy_config -j$(nproc)`。除通用检查外运行 `python3 src/tests/test_sql_workflow/test_sql_workflow.py build/output docs`，最终统一跑真实示例。

- 状态已完成。两目标构建通过（build.log），24 份请求、49 个示例关联链接检查通过，通用检查通过 93 个链接、35 个代码块、13 张表。无越界改动。

## 已完成 · 专业分析与发布

- 允许修改 `tasks/active_task.md`、`docs/npm.md`、`docs/baseliner.md`、`docs/kafka.md` 和上述证据。30 分钟。
- 补齐 B1～B7、B10、C3～C5。输入语法、配置形式、统计完整性、恢复、索引、消息交付和手动复现实例以当前代码与测试为准。保留通用 SQL 示例引用，不添加环境依赖或历史跑分。
- 验收 `python3 evidence/docs-contracts/check.py docs/npm.md docs/baseliner.md docs/kafka.md`、`bash -n tools/kafka-manual.sh`，用脚本核对新增 SQL 内的 JSON 和源码参数，核对模板、默认值及脚本命令。复用前片构建的原生分析插件和部署测试，最终统一回归。检查完成后切换。

- 已完成，44 个链接、22 个代码块、28 张表及脚本语法通过。首次参数核对发现 JSON 声明不包含运行时生成的数值范围，查明 `npm_data_contract.cpp` 绑定方式后按对应模块逐项核对（`check-analysis.py`），5 份 NPM 参数、基线字段和 Kafka 样例检查通过。

## 已完成 · 开发与探索

- 允许修改 `tasks/active_task.md`、`docs/framework.md`、`docs/data-semantics.md`、`docs/exploration.md` 和上述证据。30 分钟，WIP=1。
- 对照当前头文件、Web、算子目录、标准库客户端、统计实现、探索服务配置，补齐 A8、B11～B12、C2、C6～C7、C10。覆盖注册、生命周期、结果声明、版本解析、统计口径与独立部署。
- 验收 `cmake --build build --target flowsql_visualization -j$(nproc)`，`python3 evidence/docs-contracts/check.py docs/framework.md docs/data-semantics.md docs/exploration.md`，核对 API 和客户端调用、Python 发布接口及示例。标准探索原生回归在最终统一执行。通过后切换。

- 已完成，探索目标构建通过。检查 117 个链接、15 个代码块、13 张表，探索 Compose 渲染通过。用三笔订单执行两个 Python 示例，均价、最大值、视图和预检 Schema 通过。实际运行说明客户端，默认只读，激活后预检 compatible，执行得到一致的三行。按示例参数调用 11 个统计实现，均生成主表及视图。

## 已完成 · 部署与恢复

- 允许修改 `tasks/active_task.md`、`docs/versioning.md`、`docs/diagnosis.md`、`docs/vision.md` 中的长期任务规划段以及上述本地证据。30 分钟，WIP=1。
- 补回 A7、B8～B9、C8～C9。核对原生与 Compose 存储、跨机交付、开发依赖、受控服务和 Agent 的入口、权限与恢复条件。仅将愿景中已交付的长期任务能力与规划分开，不动用户其他修改。
- 验收 `python3 evidence/docs-contracts/check.py docs/versioning.md docs/diagnosis.md docs/vision.md`，按文档逐个执行 `docker compose ... config --quiet`，核对 `tools/diagnosis_manual.py` 子命令、部署配置、Schema 与调用方，比较原愿景副本。只验证声明和命令参数，不启动容器、调用模型或发布镜像。复用已有产物，最终执行原生文档回归。通过后切换。

- 已完成，68 个链接、15 个代码块、9 张表通过。基础、数据库叠加及三套独立开发 Compose 均可渲染，独立配置各有既有 `version` 字段弃用警告。核对 9 个诊断脚本子命令、18 个数据及报告工具、7 个会话入口和 JSON 参数。原愿景副本比对仅变化长期任务规划段。

## 已完成 · 文档串联与验收

- 允许修改 `tasks/active_task.md`、`README.md`、`docs/sql-workflow.md`、`docs/npm.md`、`docs/kafka.md` 和本地证据。30 分钟，WIP=1。统一从能力矩阵、开发与部署入口直达相应契约，核对前后示例标签、实体、字段与目标，按简洁、清晰、准确、完整审查，不设行数限制。
- 用 `src/tests/test_sql_workflow/test_sql_workflow.py` 隔离原生服务、文档示例 CSV 和抓包实际执行首页聚合及新增两阶段过滤，核对结果页。运行顶部冻结的 6 项筛选回归并核对 summary。最终执行 `python3 evidence/docs-contracts/check.py README.md docs/{sql-workflow,npm,baseliner,kafka,framework,data-semantics,exploration,versioning,diagnosis,vision}.md`、`python3 evidence/docs-contracts/check-analysis.py`、`sha256sum -c evidence/docs-contracts/preexisting.sha256`、`git diff --check` 和允许范围核对。仅文档改动，无新构建目标，复用前片构建。通过后记录状态并停止。

- 首页明确两张矩阵、来源判定、同源约束、常见失败及恢复范围。NPM 示例沿用模板的 HTTPS、DNS 标签，明文 HTTP 另设规则。Kafka 直通与窗口示例使用不同出口及实体。
- 原生隔离执行首页订单聚合、结果分页和窗口示例，得到 A 店均价 150、B 店均价 40、两个窗口三行。测试抓包经来源与算子两次过滤，1,024 字节阈值为零行，1 字节为一行。证据脚本首次跨块误取 JSON，已按代码块独立读取并复验通过。
- `tools/test.sh` 汇总 `evidence/test-environment/20261213T130344Z-1f6de34c/summary.json`，6 项目标测试及 5 项环境检查全部通过，11 项选中、执行、通过，失败、跳过、未执行均为 0。示例契约覆盖 24 份请求、53 个关联链接。11 份文档共检查 339 个本地链接、87 个代码块、64 张表，专项参数校验通过。
- 本次只修改说明与工作台。未启动真实外部数据库、Kafka、网卡、模型、镜像部署或浏览器，未执行性能测量。用户原有需求与规格摘要一致，愿景只同步长期任务规划段。`git diff --check` 与允许文件核对通过。本次文档恢复已完成，停止，不提交。
