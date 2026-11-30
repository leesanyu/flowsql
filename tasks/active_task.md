# 工作台：诊断模型配置与正式交付

- 用户授权：模型/网关/Skills 是产品组成部分，连续完成正式配置管理、可复建交付和管理归档；不只保留本机或临时目录的配置。
- Feature：`diagnosis-model-release`；规格 `tasks/archive/feat-diagnosis-model-release.md`。
- 业务意图：外置诊断部署者从仓库与分发包取得同一模型/网关配置、宿主接入工具和使用说明，配置与验收可追溯且发布不依赖开发机临时文件。
- Non-Goals：不实施F4/F5、GUI或专用Agent；不改变Skill方法、DNS评分或业务权限；不发布、提交或推送；不将真实Key或本机绝对路径放入公共模板；不运行12次付费评测。
- 唯一配置契约：产品 `config/diagnosis-skills/models.json` 承载 `codex/apps`；测试环境的 `models` 改为此文件的路径字符串，禁止同时接受旧内联模型对象。相对路径相对各自配置文件；冻结测试时同时冻结模型文件并保持秘密引用绑定。环境/文件引用只在真正调用时读取。
- 主链路：版本管理的模型配置 → 产品接入CLI或统一测试入口读取 → 外置宿主/最小Responses探针使用同一参数与秘密引用 → 非秘密身份与结果留证；CMake → 可重复宿主接入包 → 在仓库外解包使用。

## 当前 Atomic Slice：T3 / S4 正式说明、完整定向验收与归档

- 状态：已完成，WIP=0；2026-11-30T10:23Z起的最终验收检查点通过并正式归档。
- 允许文件：本工作台、规格及对应`tasks/archive/feat-diagnosis-model-release.md`、`tasks/product_backlog.md`、`docs/diagnosis-skills.md`、`docs/testing.md`、`README.md`、`config/diagnosis-skills/models.schema.json`（仅JSON格式）、`evidence/diagnosis-model-release/`；本切片无产品逻辑改动。可一次性更新本轮已创建的`/root/.config/flowsql/gateway-testing-environment.json`及新建`gateway-models.json`为当前引用格式，不改其他宿主配置。
- 步骤：更新正式配置/包/CLI说明、README入口；迁整本轮本地配置为正式模型引用；运行冻结最终清单和一次真实CLI最小probe；仅审查本轮diff并记录发布身份，全部通过后归档Feature。
- 验收：工作台最终清单、JSON格式、Ruff增量、文档链接/契约一致、现有改动保全；真实probe最多一次180秒，使用用户已指定Key文件，不调业务工具。
- 依赖：本地工具及此前验证的用户网关；Key仅私有文件引用，无外部数据库/Kafka或容器。
- 停止条件：T1~T3全验收、规格正式归档/需求池完成、发布模板与包/源码一致；不commit/push/发布。

## 切片证据

- S1：规格40非空行/三个任务、契约单轮审阅完成，未创建运行时或工作台功能。
- T1/S2：模型6、配置8（含真实C++helper）、fixture7、runner9、cleanup11、评测8项单测全通过；CMake test_environment_config构建成功。冻结模型文件后修改原文件不影响已加载快照；旧内联模型对象明确拒绝。新模块及评测调用Ruff全绿，共享配置仅保留基线告警，无新增；本轮未发远端模型请求。
- T2/S3检查点：新模型/包单测11项通过，原Skill包12项通过，变更产品Python Ruff全绿。BUILD_TESTING=OFF全新构建首轮配置非零：`cmake/product_version.cmake:29 target_sources` 找不到尚未由file(GENERATE)输出的build_record.cpp（日志configure-without-tests.log）。该问题直接阻塞本Feature干净目录交付，最小修复为配置阶段生成同内容文件，并新增跨子目录首次构建断言；因此扩入版本CMake文件及对应测试，最终清单增加test_product_version/test_product_release，不扩展无关模块。
- T2/S3完成：产品模型/分发包11项（含8种失败协议/网络子场景）、Skill12项及版本8项全部通过；版本生成时机已修正。正常构建和全新BUILD_TESTING=OFF均成功构建两个包及runtime配置；重复构建保留运维已修改模型配置。无仓库PYTHONPATH的解包CLI通过validate及真实本地SSE probe，假Codex验证Key仅环境绑定。独立构建证据见independent-build.json，未增加远端模型调用。

## Feature 最终验收清单

- 构建：`cmake -B build src`；`cmake --build build --target test_environment_config diagnosis_skills_package diagnosis_host_package flowsql_runtime_config -j4`。
- 定向回归：`tools/test.sh all --location native --filter '^(test_environment_config|test_environment_fixture|test_environment_runner|test_environment_cleanup|test_diagnosis_skills|test_diagnosis_evaluation_unit|test_diagnosis_models|test_product_version|test_product_release)$' --jobs 1`，含自动fixture，必需零跳过。
- 选择依据：正式模型源替换测试模型内联配置，直接影响config/runner快照/fixture资源身份及模型调用；包增加产品工具和配置，需要包完整性、身份变更、解包后独立运行与实际路径测试。不影响DNS数值或Skill内容，不重跑业务模型矩阵、数据库/Kafka或容器。
- 依赖：现有Python/Node/CMake/Codex，发布CLI仅Python标准库；纯单测无远端模型依赖，使用本地HTTP夹具验证失败和流式完成契约。最终最多一次真实网关最小probe（180秒、无工具、估算≤$1.50，实际账单未知）；Key仅引用用户0600文件。
- 交付核验：包在仓库外解包后以无仓库PYTHONPATH验证配置和探针/宿主启动参数；可重复构建和SHA256清单，配置/CLI源码改变会改变包身份；构建测试关闭时产品包target仍可用。
- 质量：变更Python Ruff、JSON/JS Prettier、git diff检查；共享工具既有lint告警只比较本轮增量。每patch核对 `git diff --name-only`，保留全部既有其他任务改动。

## 基线与历史

- 此前配置化定向run `20261130T094438Z-63c64ce6` 8/8；新网关最小Responses请求返回200/completed/gpt-6.1-sol/OK，13.809秒，估价$0.0016536，真实账单未知。此前证据在 `evidence/diagnosis-model-config/`；不把最小请求当完整调查链路验收。
- F3原始完整调查/Apps/12次评测归档保持，Skill内容未变；本Feature单独承担新增正式配置和交付结果。
- 本轮基线备份与摘要：`evidence/diagnosis-model-release/baseline/`、`baseline-sha256.json`（不入库）；秘密未复制。

## 最终完成证据

- T3/S4：标准run `20261130T102513Z-ac535cfb` 11/11通过、零失败/跳过/未执行；运行前后源码/产物摘要稳定。产品CLI真实网关probe HTTP200、completed、gpt-6.1-sol、OK，3.326秒；估价$0.0009316、实际账单未知。
- 正式源码/模板/Schema/CLI/包target与用户文档均在仓库范围管理；宿主包内容身份56fdb865…133b6ed，原Skill身份不变，正常和关闭测试构建包字节一致。包内无真实Key或本机绝对路径；运行配置保留部署者修改。
- Feature T1～T3全部勾选并归档至 `tasks/archive/feat-diagnosis-model-release.md`，需求池已完成。本机配置已一次性整理为当前双配置引用格式，真实Key仍由用户私有0600文件管理。
- 新产品Python Ruff、JSON格式和diff通过；共享工具既有告警无新增；本轮只改允许范围，保留全部其他任务改动。完整证据 `evidence/diagnosis-model-release/acceptance.json`，不入库。
- 未验证：Codex完整调查和MCPJam续查经新网关、容器、其他模型/平台；未Git提交/推送或对外发布。
