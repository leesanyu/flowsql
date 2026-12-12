# FlowSQL

基于 SQL 的实时数据处理与分析共创平台

## 项目简介

FlowSQL 通过扩展 SQL 统一数据接入、算子处理和结果输出。当前支持 DataFrame、四类数据库、PCAP/PCAPNG、
Linux 网卡与 Kafka 数据通道，提供 `npm.basic` 网络会话和协议分析，以及 `explore.baseliner` 时间序列基线评估与预测。
用户可在 Web 控制台管理通道、算子与任务，将离线分析和持续采集结果写入数据库或发布到 Kafka。

平台采用 Gateway + RouterAgency 插件架构：所有 C++ 服务共享同一个框架程序（加载不同 .so），业务插件通过 IRouterHandle 声明路由，RouterAgencyPlugin 统一收集并向 Gateway 注册，Python Worker 作为独立 FastAPI 进程运行。专用诊断 Agent 是另一个独立 Python 应用服务，通过受控 HTTP 工具调用数据和证据插件，独立于 Scheduler、Worker 与 MCP 的生命周期。控制面统一走 HTTP + URI 路由，数据面通过共享内存 / Arrow IPC 实现零拷贝传输。

受控数据服务由同一框架加载 `flowsql_data_access` 插件，持有主体权限、执行预算、任务和结果；独立 Python MCP 服务通过该专用 HTTP 入口接入，可单独安装和启停，无需 Worker、Agent 或模型。见 [受控数据与 MCP 接入](docs/agent-data-access.md)。

可选证据插件沿用同一 HTTP/MCP 入口，持久保存真实结果及报告修订，提供独立认证阅读页、表格、八类交互图形、静态 SVG 与持久选区，支持普通客户端编辑及 Markdown/PDF 离线导出；源库变化或服务重启后仍可重读。见[诊断证据、图表与报告](docs/diagnosis-artifacts.md)。

独立专用诊断 Agent 提供按主体隔离的会话、流式事件、追问、取消和磁盘恢复，复用同一模型配置、DNS Skill 及证据报告能力；见[独立诊断 Agent](docs/diagnosis-agent.md)。

外置诊断提供可复建的宿主接入包，正式管理模型/网关配置、秘密引用、接入CLI与DNS Skill；配置模板和工具随包分发，测试引用同一模型来源。见[外置 Agent 诊断与 Skills](docs/diagnosis-skills.md)。

常用入口：[快速开始](#快速开始) · [SQL 采集、分析与输出指引](docs/sql-workflow.md) · [SQL 与阶段过滤](#sql-过滤能力) ·
[实时网卡采集](#netadapter-实时网卡采集) · [Kafka 接入与发布](#kafka-接入与发布) ·
[NPM 分析](#npmbasic-网络会话与协议分析) · [基线分析](#explorebaseliner-基线分析) ·
[标准统计与探索](docs/statistical-exploration-operators.md) · [通道与算子说明](docs/data-semantics.md) · [任务能力与入口](#sql-任务能力矩阵当前) · [测试](#测试) · [文档索引](#文档)

## 核心特性

- **插件化架构**：所有功能模块以 .so 插件形式加载，统一框架程序驱动
- **RouterAgency 路由**：业务插件实现 IRouterHandle 声明路由，RouterAgencyPlugin 收集后向 Gateway 注册，插件对 HTTP 完全无感知
- **Gateway 转发**：Trie 最长前缀匹配，KeepAlive 自动续期，服务故障自动重启
- **C++ ↔ Python 桥接**：共享内存 + Arrow IPC 零拷贝数据传输，HTTP 仅传控制指令
- **SQL 驱动**：扩展 SQL 语法统一数据采集、分析、探索操作
- **流批双模式统一**：Batch 与 Stream 均采用 SQL 驱动、统一任务管理与统一插件体系
- **三类算子统一管理**：内置算子（builtin）+ Python 算子 + C++ 插件算子统一走 `/api/operators/*`
- **离线与网卡采集**：PCAP/PCAPNG 上传、持久化通道与离线过滤；NetAdapter 在同一观测域采集多张网卡，支持 AF_PACKET、PF_RING Classic、AF_XDP copy/generic-SKB
- **网络会话与协议分析**：`npm.basic` 统一 Basic 周期统计、Session 性能分析、DNS/HTTP/1/TLS/ICMP 分析与可选流量标签，离线和实时来源共用会话与周期语义
- **NPM 分族结果存储与查询**：IPv4/IPv6 独立实体与物理表，SQLite、MySQL、PostgreSQL、ClickHouse 托管全部启用实体，按运行查询 history/latest/final；ClickHouse 使用 ArrowStream 列式批量写入
- **通道与算子说明**：在具体通道内查看结构并一次保存含义；三类算子围绕输入、参数、输出及条件直接阅读和编辑说明，Python 源码在前，契约按需展开。Web 与普通 HTTP 客户端共用默认精简说明、同版本详情及未知状态，保留完整契约、补充说明和历史；[对象入口与客户端使用说明](docs/data-semantics.md)
- **配置资源版本化**：JSON/YAML/XML 配置通道持久化，消费者通过精确 revision 冻结任务配置
- **在线基线检测**：Baseline 插件通过 `IBaselineService` 提供 `Optional Bootstrap`、在线 rolling、基线 band、maturity / score trust 和 Relation fusion 能力
- **SQL 基线分析**：`explore.baseliner` 分析数据库或 DataFrame/CSV 快照，支持 Value/Ratio/Relation 评估、未来预测、预算受控的批量结果和独立模型参数输出；托管数据库出口支持模型、消费位置与结果联合恢复
- **Kafka 接入与发布**：结构化 JSON source、分析结果 JSON sink、原始包 packet source/sink 四类通道，支持 TLS/mTLS、SASL 认证、成功处理后位点确认、重放与可观察交付状态，详见 [Kafka 使用说明](docs/kafka.md)
- **Web 管理**：Vue.js 前端 + REST API，支持通道/算子/任务管理
- **数据库探索**：SQLite/MySQL/PostgreSQL/ClickHouse 共用 Web 顶栏或独立入口，使用 Graphic Walker 观察柱状/折线/散点图，原生 SQL 计算、查询有界可取消；同一工作区还可探索 CSV 导入与任务输出的命名 DataFrame，按不可变快照版本化计算并在来源结束后继续使用；见 [数据探索说明](docs/exploration.md)
- **可重复测试环境**：统一运行时配置、隔离数据库/Kafka 夹具、实际执行位置的认证预检，以及选中/执行/通过/失败/跳过/未执行清单

## 快速开始

### 开发依赖服务

以下是手动开发用的可选服务示例；首次部署需在 Web 中创建对应数据库通道，不预置数据库连接。
自动化回归通过[统一测试入口](#测试)准备隔离资源，使用 `config/testing/environment.json` 中的运行时配置。

**MySQL**

```bash
docker compose -f config/docker-compose-mysql.yml up -d
```

连接参数：`127.0.0.1:3306`，用户 `flowsql_user`，密码 `flowSQL@user`，库 `flowsql_db`

**ClickHouse**

```bash
docker compose -f config/docker-compose-clickhouse.yml up -d
```

连接参数：HTTP `127.0.0.1:8123`，TCP `127.0.0.1:9000`，用户 `flowsql_user`，密码 `flowSQL@user`，库 `flowsql_db`

**PostgreSQL**

```bash
docker compose -f config/docker-compose-postgres.yml up -d
```

连接参数：`127.0.0.1:5432`，用户 `flowsql_user`，密码 `flowSQL@postgres`，库 `flowsql_db`

**Kafka（手动测试 source / sink）**

```bash
./tools/kafka-manual.sh up
./tools/kafka-manual.sh seed
```

原生连接 `127.0.0.1:19092`，PLAINTEXT，无账号密码；提供固定 source/sink Topic 和持久数据卷。
按页面逐项填写连接/source/sink、运行异步 SQL、检查输出和重复测试，见
[Kafka 手动测试完整指导](docs/kafka.md#docker-手动测试环境)；其中有可复制的 API 命令和常见问题处理。
`./tools/kafka-manual.sh down` 停止环境并保留数据。

### 环境要求

- CMake 3.28+；自动安装系统依赖支持 Ubuntu 24.04（Linux x86_64）
- Python 3.10+（Python 算子运行时；当前源码使用 `X | None` 类型注解）
- Node.js 20.19+（20.x）或 22.12+、npm（构建当前 Vite 7 前端时需要）

### 系统编译依赖

- `libicu-dev`（或提供 `libicuuc` / `libicui18n` 的等价开发包）
  - 用途：Baseline 插件的业务时区换算
  - 对应 CMake 依赖：`find_package(ICU REQUIRED COMPONENTS uc i18n)`
- DPDK 开发库与 pkg-config：Flow Labeling 的构建依赖，DNS/HTTP/1/TLS 模块需要可用的标签 provider。
  默认 `FLOWSQL_FLOW_LABELING=ON`，CMake 检查并安装缺失的 `libdpdk-dev`；
  显式 AUTO/OFF 的行为及所选采集后端的限制见 [构建说明](docs/building.md)。
- PF_RING Classic、libxdp/libbpf：所选采集后端的可选依赖，缺少时该 provider 明确报告不可用；
  AF_PACKET 不依赖这些可选库。内核、设备与权限要求见 [NetAdapter 说明](docs/netadapter.md#构建与插件)。

### 编译

在仓库根目录执行标准入口。CMake 会检查并安装缺少的 Ubuntu 系统构建包，准备兼容的 Python Worker / PyArrow 22.0.0 环境，并将前端构建纳入普通构建：

```bash
cmake -B build src
cmake --build build -j$(nproc)
```

首次构建需要网络，系统包安装需要 root 或可用的非交互 sudo；依赖已满足时不运行 apt。
若依赖由外部管理，配置时添加 `-DFLOWSQL_INSTALL_SYSTEM_DEPS=OFF`，仅检查、不安装系统包。
前端产物直接生成到 `build/output/static`，无需预先手动生成 `src/frontend/dist`。
详细包清单、Python/Node 缓存、构建开关及首次构建边界见 [从源码构建](docs/building.md)。

### 运行

**单进程模式（开发调试）**

完成上述构建后，在仓库根目录执行：

```bash
./start.sh
```

`start.sh` 从 `build/output` 启动，使用同步到该目录的 `config/deploy-single.yaml`；普通启动复用已有前端资源。
Kafka 管理默认启用，首次启动自动准备持久配置与主密钥，后续复用；默认状态保存在用户的 Linux 状态目录，
不随 `build/` 清理。可用 `FLOWSQL_KAFKA_STATE_DIR` 指定绝对路径，详见 [Kafka 部署说明](docs/kafka.md)。

**多进程模式（生产部署）**

```bash
cd build/output
LD_LIBRARY_PATH=. ./flowsql --config config/deploy-multi.yaml
```

启动后浏览器访问 `http://127.0.0.1:8081` 进入管理界面。

### Docker 镜像发布与部署

`Dockerfile` 负责把已编译的 C++ 程序、插件、前端静态资源和 Python Worker 打包成同一个镜像；
`docker-compose.yml` 使用该镜像启动 Gateway、Web、Scheduler 和 Python Worker。
`docker-compose.databases.yml` 是可选的叠加文件，为基础编排增加 MySQL、PostgreSQL、ClickHouse，
并让 Scheduler 等待这些数据库就绪；它不能单独运行。

在**构建机器的仓库根目录**，先生成前端和 C++ 产物，再制作镜像。Dockerfile 会直接复制 `build/output` 和
`.thirdparts_installed/yaml-cpp` 的产物，不会在镜像内编译 C++。Compose 固定加载 Flow Labeling 插件，
默认构建会准备 DPDK；关闭自动安装时，缺少该依赖将使配置失败：

```bash
cmake -B build src
cmake --build build -j$(nproc)
python3 tools/release.py image --tag flowsql:latest
```

在同一台机器部署基础服务：

```bash
docker compose -f docker-compose.yml config --quiet
docker compose -f docker-compose.yml up -d
docker compose -f docker-compose.yml ps
```

若要同时由 Compose 启动三个数据库，部署目录还需包含 `docker-compose.databases.yml` 和
`config/clickhouse/` 下的 `config.xml`、`users.xml`、`default-user.xml`，然后使用两份文件：

```bash
docker compose -f docker-compose.yml -f docker-compose.databases.yml config --quiet
docker compose -f docker-compose.yml -f docker-compose.databases.yml up -d
docker compose -f docker-compose.yml -f docker-compose.databases.yml ps
```

两种方式的 Web 入口都是 `http://部署主机:8081`。首次部署不预置数据库通道，请在 Web 通道管理中按实际
连接参数创建通道。基础编排不启动 MySQL；使用数据库叠加文件时，容器内 MySQL 地址为 `mysql:3306`。
数据库叠加文件使用示例密码，正式部署前应修改数据库服务密码，并按需要调整对宿主机开放的端口。
基础 Compose 已启用 Kafka 管理，配置、主密钥及通道定义保存在 `kafka-state` 命名卷；重建容器后复用，
无需额外生成密钥或加入 Kafka 覆盖文件。Kafka broker 由部署方提供。

**通过镜像仓库跨机器发布**：将镜像推送到镜像仓库，并把所用的 Compose 文件复制到部署机器；使用数据库叠加文件时还需复制 ClickHouse XML 文件。
产品服务统一使用 `FLOWSQL_IMAGE` 选择镜像，默认 `flowsql:latest`；部署具体版本时直接指定完整镜像名：
发布前先按[版本说明](docs/versioning.md)完成对应版本的提交、构建验收和标签校验。以下以 `0.5.0` 为例：

```bash
# 构建机器：将地址与版本号替换为实际值
python3 tools/release.py verify --version 0.5.0
python3 tools/release.py image --tag registry.example.com/flowsql:0.5.0
docker push registry.example.com/flowsql:0.5.0

# 部署机器
docker pull registry.example.com/flowsql:0.5.0
FLOWSQL_IMAGE=registry.example.com/flowsql:0.5.0 \
  docker compose -f docker-compose.yml -f docker-compose.databases.yml up -d
```

**通过镜像文件跨机器交付（无需镜像仓库）**：在构建机器完成上述本地镜像构建后，使用 `docker save`
保存镜像及 `flowsql:latest` 标签，并将部署配置一起打包：

```bash
# 构建机器，在仓库根目录执行
docker save flowsql:latest | gzip > flowsql-latest.tar.gz
tar -czf flowsql-compose.tar.gz docker-compose.yml docker-compose.databases.yml config/clickhouse
```

将这两个压缩包复制到部署机器，在一个新的部署目录中导入镜像并解开配置，然后启动基础服务：

```bash
gzip -dc flowsql-latest.tar.gz | docker load
tar -xzf flowsql-compose.tar.gz
docker image inspect flowsql:latest
docker compose -f docker-compose.yml config --quiet
docker compose -f docker-compose.yml up -d --pull never
```

若部署机器**完全离线**且要使用数据库叠加文件，还须在有网络的构建机器取得与 Compose 一致的三个数据库镜像，
将它们单独打包并复制到部署机器：

```bash
# 构建机器
docker pull mysql:8.0
docker pull postgres:16
docker pull clickhouse/clickhouse-server:24.3
docker save mysql:8.0 postgres:16 clickhouse/clickhouse-server:24.3 | gzip > flowsql-databases.tar.gz

# 部署机器：已导入 flowsql-latest.tar.gz 并解开 flowsql-compose.tar.gz
gzip -dc flowsql-databases.tar.gz | docker load
docker compose -f docker-compose.yml -f docker-compose.databases.yml config --quiet
docker compose -f docker-compose.yml -f docker-compose.databases.yml up -d --pull never
```

镜像文件只包含程序和镜像内的初始配置，不包含 Compose named volumes 中的运行数据；迁移已有部署时须单独备份和恢复这些卷。
构建机器与部署机器还应使用兼容的 CPU 架构。保留镜像标签请使用 `docker save/load`，不要使用容器的 `docker export/import`。

Compose 使用 named volumes 持久化配置、上传文件和算子；数据库叠加文件还会持久化数据库数据。`flowsql-config` 首次创建时从镜像获得
初始配置，此后更新镜像不会覆盖卷内的 `flowsql.yml`；升级前应备份需要保留的卷，并单独处理配置变更。

### PCAP 文件通道持久化

正式部署中的 `pcapfile` 插件会持久化已经创建或上传的离线通道配置。SQL 任务执行完成以及插件 `Stop()`
只释放任务 reader 或关闭运行期文件句柄，不删除基础通道记录；服务重启后会按原逻辑名称、规范化文件路径和
回放参数恢复通道，后续 SQL 会为该通道创建新的 reader 并从文件开头读取。只有用户显式删除通道时，Scheduler
才移除持久记录；上传目录中的受管 PCAP 文件继续由 Web 按既有安全校验和删除顺序负责。

单进程和 Guardian 配置使用 `db_path=./meta/flowsql_meta.db` 与 `upload_dir=./uploads`。这两个相对路径都以
FlowSQL 运行目录为基准；使用 `start.sh` 时，数据库实际位于 `build/output/meta/flowsql_meta.db`，受管文件位于
`build/output/uploads/pcapfile/`。二者属于同一运行数据单元，备份、迁移或清理时必须一起处理；删除整个
`build/output` 会同时删除数据库和上传文件，不会留下仅有持久记录或仅有受管文件的分裂状态。

Docker 配置使用 `/opt/flowsql/uploads/.meta/pcapfile.db`，数据库和上传文件都位于 `pcap-uploads` named
volume，不写入容器临时层。迁移或备份 Docker 部署时应把该 named volume 作为一个整体处理，避免数据库记录
与 PCAP 文件分离。

没有配置 `db_path` 的嵌入式或测试实例仍使用易失模式；这种模式下通道不会跨进程重启恢复，不建议用于正式
部署。

### 配置资源通道持久化

正式部署中的 `libflowsql_config_channel.so` 在 Scheduler 进程内提供配置资源通道，并通过 SQLite 永久保存
JSON、YAML、XML 原文及其不可变 revision。消费者只使用 `config.<name>@<revision>` 精确引用；发布新版本或
重启 Scheduler 不会改变旧引用对应的格式、Schema、摘要和内容。配置资源按普通非秘密控制面数据处理，不应
用于保存密码、私钥或证书。

单进程和 Guardian 配置使用 `db_path=./meta/flowsql_meta.db`；相对路径以 FlowSQL 运行目录为基准，使用
`start.sh` 时实际位于 `build/output/meta/flowsql_meta.db`。Docker 配置使用
`/opt/flowsql/uploads/.meta/flowsql_meta.db`，该路径由 Scheduler 的 `pcap-uploads` named volume 覆盖。
备份、迁移或清理部署时必须保留这个 SQLite 文件，才能在重启后恢复 current 指针和全部历史 revision。

### 前端构建

在仓库根目录安装依赖。首次运行或前端修改后，用 `--build-frontend` 重建、同步静态资源并启动：

```bash
npm install --prefix src/frontend
./start.sh --build-frontend
```

只构建和同步、不启动服务时执行：

```bash
npm run build --prefix src/frontend
cmake -E copy_directory src/frontend/dist build/output/static
```

普通 CMake 构建会根据前端源文件依赖更新 `build/output/static`；也可运行
`cmake --build build --target flowsql_frontend` 只更新前端。上述手动入口仍可用于单独调试前端。

### 测试

完成构建后，在仓库根目录使用统一测试入口。测试配置只有一个来源
[`config/testing/environment.json`](config/testing/environment.json)，每套用例的依赖、执行位置与资源锁由
[`config/testing/dependencies.json`](config/testing/dependencies.json)声明。

```bash
# 本地用例，不启动数据库、Kafka 或 Docker 服务
tools/test.sh unit
# 只读检查已有依赖的配置、连接与认证
tools/test.sh doctor
# 按声明准备隔离资源并执行集成测试
tools/test.sh integration --jobs 4
# 完整验收：不加筛选，核对全部实际执行清单
tools/test.sh all --jobs 4
# 仅核对 NPM 配置、SQLite 托管结果与 Scheduler 链路
tools/test.sh unit --filter '^(test_npm_basic|test_npm_result_sqlite|test_scheduler_e2e)$'
```

集成测试默认运行在 Docker 网络；原生调试显式使用 `--location native`，从实际位置重新预检。
切换配置使用 `--config /absolute/path/environment.json` 或 `FLOWSQL_TEST_CONFIG`，无需重新编译。
首次集成执行所需的固定镜像、身份服务和本机依赖见 [统一测试环境说明](docs/testing.md)。
`doctor` 的 Kafka 检查只验证认证和元数据，读写权限由数据面测试独立验证。

直接运行 `ctest --test-dir build --output-on-failure` 也会执行同一 guard、fixture 与资源锁。
缺依赖、认证失败、环境跳过或必需用例未执行均不能计为通过；带筛选的结果仅代表选中清单。
脱敏日志与 `summary.json` 写入 `evidence/test-environment/<run_id>/`，本地证据不入库。

## 架构

### 服务拓扑

```
浏览器
  │
  ▼
WebPlugin (8081) ── 静态文件 / API 代理入口
  │  去掉 /api 前缀
  ▼
GatewayPlugin (18800) ── Trie 最长前缀匹配转发
  ├── /api      → RouterAgencyPlugin (18802) → WebPlugin 路由
  ├── /channels → RouterAgencyPlugin (18803) → DatabasePlugin / SchedulerPlugin 路由
  ├── /tasks    → RouterAgencyPlugin (18803) → TaskPlugin 路由
  ├── /scheduler→ RouterAgencyPlugin (18803) → SchedulerPlugin 内部调度路由
  └── /operators→ RouterAgencyPlugin (18803) → CatalogPlugin 统一入口
                                             → BinAddonHostPlugin（C++ 插件生命周期）
                                             → BridgePlugin / PyWorker（Python 算子发现与执行）
```

### 请求链路

```
前端 → POST /api/channels/database/add (8081)
  → WebPlugin 去掉 /api → POST /channels/database/add → Gateway (18800)
  → Trie 匹配 /channels → RouterAgencyPlugin (18803)
  → DatabasePlugin::HandleAdd
```

### 核心接口

```
IPlugin（生命周期）
├── IRouterHandle（声明 HTTP 路由，对 HTTP 无感知）
├── IChannel（数据通道）
│   ├── IDataFrameChannel（批处理）
│   ├── IDatabaseChannel（数据库 Reader/Writer 工厂）
│   ├── IStreamChannel（流式）
│   └── IBlockStreamChannel（批次数据流，如 pcapfile、netadapter、kafka）
├── ICaptureBlockStreamReader（原始包与同次采集进度、身份、计数）
├── IBlockStreamAcknowledgement（处理及当次投递成功后显式确认）
├── IOperator（数据算子：Work(in, out)）
├── IBlockTransformOperator（创建任务私有的批次变换会话）
├── IConfigChannelRegistry（精确版本的配置快照）
├── IKafkaConnectionService（连接、通道与验证控制面）
├── IFlowLabelingProvider（会话主标签匹配能力）
└── IBaselineService（进程内在线基线能力，不直接暴露 HTTP 路由）
```

IPlugin 生命周期由宿主框架分阶段推进：先调用全部插件的 `Option()`，再调用全部 `Load()`，最后调用全部
`Start()`，使启动阶段能发现同进程已注册的接口。框架不得在同一插件实例的
`Option()` / `Load()` / `Start()` / `Stop()` / `Unload()` 回调之间制造并发，
也不得让 `Stop()` / `Unload()` 与该插件已经暴露出去的业务接口调用并发执行。
插件业务接口自身的并发能力由各接口文档单独声明。

Baseline 插件是同进程能力插件，调用方通过 `IID_BASELINE_SERVICE` 获取
`IBaselineService`，再创建 Value / Ratio / Relation task。它不通过
RouterAgency 直接注册 HTTP 路由；若某个部署需要使用 baseline，必须在同一
C++ 服务进程的插件列表中加载 `libflowsql_baseline.so`。

### URI 设计约束

详见 [架构设计](docs/framework.md)。

**概要：**

| 层 | 格式 | 示例 |
|---|---|---|
| 前端对外（WebPlugin 8081） | `/api/{资源}[/{动作}]` | `/api/channels/list`, `/api/tasks/result` |
| 内部服务间（RouterAgencyPlugin） | `/{资源}[/{子类型}]/{动作}` | `/channels/database/add`, `/tasks/batch/execute`, `/tasks/stream/execute` |
| Gateway 管理（内部专用） | `/gateway/{动作}` | `/gateway/register`, `/gateway/routes` |

常见动作词汇（非穷举）：`list` / `query` / `detail` / `add` / `remove` / `modify` / `preview` / `execute` / `status` / `stop` / `cancel` / `refresh` / `reload`

## SQL 语法示例

完整的数据准备、能力发现、执行入口、结果核验与结束步骤见 [SQL 采集、分析与输出指引](docs/sql-workflow.md)。
其中 E01～E06 提供可复现的本地示例；真实网卡与 Kafka 的 C01～C05 为条件模板，需准备对应部署与权限。
下列片段仅展示语句形状，来源、算子和中间通道均须先创建或激活。

```sql
-- 批处理算子示例（需先准备 dataframe.input 通道）
SELECT * FROM dataframe.input USING builtin.passthrough INTO dataframe.output

-- 流式单 SQL 示例（内置流式算子）
SELECT * FROM tcp_session_mock.tcp_src
USING builtin.tcp_service_merge_stream
INTO dataframe.serviceaccess

-- 流式多 SQL（Group DAG）示例
SELECT * FROM ring.src
USING builtin.passthrough_stream
INTO stream.mid;
SELECT * FROM stream.mid
USING builtin.passthrough_stream
INTO dataframe.out;
```

## SQL 过滤能力

[有限数据聚合与时间窗口](docs/sql-workflow.md#有限数据聚合与时间窗口)支持在 DataFrame、SQLite、MySQL、PostgreSQL、ClickHouse 单表间复用
`WHERE`、`GROUP BY`、`COUNT/SUM/AVG/MIN/MAX` 和固定事件时间窗口。可先运行指引 E02 对照 CSV 和 SQLite 的结果。
[结构化 Kafka 流时间窗口](docs/kafka.md#结构化流时间窗口)复用这些指标定义，按分区事件时间水位封窗，正常停止时单独发布尾窗。

FlowSQL 的 statement 语法允许在 source 输出和每一级 operator 输出后分别写 `WHERE`。完整的类型化表达式、
Arrow residual 和精确下推当前用于单 block source（包括 `pcapfile`）以及提供输出 Schema 的 block transform
链路。有限聚合在分组前使用类型化过滤，普通投影、数据库原生 SQL 和 stream 路径遵守各自的过滤能力。

每个 `WHERE` 只绑定紧邻其前的数据生产阶段：`FROM` 是 stage 0，第一个 `USING` 是 stage 1，后续 `THEN`
依次递增。字段必须存在于该阶段的输出 Arrow Schema 中；在类型化过滤链路中，未知字段、类型不兼容、未知
函数和错误字面量会在规划或绑定阶段报错，而不会被忽略。

阶段化结构如下；其中尖括号内容是结构占位符，不是可直接执行的名称：

```sql
SELECT *
FROM <source>
WHERE <source 输出字段条件>
USING <operator-1> WITH <operator-1 参数>
WHERE <operator-1 输出字段条件>
THEN <operator-2>
WHERE <operator-2 输出字段条件>
INTO <destination>
```

单个阶段最多有一个 `WHERE`。多 source 查询的 source-stage 过滤对象不唯一，因此当前不支持
`FROM source1, source2 WHERE ...`；可以在合并 operator 输出后写 operator-stage `WHERE`。operator 的
`WITH` 参数和每一级 `WHERE` 都是可选的。operator-stage `WHERE` 当前只支持提供可绑定输出 Schema 的 block
transform operator；不要将它用于传统 `IOperator` 或终端 `IBlockStreamOperator` 路径。

### 阶段化类型过滤表达式

| 能力 | 语法示例 | 说明 |
|---|---|---|
| 逻辑组合 | `a AND b`、`a OR b`、`NOT a`、`(a OR b)` | 优先级为括号、`NOT`、谓词、`AND`、`OR` |
| 比较 | `size = 64`、`size != 0`、`score >= 0.8` | 支持 `=`、`!=`、`<`、`<=`、`>`、`>=` |
| 集合 | `port IN (80, 443)`、`status NOT IN ('done', 'failed')` | `IN` 列表只能包含同类型字面量且不能为空 |
| 范围 | `size BETWEEN 64 AND 1500`、`value NOT BETWEEN 0 AND 9` | `BETWEEN` 包含上下界 |
| NULL | `src_port IS NULL`、`src_port IS NOT NULL` | 不支持 `field = NULL` |
| 布尔字段 | `ports_valid`、`NOT ports_valid` | 字段本身必须是 boolean 类型 |
| 字面量 | `-1`、`3.14`、`1e6`、`'ready'`、`TRUE` | 字符串使用单引号，内部单引号写成 `''` |
| 类型化字面量 | `TIMESTAMP '2026-09-08T01:30:00Z'` | 需要当前阶段的领域 resolver 支持对应类型 |
| 领域函数 | `port(443)`、`tcp('192.0.2.1', 50000, '192.0.2.2', 443)` | 只允许当前阶段已经注册的 boolean 函数 |

`WHERE` 使用 SQL 三值逻辑，只保留结果为 `TRUE` 的行；`FALSE` 和 `NULL/UNKNOWN` 都会被丢弃。过滤保持
Schema、字段值和行的相对顺序不变。provider 可以精确下推部分谓词以减少读取或解码，其余谓词继续由通用
Arrow residual 执行，因此是否下推不会改变查询结果。

旧 DataFrame 直连路径目前支持单个字段与字面量的简单比较：

```sql
SELECT *
FROM dataframe.input
WHERE score >= 0.8
INTO dataframe.ready_items
```

该旧路径暂不等同于完整的阶段化类型过滤器。数据库 source 内的原生 SQL 按对应数据库 provider 的语法执行；
stream source 的过滤则受具体 stream channel 能力和共享 source 的 `WHERE` 签名约束。

当前阶段过滤不支持 `LIKE`、正则、算术、位运算、数组下标、子查询或比较链。常见错误写法包括：

```sql
WHERE protocol == HTTP          -- 应使用单个 =，字符串必须写成 'HTTP'
WHERE src_port = NULL           -- 应写成 src_port IS NULL
WHERE ipv4 & tcp                -- 不支持位运算或 BPF/tcpdump 简写
WHERE 0 < captured_len < 1500   -- 不支持比较链，应拆成两个条件并用 AND 连接
```

### pcapfile 离线包过滤

已经创建或上传的 `pcapfile.<name>` 通道可以在 source-stage `WHERE` 中按采集时间、包头元数据和 Layer 解码
结果过滤，并直接写入 DataFrame。常用 packet 字段如下：

| 字段 | 类型/含义 | 示例 |
|---|---|---|
| `timestamp_ns` | UTC epoch nanoseconds，`int64` | `timestamp_ns >= TIMESTAMP '2026-09-08T01:30:00Z'` |
| `captured_len`、`wire_len` | 捕获长度和线上长度，`uint32` | `captured_len BETWEEN 64 AND 1500` |
| `source_id`、`sequence` | capture 接口编号和该接口内原始包序号 | `source_id = 0 AND sequence >= 100` |
| `link_type` | capture LINKTYPE | `link_type = 1` |
| `transport_protocol` | IANA 传输层编号；TCP 为 6，UDP 为 17 | `transport_protocol = 6` |
| `src_port`、`dst_port` | 可空的传输层端口 | `ports_valid AND dst_port = 443` |
| `ports_valid` | 当前包是否具有有效传输层端口 | `ports_valid` |
| `raw_data` | 原始捕获字节 | `raw_data IS NOT NULL` |

只使用 packet 元数据的过滤示例：

```sql
SELECT *
FROM pcapfile.capture
WHERE captured_len BETWEEN 64 AND 1500
  AND source_id = 0
  AND sequence >= 100
INTO dataframe.packet_metadata_window
```

`timestamp_ns` 的文本时间使用 `TIMESTAMP` 类型化字面量。时间必须带 `Z` 或显式 `±HH:MM` offset；小数秒
支持 0～9 位并转换成 epoch ns。无时区本地时间、IANA zone name、leap second 或超过 9 位的小数会在任务
执行前失败。连续时间窗口推荐写成半开区间 `[start, end)`：

```sql
SELECT *
FROM pcapfile.rdp
WHERE timestamp_ns >= TIMESTAMP '2026-09-08T09:30:00.123456789+08:00'
  AND timestamp_ns <  TIMESTAMP '2026-09-08T10:00:00+08:00'
INTO dataframe.rdp_window
```

pcapfile 还提供以下方向中立的领域函数；函数名大小写不敏感：

| 函数 | 匹配语义 |
|---|---|
| `mac('00:11:22:33:44:55')` | source MAC 或 destination MAC 命中 |
| `ip('192.0.2.10')` | source IP 或 destination IP 命中，支持 IPv4/IPv6 |
| `port(3389)` | source port 或 destination port 命中，端口范围为 0～65535 |
| `tcp(ip1, port1, ip2, port2)` | IANA protocol 6，两个 endpoint 按双向四元组精确匹配 |
| `udp(ip1, port1, ip2, port2)` | IANA protocol 17，两个 endpoint 按双向四元组精确匹配 |

方向中立的地址和端口组合示例：

```sql
SELECT *
FROM pcapfile.capture
WHERE mac('00:11:22:33:44:55')
  AND ip('192.0.2.10')
  AND port(3389)
INTO dataframe.host_packets
```

带时间窗口的 TCP endpoint pair 示例：

```sql
SELECT *
FROM pcapfile.rdp
WHERE timestamp_ns >= TIMESTAMP '2026-09-08T09:30:00.123456789+08:00'
  AND timestamp_ns <  TIMESTAMP '2026-09-08T10:00:00+08:00'
  AND tcp('192.0.2.10', 52314, '198.51.100.20', 3389)
INTO dataframe.rdp
```

`tcp(A, a, B, b)` 与 `tcp(B, b, A, a)` 等价，但不会把端口交叉成 `A:b, B:a`；`udp(...)` 同理。两个
endpoint 必须使用相同 IP family。隧道报文使用最内层成功解码的 endpoint。

UDP endpoint pair 示例：

```sql
SELECT *
FROM pcapfile.dns
WHERE udp('192.0.2.53', 53, '198.51.100.25', 53000)
INTO dataframe.dns_pair
```

pcapfile 过滤只做链路层/网络层/传输层 Layer 解码，不执行应用协议识别；不支持 payload 内容、正则、BPF/
tcpdump 语法，也不代表 TCP stream、重组、会话或客户端/服务端方向分析。

## NetAdapter 实时网卡采集

`netadapter.<name>` 从同一观测域中的一张或多张 Ethernet 网卡持续采集。Web「通道管理 → Stream 通道 →
新增网卡采集通道」可创建具名 source，选择 `af_packet`、`pfring_classic` 或 `af_xdp_copy_skb`，
配置接口、混杂模式、截断长度和全通道缓冲预算。配置保存不打开设备，真实接口、驱动和权限在任务启动时检查。

默认原生部署与 Docker Scheduler 已加载 NetAdapter 及三个后端 provider；后端能否实际收包仍取决于
对应构建依赖、内核与权限。AF_PACKET 需要原始套接字权限，PF_RING Classic 需要匹配内核模块，
AF_XDP 当前使用 copy/generic-SKB。Docker 中填写 Scheduler 容器可见的网卡名。

先创建 `netadapter.edge_mirror` 和可写的 `sqlite.npm` 数据库通道，并激活 `npm.basic`，再以
`POST /api/tasks/batch/execute`、`mode='async'` 执行：

```sql
SELECT * FROM netadapter.edge_mirror
WHERE wire_len >= 64 AND (transport_protocol = 6 OR transport_protocol = 17)
USING npm.basic
WITH features='basic,session', output_interval_ns=15000000000
INTO sqlite.npm
```

源观测域、输入身份和安全时间进度由 reader 提供；积压或未知进度会延后周期关闭，不能以轮询超时
替代完整性证据。采集统计可查看逐输入吞吐、丢包、背压与可用性；未知计数为 NULL。
使用中的通道须先停止任务、释放 reader 和 owner 后才能修改或删除。

AF_PACKET、PF_RING Classic、AF_XDP copy/generic-SKB 已有隔离真实收包和持续 SQL 验收记录；
记录的负载、环境与限制见 [NetAdapter 使用与联验](docs/netadapter.md)。目标网卡的生产容量需在实际环境测量。
native zero-copy、DPDK 采集与 DPDK 跨进程接入属于[长远规划](tasks/product_backlog.md#长远规划)。

## Kafka 接入与发布

在 Web 的 Kafka 管理中先创建连接，再创建具名 `source`、`sink` 或 `both` 通道。
连接支持 PLAINTEXT、SSL、SASL_PLAINTEXT、SASL_SSL，以及 mTLS、PLAIN、SCRAM-SHA-256/512、
GSSAPI、OAUTHBEARER；配置保存、连接验证和数据读写授权分别判断。

| 通道能力 | 数据契约 | SQL 主链路 |
| --- | --- | --- |
| 结构化 source | UTF-8 JSON 对象、显式字段/类型/单位映射，保留 Topic、分区、位点等元数据 | `FROM kafka.metrics ... INTO dataframe.metric_samples` |
| 结果 sink | 带实体、Schema 版本、业务身份和可选 revision 的 JSON 信封 | `FROM dataframe.alert_results INTO kafka.alerts` |
| 原始包 source | `flowsql_packet`，保留原始包、采集身份与同次进度 | `FROM kafka.remote_packets USING npm.basic ... INTO mysql.npm` |
| 原始包 sink | 网卡采集批次与事实封装为 `flowsql_packet` | `SELECT * FROM netadapter.edge_capture INTO kafka.packet_upload` |

通道、Topic、消费组与目标数据库需按 [Kafka 使用说明](docs/kafka.md)准备。
所有 Kafka source 都是持续来源，使用异步 Batch 入口；有限 DataFrame 或数据库查询发布到结果 sink 可同步或异步执行。
例如，已配置字段 `value` 的 JSON source 可执行：

```json
{
  "sql_text": "SELECT * FROM kafka.metrics WHERE value > 0 INTO dataframe.metric_samples",
  "mode": "async"
}
```

原始包的发送和集中分析分别在采集端、接收端运行，不能按结构化 JSON 配置代替 packet 通道。
packet sink 首版只接受表中 `SELECT *` 直连主链路；接收配置的观测域、输入身份与限额须匹配发送端 binding。
NPM 全部实体或 Baseliner 双出口结果先保存到数据库/DataFrame，再用独立 SQL 发布到结果 sink。

`after_success` 仅在当前批次处理及当次输出投递成功后提交位点，释放批次或取消不提交。
位点确认与后续算子 Flush、最终结果落盘分别完成，不能据此推断整个任务的输出已持久化。
结果发布区分 `confirmed`、`not_sent`、`unknown`，以实际 Broker 确认计数。
重放可能重复，同组重启建立新的分析 run 和空会话状态；不提供跨 Kafka、算子状态和外部存储的 Exactly-once。
配置、手动 Docker 环境、认证、重放与故障解释见 [Kafka 完整说明](docs/kafka.md)。

## npm.basic 网络会话与协议分析

`npm.basic` 消费固定 Packet RecordBatch，对端点完整的 TCP/UDP 进行双向会话归属、基础计数和有限 payload
采样识别；Basic 默认每 30 秒输出会话的双向包数/字节增量及累计总量，支持离线 PCAP 与持续采集共用统计语义。
可同时启用 Basic 基础结果与 Session 性能结果，复用一次解码、会话化和协议识别。
Session 提供当前捕获点可观察的速率、TCP RTT/重传等指标，以状态和 nullable 值表达证据不足；结果不保留
`raw_data`。任务内部已提供按主标签准入的共享有界 TCP 字节流，供 DNS 等协议模块复用；生产目录支持
Basic、Session、DNS、HTTP/1、TLS、ICMP 结果模块。不能区分隧道上下文的封装流量会明确报错。
完整配置、统计与协议解析边界见 [NPM 使用说明](docs/npm.md)，固定负载比较见其[性能说明](docs/npm.md#性能说明)。

需要按 observation domain、MAC、VLAN、IP/CIDR、传输协议和端口为双向会话绑定唯一主标签时，参见
[Flow Labeling 构建、部署、规则配置与容量指引](docs/flow-labeling.md)。该文档说明 DPDK 依赖、CMake 三态、
Scheduler EAL option、Config Channel 精确快照、`labeling_memory_mib` 连续任务预算及可复核 benchmark。

运行前需要在 Scheduler **同一进程**加载 NPI、所用输入通道插件和已激活的 `npm.basic` 算子。
原生部署配置已包含 NPI、pcapfile、NetAdapter、Kafka 与 BinAddonHost；通过 Web「算子管理 → C++ 插件」上传并激活构建产物
`build/output/libflowsql_npm_basic.so`。更新算子后也需使运行中的插件使用新版本。
NPI 的 JSON option 必须包含指向可读协议词典的 `ldfile`，例如原生运行目录中的
`{"ldfile":"./config/protocols.yml"}`，Docker 中为 `/opt/flowsql/config/protocols.yml`。

对已经创建或上传的离线通道执行，默认生成 Basic 的 30 秒周期记录，并在正常 EOF 输出会话终态。
执行结束后，DataFrame 保存本次运行的全部周期记录：

```sql
SELECT *
FROM pcapfile.capture
USING npm.basic
WITH observing='basic_ipv4'
INTO dataframe.basic_metrics
```

### 模块选择与前台结果

| 参数 | 默认值 | 含义 |
| --- | --- | --- |
| `features` | `'basic'` | 启用的结果模块，当前支持 `basic`、`session`、`dns`、`http1`、`tls`、`icmp`；DNS/HTTP/1/TLS 需同时启用能力项 `labeling`。 |
| `observing` | 无 | 普通输出必须显式指定已启用模块的具体族实体；托管省略时仅入库，前台零列零行。 |
| `input_namespace` | `FROM` 通道名 | 本次输入的逻辑来源名称，可用非空值覆盖。 |
| `source_domains` | `'all'` | 采集来源到观测域的映射，语法见下文。 |
| `parameters` | 各配置项默认值 | JSON 字符串；`schema_version=1`，`core` 放共享配置，模块名放私有配置。 |

例如同时计算 Basic、Session，并将 Session 结果写入 DataFrame：

```sql
SELECT *
FROM pcapfile.http
USING npm.basic
WITH features='basic,session',
     observing='session_ipv4'
INTO dataframe.session_metrics
```

`features='session'` 时也必须指定 `observing='session_ipv4'`；`observing` 不会隐式启用模块。
普通 DataFrame 只接收所选实体；需要留存所有已启用实体时，使用下文的数据库托管目标。
共享参数使用 `parameters.core`，例如 `parameters='{"schema_version":1,"core":{"max_active_sessions":100000}}'`。
使用 `parameters` 时，不能同时提供旧的顶层调优参数（如 `run_mode`、`max_active_sessions`），
但 `features`、`observing`、`input_namespace`、`source_domains` 可照常使用。

### Basic 周期统计

`periodic_snapshot` 是 `result_mode` 的取值。周期配置可直接写在顶层 `WITH`，或放入
`parameters.core`；两种配置形式不能混用共享调优参数。

| 参数 | 默认行为 | 含义 |
| --- | --- | --- |
| `result_mode` | `'periodic_snapshot'` | 输出周期增量与截至该周期的会话累计值；显式 `'final'` 只导出会话终态。 |
| `output_interval_ns` | `30000000000`（30 秒） | 周期宽度，单位纳秒，范围为 10 ms～1 h；任务打开时冻结。 |
| `run_mode` | 按来源能力选择 | 有限非采集源使用 `'offline'`，持续采集源使用 `'realtime'`；显式配置与来源能力冲突时失败。 |

例如，按 15 秒统计离线流量；30 秒、60 秒分别使用 `30000000000`、`60000000000`：

```sql
SELECT *
FROM pcapfile.capture
USING npm.basic
WITH observing='basic_ipv4', result_mode='periodic_snapshot',
     output_interval_ns=15000000000
INTO dataframe.flow_timeline
```

相同配置也可写成 JSON，便于与模块私有参数一起提供：

```sql
SELECT *
FROM pcapfile.capture
USING npm.basic
WITH observing='basic_ipv4', parameters='{"schema_version":1,"core":{"result_mode":"periodic_snapshot","output_interval_ns":15000000000}}'
INTO dataframe.flow_timeline
```

周期按报文的 Unix epoch 纳秒采集时间划分，为 UTC epoch 对齐的非重叠区间 `[k * P, (k + 1) * P)`；
恰好落在右边界的包进入下一周期。PCAP 的 fast/timestamp 回放速度和批次大小不改变周期归属，
无需按墙钟慢速回放。安全时间水位确认跨过右边界后才封闭周期；实时源积压、未知进度或下游背压可能延后交付。
普通 Poll timeout 或定时器唤醒不会单独证明周期完整。落入已封闭周期的迟到包会使任务失败，
诊断包含来源、报文时间和封闭边界，已交付结果不会被回写。

同一会话跨周期保持 `session_id`、方向、识别与模块状态，每条输出递增 `revision`。
会话从首包所在周期到结束前的已确认完整周期均有记录，无包周期的增量为 0；空输入不产生会话行。
周期结束不会结束会话，也不会重置 Session 性能跟踪或 DNS/HTTP/1/TLS/ICMP 的事务生命周期。

| Basic 字段 | 统计含义 |
| --- | --- |
| `period_start_ns`、`period_end_ns` | 该记录所属周期的名义左右边界；按此范围解释统计时间。 |
| `period_complete` | 是否已确认覆盖到周期右边界；提前结束的尾部周期为 `false`。 |
| `interval_packets_ab`、`interval_packets_ba` | 本条新交付的双向包数增量。 |
| `interval_wire_bytes_ab`、`interval_wire_bytes_ba`、`interval_wire_bytes_total` | 本条新交付的双向字节增量及合计；合计等于两个方向之和，可跨非重叠周期相加。 |
| `packets_ab`、`packets_ba`、`wire_bytes_ab`、`wire_bytes_ba`、`wire_bytes_total` | 截至本条统计边界的会话累计值；总字节数等于两个方向之和，不能跨 revision 求和。 |
| `observed_at` | 结果实际生成时刻，不能代替周期边界。 |
| `is_final`、`end_reason` | 会话是否终结及终结原因；与周期是否完整分别判断。 |

字节数使用报文的 `wire_len`，单位 byte；捕获截断不会改用 `captured_len`，重传报文仍计入捕获点观察到的流量。
正常关闭、idle timeout、tuple reuse 或 EOF/Stop 会排空剩余周期并输出一次终态。尾部不足一个周期时保留
名义 `period_end_ns`，以 `period_complete=false` 标记；没有未交付增量时仍输出零增量终态标记，
可沿用上一周期范围。对同一运行/会话，全部 interval 计数之和等于最终累计值。

需要仅导出整会话终态时，显式选择 `final`：

```sql
SELECT *
FROM pcapfile.capture
USING npm.basic
WITH observing='basic_ipv4', result_mode='final'
INTO dataframe.flow_final
```

此时 Basic 仍使用相同 Schema，八个周期字段均为 NULL，`wire_bytes_total` 等累计字段有效。
完整时间与统计契约见 [NPM TCP/UDP 会话周期统计](tasks/archive/feat-npm-basic-periodic-stats.md)。

### DNS 事务分析

DNS 是显式启用的独立实体 `dns_transaction`，支持 UDP datagram 和共享 TCP 字节流。先按
[Flow Labeling 指引](docs/flow-labeling.md)部署可用的 provider 和 `FlowLabelingSet`，使目标 DNS 会话的
主标签命中配置的 `primary_label_ids`；下面的 `config.dns-labels@7` 与标签 `1001` 是示例，必须替换为
当前环境中存在的精确快照引用和标签 ID。缺少 labeling、标签无效或省略 `parameters.dns` 时任务打开失败。

```sql
SELECT *
FROM pcapfile.capture
USING npm.basic
WITH features='dns,labeling',
     observing='dns_transaction_ipv4',
     parameters='{"schema_version":1,"core":{"labeling":"config.dns-labels@7"},"dns":{"primary_label_ids":[1001],"response_timeout_ns":5000000000}}'
INTO dataframe.dns_transactions
```

`observing='dns_transaction_ipv4'` 只选择普通 DataFrame 的前台结果；同时启用 `basic`、`session` 时，
它们仍被计算并送往已配置的托管消费者。`response_timeout_ns` 只按捕获水位判断“截至水位未见响应”，
不代表网络超时；默认 5 秒。`max_pending_per_session` 默认 256，达到上限会使任务失败。
结果的 `outcome` 可为 `matched`、`truncated_response`、`query_only`、`response_only` 或
`unsupported_message`；结合 nullable 的时间、RCODE、TC 与 `incomplete_reason` 解释捕获点可见事实。
DNS Schema 固定为 v1，与 Basic/Session 的标签 Schema 版本独立。未启用 DNS 时，原有 SQL 无需修改。

需要留存全部已启用实体时，将上例目标改为可写数据库通道，例如 `INTO sqlite.local`。完成响应中的
`run_id` 和 `entities[]` 给出 DNS 的三个关系名；可用下列查询读取本次运行的最终事务：

```sql
SELECT *
FROM sqlite.local.npm_dns_transaction_ipv4_final
WHERE __npm_run_id='替换为本次响应中的run_id'
INTO dataframe.dns_final
```

同一实体还有 `npm_dns_transaction_ipv4_history` 和 `npm_dns_transaction_ipv4_latest`。每次运行的
`__npm_run_id` 相互隔离；查询时按本次响应的关系名和运行 ID 过滤。

### HTTP/1 事务分析

HTTP/1 仅处理明文 TCP 流。先按 [Flow Labeling 指引](docs/flow-labeling.md)提供可用的 provider 和精确配置快照，
确保目标会话的主标签命中 `primary_label_ids`。下面的快照引用和标签 ID 是示例，需替换为当前环境中的值。
离线捕获应包含 TCP SYN，使共享流能从消息首字节对齐；中途开始的流不会扫描正文寻找 HTTP 起始行。

```sql
SELECT *
FROM pcapfile.capture
USING npm.basic
WITH features='http1,labeling',
     observing='http1_transaction_ipv4',
     parameters='{"schema_version":1,"core":{"labeling":"config.http-labels@7"},"http1":{"primary_label_ids":[1001],"response_timeout_ns":5000000000}}'
INTO dataframe.http1_transactions
```

`observing` 只决定前台 DataFrame 的实体。若要托管全部已启用实体，将目标改为单个可写数据库通道，
例如 `INTO sqlite.local`，从完成响应取得本次 `run_id`，再查询：

```sql
SELECT *
FROM sqlite.local.npm_http1_transaction_ipv4_final
WHERE __npm_run_id='替换为本次响应中的run_id'
INTO dataframe.http1_final
```

Schema 固定为 v1；同一实体还有 `npm_http1_transaction_ipv4_history` 和
`npm_http1_transaction_ipv4_latest`，三个关系均按 `__npm_run_id` 隔离。
`matched` 仅表示请求头和最终响应头均被完整观察，不表示响应正文完整；`latency_ns` 是两个头部完成捕获时间之差，
时间缺失或倒序时为 null。`request_only` 与 `response_only` 的 `incomplete_reason` 描述捕获视图中的缺口、
定界、期限或未配对事实，不能据此推断服务端故障。默认响应期限为 5 秒，仅随合法捕获水位推进；
`max_pending_per_session` 默认 128，`max_header_bytes` 默认 65536，达到 pending 或任务预算限额会使任务失败。
HTTP/2、HTTP/3、HTTPS、CONNECT 隧道及 WebSocket 帧不在此实体的分析范围内。

### ICMP 控制消息分析

ICMP/ICMPv6 使用独立 control packet 路径，无须启用 `labeling` 或共享 TCP 流。
回显仅关联捕获点可见的完整请求与反向应答；差错消息独立成行，引用五元组只能
在同一观测域内提供当前活动 TCP/UDP 会话候选，不能证明原包归属。示例：

```sql
SELECT *
FROM pcapfile.capture
USING npm.basic
WITH features='icmp',
     observing='icmp_event_ipv4',
     parameters='{"schema_version":1,"icmp":{"echo_timeout_ns":5000000000,"max_pending_echo":4096}}'
INTO dataframe.icmp_events
```

`icmp_event_ipv4/icmp_event_ipv6` 是固定 Schema v1 的终态事件；`outcome` 区分
`echo_matched`、`echo_request_only`、`echo_reply_only` 和 `icmp_error`。
`latency_ns` 只计算可见请求与应答的非负时间差；未见应答只表示观测期限或 EOF
之前未捕获到匹配包，不说明网络确实超时。引用不足时 `quote_status` 标记可见范围，
`active_quoted_session_id` 为空。托管结果沿用一个数据库目标，提供
`npm_icmp_event_ipv4_history`、`npm_icmp_event_ipv4_latest` 和
`npm_icmp_event_ipv4_final`，按 `__npm_run_id` 查询。

### TLS 握手分析

TLS 仅分析 TCP 初始握手中捕获点可见的明文事实。离线捕获需包含 TCP SYN，且首条 TLS record 从方向偏移 0
开始；中途流、STARTTLS 和代理隧道内 TLS 不会被扫描重同步。先按 [Flow Labeling 指引](docs/flow-labeling.md)
提供可用 provider，并让目标会话的主标签命中 `primary_label_ids`。下面的精确快照引用和标签 ID 仅是示例，
需要替换为当前环境实际存在的值。

```sql
SELECT *
FROM pcapfile.capture
USING npm.basic
WITH features='tls,labeling',
     observing='tls_handshake_ipv4',
     parameters='{"schema_version":1,"core":{"labeling":"config.tls-labels@7"},"tls":{"primary_label_ids":[1001],"handshake_timeout_ns":5000000000}}'
INTO dataframe.tls_handshakes
```

`observing` 仅选择前台 DataFrame；要留存所有已启用实体，使用一个数据库目标，例如把上例的目标改为
`INTO sqlite.local`，从任务完成响应取得 `run_id`，再查询本次运行的最终事件：

```sql
SELECT *
FROM sqlite.local.npm_tls_handshake_ipv4_final
WHERE __npm_run_id='替换为本次响应中的run_id'
INTO dataframe.tls_final
```

`tls_handshake_ipv4` 固定为 Schema v1；另有 `npm_tls_handshake_ipv4_history` 和
`npm_tls_handshake_ipv4_latest`，三个关系都按 `__npm_run_id` 隔离。每个候选最多一条终态事件；
`server_hello_observed` 仅表示最终 ServerHello 可见，不表示 Finished、证书验证或连接成功。
`fatal_alert_observed` 只在明文窗口实际看到 fatal alert 时产生；其余 `incomplete` 和
`incomplete_reason` 描述缺口、期限、终结或定界等捕获视图事实。TLS 1.3 的 ALPN 选择位于加密部分，
因此 `selected_alpn` 为 null；`server_hello_latency_ns` 只在两条完整 Hello 的字节捕获时间可比较时填写。
默认握手期限为 5 秒，仅随合法捕获水位推进；`max_hello_bytes` 默认 65536，协议上限产生
`hello_limit_exceeded` 不完整原因，任务预算不足则使任务失败。未启用 `tls` 的旧 SQL 不会启动该模块。

`input_namespace` 和 `source_domains` 均为选填。SQL 省略 `input_namespace` 时默认使用 `FROM` 的通道名，
例如 `pcapfile.capture`；显式指定非空值可覆盖默认名称。不同 namespace 或观测域的相同五元组不会合并。

### source_domains：采集来源到观测域的映射语法

观测域表示一组可以一起统计会话的采集来源。`source_id` 是输入报文的采集来源编号，
`observation_domain_id` 是用户指定的观测域编号；同一 namespace 下，来源映射到同一观测域时，
相同双向五元组可以归入同一个会话。普通 PCAP 的 `source_id` 为 `0`；PCAPNG 的接口描述块按文件读取顺序
获得从 `0` 开始的来源编号，跨 section 继续递增，因此应使用报文的实际 `source_id`。

配置写在 SQL 的 `WITH` 子句中，完整值用单引号括起来：

```text
source_domains='all'
source_domains='source_id:observation_domain_id[;source_id:observation_domain_id...]'
```

第二行是语法模板，方括号表示可重复的映射项，不属于实际配置值。冒号左边为来源编号，右边为观测域编号。

| 配置值 | 含义 |
| --- | --- |
| 省略，或 `'all'` | 接受所有来源，默认 `observation_domain_id=source_id`；不同来源分别统计。 |
| `'0:1'` | 来源 0 归入观测域 1。 |
| `'0:7;1:7;2:8'` | 来源 0、1 归入观测域 7，来源 2 归入观测域 8。 |

- 多条映射用**分号 `;`**分隔；不同 `WITH` 参数用**逗号 `,`**分隔。字符串内的分号不会结束 SQL。
- 编号仅接受非负十进制整数：来源编号范围为 `0..4294967295`，观测域编号范围为
  `0..18446744073709551615`。映射值内不加空格、正负号或末尾分号；`all` 使用小写。
- 同一个来源编号只能出现一次；多个来源可以使用同一个观测域编号。
- 显式映射必须覆盖实际输入的所有来源；遇到未映射来源会报错。需要筛选来源时使用 source-stage
  `WHERE source_id ...`。
- 确认多个来源属于同一观测范围、应共享会话统计时，才将它们映射到同一个观测域。

例如，显式指定观测域并保存 Basic、Session 结果：

```sql
SELECT *
FROM pcapfile.http
USING npm.basic
WITH source_domains='0:7;1:7;2:8',
     features='basic,session',
     observing='session_ipv4'
INTO mysql.flowsql-mysql
```

### 结果、过滤与运行边界

PCAP 默认使用 `run_mode='offline'`；两类来源均默认使用 `result_mode='periodic_snapshot'`。
共享配置和模块配置见 [NPM 配置说明](docs/npm.md#共享与模块参数)，当前默认值与 Basic
数据形状见上述周期统计说明及其[契约](tasks/archive/feat-npm-basic-periodic-stats.md)。

| 结果实体 | Schema | 标签对数据形状的影响 |
| --- | --- | --- |
| `basic_ipv4` / `basic_ipv6` | 固定 Schema v1，含会话身份、周期增量、累计总量、协议识别与终结信息 | 固定包含 nullable `primary_label_id`；标签开关不改变 Schema |
| `session_ipv4` / `session_ipv6` | 固定 Schema v1，含会话身份、速率与 TCP/UDP 性能指标 | 固定包含 nullable `primary_label_id`；标签开关不改变 Schema |
| `dns_transaction_ipv4` / `dns_transaction_ipv6` | 固定 Schema v1，含查询、响应、时长与不完整原因 | 准入标签不新增结果列 |
| `http1_transaction_ipv4` / `http1_transaction_ipv6` | 固定 Schema v1，含请求/响应头与配对结果 | 准入标签不新增结果列 |
| `tls_handshake_ipv4` / `tls_handshake_ipv6` | 固定 Schema v1，含初始握手可见事实 | 准入标签不新增结果列 |
| `icmp_event_ipv4` / `icmp_event_ipv6` | 固定 Schema v1，含回显关联与差错消息 | 无须启用 labeling |

Basic/Session 包含 `session_id`、`observation_domain_id`、`revision`、`observed_at`、`is_final` 等字段。
Basic/Session 的 `flowsql.schema_version` 恒为 1；`primary_label_id` 未启用 labeling 时为 NULL，启用但未命中时为 0，
命中时为对应非零标签 ID。所有实体的地址族由实体名及 Schema 元数据表达，IPv4 地址为 UInt32，IPv6 地址为 16 字节固定二进制。
时间戳使用 Unix epoch 纳秒，持续时间与 RTT 等时长使用纳秒。最终行不再是 `pending`；
`unknown` 的协议 ID/名称为空。
`session_id` 在任务内唯一，托管结果使用 `__npm_run_id` 区分运行。Basic 的 interval 列可按周期相加，
累计列与 Session 累计性能指标不能跨 revision 直接求和。
性能指标的解释与边界见 [Session 会话性能指标](docs/npm.md#session-会话性能指标)。

离线正常 EOF 立即结束剩余会话并排空结果，不等待 idle timeout。最终 `end_reason` 明确区分 `closed`、
`idle_timeout`、`tuple_reuse` 和 `eof`；`eof` 不代表 TCP 正常关闭。取消、读取或消费者错误只异常清理，不输出伪装
完整的正常 EOF 结果。普通 DataFrame 输出可在 `USING npm.basic ... WITH ...` 后使用结果阶段过滤，
例如 `WHERE protocol = 'HTTP'`；放在 `USING` 前的 source-stage 过滤会改变所有模块的输入与统计。

### 多实体结果存储与查询

`npm.basic` 已支持 SQLite、MySQL、PostgreSQL、ClickHouse 的托管多实体结果存储。先创建可写的数据库通道，
再使用两段式目标 `<数据库类型>.<通道名>`。例如 `mysql.flowsql-mysql` 中，`flowsql-mysql` 是 FlowSQL
通道名，数据库连接和库名由该通道配置决定：

```sql
SELECT *
FROM pcapfile.http
USING npm.basic
WITH features='basic,session',
     observing='session_ipv4'
INTO mysql.flowsql-mysql
```

这条 SQL 会持久化 **Basic 和 Session 全部结果**，`observing` 不缩小持久化范围。每次执行创建独立 `run_id`；
完成响应的 `result` 包含 `run_id`、`run_status`、`metadata_status`、`rows_written` 和 `entities[]`，
各实体给出 Schema 版本以及 `history_relation`、`latest_relation`、`final_relation`。

每个分析模块同时启用 IPv4/IPv6 两个实体：`basic_ipv4/basic_ipv6`、`session_ipv4/session_ipv6`、
`dns_transaction_ipv4/dns_transaction_ipv6`、`http1_transaction_ipv4/http1_transaction_ipv6`、
`tls_handshake_ipv4/tls_handshake_ipv6` 和 `icmp_event_ipv4/icmp_event_ipv6`。
普通输出必须显式设置具体族 `observing`；托管入库可省略，此时前台为零列零行且不接受结果级 WHERE/投影。
选择 `observing`、结果级 WHERE 或投影仅影响前台，全部启用实体的两族结果均入库。
IPv4 地址以 UInt32 保存（`1.2.3.4 = 0x01020304`），IPv6 保存原始网络序 FixedSizeBinary(16)；
Web 查询与目录预览在展示时转为标准地址文本。每个族独立物理分表，标签开关不改变 Schema。
不提供旧混合实体表名或兼容视图；数据库初始化请使用新的命名空间。

每个实体/Schema 版本提供三种只读关系：

| 关系名 | 查询内容 |
| --- | --- |
| `npm_<entity>_history` | 可见运行中的全部 revision |
| `npm_<entity>_latest` | 每个运行、每个实体实例的最大 revision |
| `npm_<entity>_final` | `is_final=true` 的终态结果 |

IPv4 Basic 的关系名固定为 `npm_basic_ipv4_history`、`npm_basic_ipv4_latest` 和 `npm_basic_ipv4_final`，
IPv6 对应 `npm_basic_ipv6_history`、`npm_basic_ipv6_latest` 和 `npm_basic_ipv6_final`。
不随标签开关变化。查看每个周期的时序应读取 history，例如：

```sql
SELECT *
FROM mysql.flowsql-mysql.npm_basic_ipv4_history
WHERE __npm_run_id='替换为本次响应中的run_id'
INTO dataframe.basic_timeline
```

按 `session_id`、`period_start_ns` 和 `revision` 解释这些记录。history 保留全部周期行和终态标记；
latest 只保留每个会话最大 revision 的累计状态；final 只保留会话终态，其 interval 列是最后未交付的
部分或零，整会话总量应读取累计列。查看流量趋势时不能只读取 latest 或 final。

例如，用本次响应中的 `run_id` 读取无标签 Session 的最新结果：

```sql
SELECT *
FROM mysql.flowsql-mysql.npm_session_ipv4_latest
WHERE __npm_run_id='替换为本次响应中的run_id'
INTO dataframe.session_latest
```

- 使用响应返回的关系名；当前所有分族实体固定使用 Schema v1，启用标签也不改变版本或表名。`latest` 按每个运行分别取最新 revision，
  因此需要用 `__npm_run_id` 选择本次运行。
- 三种关系都包含 `__npm_run_id`、`__npm_task_id`、`__npm_run_status`。失败前已提交的数据可能保留为
  `incomplete`，可据此排查；`metadata_status='unknown'` 表示运行状态落库结果无法确认。
- 托管写入使用单个 `npm.basic`。可以使用 source-stage `WHERE`；显式指定具体族 `observing` 时，
  结果投影与 operator-stage `WHERE` 只处理前台，全部启用实体仍持久化。省略 observing 时要求 `SELECT *` 且无结果级 WHERE。
- 每条分析 SQL 只有一个目标；需要 DataFrame 时使用上述查询另行物化。三段式目标
  `INTO mysql.flowsql-mysql.some_table` 是普通单表目标，当前 NPM 托管路径不接受它。

### 结果保留期

省略保留策略时结果不会自动过期。托管目标可设置 `parameters.core.result.retention_days`，取值为整数
`1..3650`，仅对本次运行生效；例如保留 30 天：

```sql
SELECT *
FROM pcapfile.http
USING npm.basic
WITH features='basic,session',
     observing='session_ipv4',
     parameters='{"schema_version":1,"core":{"result":{"retention_days":30}}}'
INTO mysql.flowsql-mysql
```

保留期从 run 创建时计算。到期的终态运行从公开查询关系中消失，物理数据由后续托管任务打开时分批清理；
没有新任务时，物理回收可以延后。`writing` 运行不自动删除。非托管 DataFrame 目标不接受保留期配置。
详细用法见 [NPM 结果保存与查询](docs/npm.md#保存所有实体并查询)。

### 生产实时边界

采集 reader 契约、框架时间驱动、NetAdapter 三类后端与 `npm.basic` 的生产实时接线已经交付，
也支持通过 Kafka packet source 汇聚远端探针原始包。离线、真实网卡与远端来源共用周期统计和安全进度规则；
网卡联验范围见 [NetAdapter 说明](docs/netadapter.md#t5完成证据与已验证运行范围)，
Kafka 的进度、重放与新 run 边界见 [packet source 说明](docs/kafka.md#进度失败和重启)。

持续采集任务使用已有异步 Batch 入口（`POST /api/tasks/batch/execute`，`mode='async'`）和单个
两段式托管数据库目标，例如 `INTO sqlite.npm`；数据库通道需预先创建。无 INTO 或 DataFrame 目标会在
启动前被拒绝。运行期间，使用提交响应的 `runtime_task_id` 查询 Scheduler 的
`POST /scheduler/batch/status`，可从 `managed_result` 取得 `run_id` 和结果关系名，再查询已写入的 history。
普通同步查询不会持续推送周期结果。正常 Stop 排空最后批次与终态，Cancel 只保留已交付前缀并异常回收。
任务页“取消”和 `POST /api/tasks/cancel` 对活动异步 Batch 请求正常 Stop；需要立即 Cancel 时，调用
`POST /scheduler/batch/stop`，传入 `runtime_task_id` 与 `mode='cancel'`。
Web 识别连续采集源时自动选择异步；API 显式指定 `mode='sync'` 时在任务创建前返回
`ASYNC_EXECUTION_REQUIRED`。这里的连续 packet 来源使用 Batch 执行入口，与下文 `IStreamChannel` 的 Stream API 分别调度。

### 基础引擎性能基线

```bash
cmake -B build src
cmake --build build --target benchmark_npm_basic -j$(nproc)
build/output/benchmark_npm_basic          # 默认 512 行 × 100 次
build/output/benchmark_npm_basic 1024 100 # 可指定批大小与次数
```

基准动态加载真实 NPI/Basic 插件，先通过现有 source-stage Layer decoder 构造已解码的完整
Ethernet/IPv4/TCP RST 批次并重复消费，每包生成一个 `closed` 最终会话。
计时包含 `ProcessBlock`、结果正确性检查和输出 owner 释放，不包含输入编码、插件加载、Open、预热和 EOF。
空 payload 不调用协议识别，source-stage Layer 解码也在计时外，因此该数值只是借用已缓存层路径、会话
创建终结和 Arrow 输出基线，不代表 Layer 解码、应用识别、长期活动会话、PCAP 文件 I/O、Scheduler 或
DataFrame 落盘吞吐。程序在插件日志后输出固定列 CSV：

```text
packets,batch_rows,iterations,wall_ms,packets_per_second,output_rows
```

行数、session ID、最终 revision/结束语义或 Schema 校验失败时返回非零；机器相关吞吐不设硬阈值，也不加入
CTest。比较结果时应保持相同机器、编译配置和输入规模。

## explore.baseliner 基线分析

`explore.baseliner` 读取已落库的 NPM 数据、普通业务表或已注册的 DataFrame，按时间桶计算实际值、
预期值、上下界与偏离结果，并按配置生成未来预测。Value（数值）、Ratio（比例）和 Relation（关系分布）
可在同一任务配置中组合；算法由 Baseline 插件提供，算子负责输入聚合、调度接线和结果输出。

### 运行准备与输入输出

完成构建后，在执行任务的 Scheduler **同一进程**插件列表中加载 `libflowsql_baseline.so`。
通过 Web「算子管理 → C++ 插件」上传并激活 `build/output/libflowsql_baseliner.so`，随后按
`USING explore.baseliner` 调用。数据库通道应预先配置；CSV 需先按既有导入流程注册为 DataFrame。

| SQL 位置 | 用途 | 示例 |
| --- | --- | --- |
| `FROM` | 指定数据库、数据库表或 DataFrame 来源 | `mysql.npm`、`mysql.npm.samples`、`dataframe.samples` |
| `WITH parameters` / `WITH config` | 二选一，使用 JSON 原文或配置通道的精确版本 | `parameters='<JSON>'`、`config='config.link_baseline@1'` |
| `WITH model_output` | 可选，指定最终模型参数的输出位置 | `mysql.analysis.final_models`、`dataframe.final_models` |
| `INTO` | 指定评估和预测结果的输出位置 | `mysql.analysis.predictions`、`dataframe.predictions`；两段 `mysql.baseline` 使用托管模式 |

数据库来源支持 SQLite、MySQL、PostgreSQL、ClickHouse；数据库结果与模型目标支持 SQLite、MySQL、PostgreSQL。
指定结果表或 DataFrame、导出最终模型参数均用于有限 `snapshot` 分析。两段数据库托管出口支持
多 dataset、持续 `poll` 及模型/checkpoint/消费位置联合恢复；指定表和 DataFrame 出口不自动提供联合恢复。

### 单表与 DataFrame 示例

以下配置按 `link` 汇总每个 60 秒桶的 `bytes`，并生成未来两个桶的预测。来源需具有
`bucket`（int64 桶编号）、`link`（utf8）和 `bytes`（float64）字段；`begin_bucket` 包含边界、
`end_bucket` 不包含边界。实际使用时按来源字段、桶宽和分析范围调整配置。

```json
{
  "task_key": "samples-baseline",
  "clock": {"bucket_seconds": 60, "timezone": "UTC"},
  "calendar": {"calendar_id": "cn-holiday", "calendar_version": "2026.1"},
  "forecast": {"horizon_buckets": 2},
  "dataset": {
    "fields": {"bucket": "int64", "link": "utf8", "bytes": "float64"},
    "scope": {"begin_bucket": 0, "end_bucket": 120, "consistency": "consistent_snapshot"},
    "series_keys": ["link"],
    "deduplicate": {"keys": ["bucket", "link"], "on_duplicate": "require_equal"},
    "bucket": {"column": "bucket", "unit": "bucket_id"},
    "metrics": [{"id": "bytes", "kind": "value", "column": "bytes", "aggregate": "sum",
                 "feature_type": "value_basic", "profile": "default"}]
  }
}
```

将 SQL 中的 JSON 占位符替换为上面的 JSON 原文；内容中的单引号按 SQL 规则写成 `''`。
数据库单表分析使用上述配置：

```sql
SELECT * FROM mysql.npm.samples
USING explore.baseliner WITH parameters='<上述 JSON 原文>',
     model_output='mysql.analysis.final_models'
INTO mysql.analysis.predictions
```

CSV 注册为 `dataframe.samples` 后，删除配置中的 `dataset.scope`，分析整个 DataFrame 快照：

```sql
SELECT * FROM dataframe.samples
USING explore.baseliner WITH parameters='<删除 dataset.scope 后的 JSON 原文>',
     model_output='dataframe.final_models'
INTO dataframe.predictions
```

`INTO` 接收当前桶评估和未来预测；`model_output` 接收任务结束时的最终模型参数，可以省略。
当前桶先用学习前模型评估，再按策略更新；冷启动时保留 `observed`，`expected`、`lower`、`upper` 为 NULL。
未来预测没有实际值，保留预测发布时间和模型依据。最终模型参数不代表所有历史评估所使用的模型。
来源保持原始内容，结果与模型写入独立目标；目标不能覆盖来源，模型和结果也不能使用同一目标。

结果按有界批次编码和输出，缓冲受 `read_policy.max_pending_bytes` 约束；有限 DataFrame 结果在正常完成后登记。
响应的 `result.results_output` 与可选 `result.model_output` 分别报告出口状态和确认写入行数；
跨数据库或不同 DataFrame 的两个出口可能有不同提交结果，任务失败时仍需分别检查。
具体状态、恢复边界和批量输出测量见 [Baseliner 使用说明](docs/baseliner.md#发布结果与检查出口状态)及其[性能说明](docs/baseliner.md#性能说明)。

### 已落库 NPM 与持续分析

先用 `npm.basic` 将数据写入数据库，再通过完整配置指定结果表、字段映射、run 范围和指标。
将配置发布为 `baseliner.task.v1` 资源后，使用精确版本引用：

```sql
SELECT * FROM mysql.npm
USING explore.baseliner WITH config='config.link_baseline@1'
INTO mysql.baseline
```

有限数据使用 `snapshot`；持续分析使用配置中的 `mode="poll"`，通过异步 Batch 入口提交
（`POST /api/tasks/batch/execute`，`mode='async'`）。poll 来源必须提供真实的 epoch、已提交位置、
不可变前缀与桶关闭证据；普通业务表或有限 PCAP 落库不会自动满足这些条件。
NPM 按 `interval_*` 增量字段建模，基线桶宽必须是 NPM 统计周期的正整数倍。

### 数据库输入表的索引建议

对大表或持续 `poll` 分析，建议在投入使用前为输入表准备能支持时间范围过滤和分页读取的索引，
并用数据库的 `EXPLAIN` 检查实际执行计划。Baseliner 不修改输入表，也不会替用户创建输入索引；
没有合适索引时，每次分页或关闭桶后的读取都可能重复扫描、排序大量历史数据，导致延迟增加或任务超时。
索引是运行性能建议，不替代不可变范围、去重键或 poll 发布进度契约，也不是算子启动时的硬性检查。

SQLite、MySQL、PostgreSQL 的候选复合索引应结合配置确定：常用等值过滤字段在前，随后是
`dataset.bucket.column`，再按配置顺序追加 `deduplicate.keys` 中尚未出现的字段；配置了修订字段时，
还需考虑 `revision_column`。这对应时间范围过滤及按“时间字段、去重字段、修订字段”排序的分页路径。
`latest_revision` 使用窗口查询，字符串排序使用精确比较语义，需额外核对排序规则、表达式及执行计划；
普通索引不保证消除所有排序。多 run 查询也应按实际计划验证，而不能只根据索引存在判断性能。

例如上面的 `samples` 按 `bucket` 范围读取，并以 `(bucket, link)` 去重，可在来源数据库执行：

```sql
CREATE INDEX samples_baseline_scan ON samples(bucket, link);
```

已落库 NPM 数据若主要按单个 `__npm_run_id` 和 `period_start_ns` 范围分析，可从
`(__npm_run_id, period_start_ns, <其余去重字段>)` 评估候选索引。ClickHouse 应评估 MergeTree
排序键、主键与分区的裁剪效果，例如 run 和时间字段的排序前缀；不能照搬关系数据库的 B-tree 索引建议。
DataFrame 快照不适用数据库索引要求。

托管出口的 `baseline_results`、`baseline_relation_fusion`、`baseline_maintenance` 则由
Baseliner 在 SQLite、MySQL、PostgreSQL 上创建并确保 `(task_key, published_generation)` 索引，
用于按任务查询和代际维护。这些内部结果表索引与用户维护的输入表索引分别服务于输出和输入路径。
首次为已有大量数据的托管表创建索引时，应按实测 DDL 耗时配置 `persistence.operation_timeout_ms`
（默认 5 秒），并满足 `renew_ms + operation_timeout_ms < lease_ms`；结果表索引存在后，重复初始化会复用它。

完整配置、结果查询与恢复方式见 [Baseliner 使用说明](docs/baseliner.md)，固定负载成本见其[性能说明](docs/baseliner.md#性能说明)。

## SQL 任务能力矩阵（当前）

| 任务类型 | SQL 数量 | 当前支持 | 提交入口 | 关键约束 |
|---|---|---|---|---|
| Batch（有限输入） | 单 SQL | ✅ 支持 | `POST /api/tasks/batch/execute`（内部：`/tasks/batch/execute`） | 可 `mode=sync/async`；使用 `sql_text` 入参；若 SQL 被判定为 stream，将拒绝并提示使用 stream API |
| Batch（连续采集） | 单 SQL | ✅ 支持 | `POST /api/tasks/batch/execute`（`mode=async`） | NetAdapter、Kafka 等持续 block source 仅异步；`npm.basic` 要求两段数据库托管目标 |
| Batch | 多 SQL | ✅ 支持（顺序执行） | `POST /api/tasks/batch/execute`（`sql_text`） | 多 SQL 必须用分号 `;` 切分；不允许混入 stream SQL |
| Stream | 单 SQL | ✅ 支持 | `POST /api/tasks/stream/execute`（内部：`/tasks/stream/execute`） | 仅异步；`execution_kind=single`；必须是 stream SQL；必须包含 `USING` 流式算子 |
| Stream | 多 SQL | ✅ 支持（Group DAG） | `POST /api/tasks/stream/execute`（`execution_kind=group` + `group_mode=dag` + `sql_text`） | 仅异步；多 SQL 必须用分号 `;` 切分；至少 2 条；纯 stream 编排可直接执行 |
| Mixed（batch+stream） | 多 SQL | ✅ 支持（Hybrid DAG） | `POST /api/tasks/stream/execute`（`execution_kind=group` + `group_mode=dag` + `sql_text`） | 仅异步；多 SQL 必须用分号 `;` 切分；每条 SQL 内部不得混用 stream 与非 stream source |
| Stream | 同源跨任务并发消费 | ✅ 支持（late join） | `POST /api/tasks/stream/execute`（多任务并行提交） | 新任务从加入时刻开始消费，不补历史；同源共享要求 `WHERE` 签名一致 |

Batch API 默认 `mode='async'`。有限任务可显式选择同步，Web 对执行请求的上游读取等待为 30 秒；
任务执行超时由 `timeout_s` 独立控制。耗时分析建议异步提交，取得 `task_id` 后通过
`POST /api/tasks/result` 或任务页面查询。若同步请求显示 `service unreachable`，先检查任务列表和结果，
确认原任务状态后再决定是否重试，避免重复执行。

说明：
- Stream 当前仅支持异步执行。
- Stream 多 SQL 的 `group` 当前仅支持 `group_mode=dag`。
- Stream 支持同一 source 的跨任务并发消费（late join）；任务间 stop/cancel/fail 相互隔离。
- `POST /api/tasks/stream/status` 与 `POST /api/tasks/stream/list` 已提供共享消费观测字段：`shared_hub_id`、`shared_source_keys`、`subscriber_count`、`subscriber_stats`（含 `lag`）。
- 流批一体已支持：单任务内可执行 batch + stream 混合 DAG（Hybrid DAG）。
- 当前边界：同一条 SQL 的 source 不允许同时包含 stream 与非 stream；否则提交阶段报错。

## SQL 任务类型判定规则（当前）

SQL 任务类型由 Source 通道类型决定（看 `FROM`，不看 `INTO`）：

- Source 全部是 stream 通道：判定为 `stream` 任务。
- Source 全部是非 stream 通道（如 dataframe/database）：判定为 `batch` 任务。
- 同一条 SQL 的 Source 同时包含 stream 与非 stream：当前不支持，直接报错。
- 多 SQL group 中允许不同语句分别判定为 `batch/stream`，整体按 `mixed` 编排执行。

补充说明：

- `INTO` 目标通道类型不参与任务类型判定。
- `USING` 本身不决定任务类型，但 `stream` 执行入口要求包含流式算子。
- 任务类型与执行入口必须匹配：`stream` 走 `/api/tasks/stream/execute`，`batch` 走 `/api/tasks/batch/execute`。
- `pcapfile.* USING npm.basic` 是离线批任务，使用 batch 入口；内部按 Packet RecordBatch 处理不等于实时采集。
- `netadapter.*`、`kafka.*` 持续 block source 也走 batch 入口，并要求 `mode='async'`；持续运行由来源能力声明。

示例：

```sql
-- batch：Source 是 dataframe
SELECT * FROM dataframe.VNAT INTO ring.spsc_stream;

-- stream：Source 是 stream
SELECT * FROM ring.spsc_stream
USING builtin.passthrough_stream
INTO dataframe.VNAT_COPY;
```

## 流式任务执行契约

### API 入口

- 对外统一：`POST /api/tasks/stream/execute`
- 内部调度：`POST /scheduler/stream/execute`

### 请求字段

- `execution_kind`：`single` 或 `group`
- `group_mode`：仅当 `execution_kind=group` 时必填，目前固定 `dag`
- `sql_text`：SQL 文本
  - `single`：必须是 1 条 SQL（不允许多语句）
  - `group`：必须是多条 SQL，并且使用分号 `;` 作为语句分隔符
  - 仅换行不作为切分符；字符串/注释中的分号不会被误切分

### 请求示例

单条流式任务（single）：

```json
{
  "execution_kind": "single",
  "sql_text": "SELECT * FROM tcp_session_mock.tcp_src USING builtin.tcp_service_merge_stream INTO dataframe.serviceaccess"
}
```

多条流式 DAG 任务（group）：

```json
{
  "execution_kind": "group",
  "group_mode": "dag",
  "timeout_s": 120,
  "share_set_ready_timeout_s": 30,
  "sql_text": "SELECT * FROM ring.src USING builtin.passthrough_stream INTO stream.mid;SELECT * FROM stream.mid USING builtin.passthrough_stream INTO dataframe.out;"
}
```

### 状态与控制

- `POST /api/tasks/stream/status`
- `POST /api/tasks/stream/list`
- `POST /api/tasks/stream/stop`

说明：`stop/status` 使用 `task_id` 查询，不接受 `runtime_task_id`。

### Stream 通道管理

- `POST /api/channels/stream/query`
- `POST /api/channels/stream/definitions/query`
- `POST /api/channels/stream/add`
- `POST /api/channels/stream/modify`
- `POST /api/channels/stream/reset`
- `POST /api/channels/stream/remove`

说明：`reset` 仅重置运行态（同配置重建通道），不改动通道配置。

### 常见错误码

| 错误码 | 含义 | 常见原因 |
|---|---|---|
| `STREAM_GROUP_SQL_TEXT_INVALID` | `sql_text` 不合法 | `single` 传了多语句；`group` 语句不足 2 条；存在空语句（`;;`） |
| `STREAM_GROUP_TIMEOUT` | group 运行超时 | `timeout_s` 到期仍有节点未收敛 |
| `STREAM_GROUP_SHARE_SET_READY_TIMEOUT` | share set ready 屏障超时 | 同源广播组未在限定时间内全部就绪 |
| `STREAM_GROUP_SOURCE_MISMATCH` | 同源校验不一致 | `source_share_set` 成员解析源集合不一致（返回 `missing_keys/extra_keys`） |
| `STREAM_GROUP_SINK_CAPABILITY_MISMATCH` | sink 并发写能力不足 | 多节点写同一 stream sink，但通道能力不满足 |
| `SHARED_SOURCE_WHERE_MISMATCH` | 共享 source 的 `WHERE` 签名不一致 | 同一 source 上新任务的 `WHERE` 与已运行共享 hub 不一致 |

## 算子扩展能力

### Python 算子扩展

Python 算子以 `.py` 文件形式扩展，运行在独立 Python Worker 进程中，通过 BridgePlugin 与 C++ 调度面协作。

[标准统计与探索算子](docs/statistical-exploration-operators.md)随 Worker 包内置，启动自动注册、首次部署默认激活，无需动态上传。内置源码只读，重启保留用户停用状态；上传与源码编辑用于自定义 Python 算子。

开发方式：

1. 继承 `OperatorBase`。
2. 使用 `@register_operator(category, name, description, position)` 注册元数据。
3. 实现 `work(df_in)`，输入输出均为 DataFrame（默认 Polars）。

管理能力（统一 API）：

- 上传：`POST /api/operators/upload`（`type=python`，支持 `multipart file` 或 `content`）
- 激活：`POST /api/operators/activate`（`{"type":"python","name":"category.name"}`）
- 去激活：`POST /api/operators/deactivate`
- 详情/编辑/删除：`/api/operators/detail`、`/api/operators/update`、`/api/operators/delete`

### C++ 算子插件扩展（.so）

C++ 算子以“插件文件（`.so`）”为管理单元。一个插件可包含多个算子，统一由 BinAddonHostPlugin 托管生命周期。

插件必须导出 4 个符号（`extern "C"`）：

1. `flowsql_abi_version`
2. `flowsql_operator_count`
3. `flowsql_create_operator`
4. `flowsql_destroy_operator`

管理能力（统一 API）：

- 上传：`POST /api/operators/upload`（`type=cpp`）
- 激活/去激活：`POST /api/operators/activate|deactivate`（按 `plugin_id`）
- 列表/详情：`GET /api/operators/list?type=cpp`、`POST /api/operators/detail`
- 删除：`POST /api/operators/delete`

关键行为：

- 上传后生成稳定 `plugin_id`（基于文件指纹）并持久化。
- 激活时执行 ABI、导出符号、算子冲突检查；失败原因可在详情中查看。
- 运行时由调度器按 `category.name` 调用已激活的插件算子。

可参考开发样例：[C++ 算子插件 Sample](samples/cpp_operator/README.md)

## 项目结构

```
flowsql/
├── build/output/           # 编译产物（.so、可执行文件、static/）
├── config/
│   ├── deploy-single.yaml  # 单进程部署配置（开发调试）
│   ├── deploy-multi.yaml   # 多进程部署配置（生产）
│   ├── testing/            # 统一运行时测试配置与依赖清单
│   └── flowsql.yml         # 数据库/Stream 通道持久化配置
├── src/
│   ├── app/                # 主程序入口
│   ├── common/             # 公共头文件（define.h、loader.hpp、error_code.h）
│   ├── framework/          # 框架核心（IPlugin、Pipeline、IRouterHandle 等）
│   ├── services/
│   │   ├── gateway/        # GatewayPlugin（Trie 路由转发）
│   │   ├── router/         # RouterAgencyPlugin（路由收集 + HTTP 分发）
│   │   ├── web/            # WebPlugin（静态文件 + API 代理）
│   │   ├── scheduler/      # SchedulerPlugin（SQL 执行 + 通道管理）
│   │   ├── task/           # TaskPlugin（任务管理与执行入口）
│   │   ├── database/       # DatabasePlugin（MySQL/SQLite/PostgreSQL/ClickHouse）
│   │   ├── stream/         # StreamPlugin（流通道实例管理与持久化）
│   │   ├── builtin/        # BuiltinPlugin（内置通道/算子注册）
│   │   ├── catalog/        # CatalogPlugin（通道目录 + 算子目录 + /operators/*）
│   │   ├── binaddon/       # BinAddonHostPlugin（C++ 算子插件管理）
│   │   └── bridge/         # BridgePlugin（C++ ↔ Python 桥接）
│   ├── channels/
│   │   ├── pcapfile/       # PCAP/PCAPNG 离线输入与阶段过滤
│   │   ├── netadapter/     # 多网卡采集及 AF_PACKET/PF_RING/AF_XDP provider
│   │   ├── kafka/          # 连接认证、结构化/原始包 source 与 sink
│   │   └── config/         # 不可变 revision 的配置资源通道
│   ├── operators/
│   │   ├── npm_basic/      # NPM 会话与协议分析及分族结果存储
│   │   └── baseliner/      # 数据库/DataFrame 基线评估、预测及模型输出
│   ├── plugins/
│   │   ├── baseline/       # Baseline 插件（在线基线、bootstrap、relation rolling/fusion）
│   │   ├── flow_labeling/  # 基于 DPDK ACL 的会话主标签能力
│   │   └── npi/            # NPI 协议识别
│   ├── python/             # Python Worker（FastAPI）
│   ├── frontend/           # Vue.js 前端
│   └── tests/
├── docs/                   # 用户功能与使用说明、架构概览
├── evidence/               # 本地性能与验收证据缓存（Git 忽略）
├── tools/                  # 统一测试入口、测试环境与 Kafka 手动环境工具
├── samples/                # 开发者样例工程（如 C++ 算子插件）
└── tasks/                  # Backlog、Feature 规格、即时工作台与归档
```

## 文档

- [Web 页面与操作](docs/web-interface.md) — 统一布局、按需详情、列表操作、主题与错误恢复
- [受控数据与 MCP 接入](docs/agent-data-access.md) — 来源与分析发现、主体授权、有界查询、固定方案分析、结果租约和独立 MCP 部署
- [诊断证据、图表与报告](docs/diagnosis-artifacts.md) — 持久证据与报告修订、八类交互图形、独立阅读、选区、编辑及 Markdown/PDF 离线导出，已完成接入与权限验收
- [外置 Agent 诊断与 Skills](docs/diagnosis-skills.md) — 通用 Agent Skill、DNS 调查方法、普通报告页与 MCP Apps 选择追问，以及正式模型配置、接入工具和可复建分发包
- [交互诊断工作台](docs/diagnosis-workspace.md) — 从问题开始跨来源调查，查看实际过程与 Skill、运行中补充线索、选择证据追问和按需报告；统一明暗主题及独立构建、安装与启停
- [通道与算子说明](docs/data-semantics.md) — 对象内保存、算子输入/参数/输出说明、默认 usage/显式 full、核查边界及 HTTP 客户端；兼容标准/字典、版本/绑定与导入导出

- [SQL 采集、分析与输出：能力发现、执行入口与可复现示例](docs/sql-workflow.md)
- [SQL任务结果、图表与报告](docs/task-results.md)
- [四库数据探索：启动、Web 入口、Compose 与独立升级](docs/exploration.md)
- [项目愿景](docs/vision.md)
- [架构设计](docs/framework.md)
- [NetAdapter 采集与隔离真实联验](docs/netadapter.md)
- [Kafka 连接认证、JSON/原始包通道与手动测试](docs/kafka.md)
- [Flow Labeling 构建与配置](docs/flow-labeling.md)
- [NPM 网络会话与协议分析：配置、结果与性能](docs/npm.md)
- [NPM 共享与模块参数](docs/npm.md#共享与模块参数)
- [NPM Session 会话性能指标](docs/npm.md#session-会话性能指标)
- [NPM 协议组合与结果解读](docs/npm.md#组合协议分析与结果语义)
- [NPM 结果保存与查询](docs/npm.md#保存所有实体并查询)
- [NPM TLS 初始握手分析](docs/npm.md#tls-初始握手分析)
- [Baseline 插件说明](src/plugins/baseline/README.md)
- [Baseliner 基线分析：输入输出、恢复与性能](docs/baseliner.md)
- [C++ 算子插件 Sample](samples/cpp_operator/README.md)
- [产品版本、构建信息与发布校验](docs/versioning.md)
- [统一测试环境与验收入口](docs/testing.md)
- [已完成能力与长远规划](tasks/product_backlog.md)

## 许可证

MIT License
