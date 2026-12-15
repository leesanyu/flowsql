# 产品版本、部署与数据保留

主程序、插件、Worker 和前端共用根目录的 [VERSION](../VERSION)。版本号说明产品版本，`revision` 和 `dirty` 帮助判断运行中的组件是否来自同一份源码。下文以 `0.5.0` 为例，实际版本以构建产物为准。

[制作镜像](#核对产物与制作镜像) · [跨机器交付](#跨机器交付) · [开发机依赖](#开发机单独启动数据库) · [备份清单](#持久化与恢复范围) · [升级与恢复](#升级与恢复检查)

## 版本标识

`VERSION` 使用不含 `v` 的 `MAJOR.MINOR.PATCH`，支持 `-dev.N`、`-alpha.N`、`-beta.N`、`-rc.N` 后缀。Python 分发包按 PEP 440 表示预发布版本，例如 `0.5.0-rc.1` 对应 `0.5.0rc1`。运行时保留产品版本原文。

## 查询版本

[完成构建](building.md)后可离线查询主程序与 Worker，或在已运行的 Web 服务上读取版本信息。

```bash
build/output/flowsql --version
build/output/flowsql-worker --version
curl http://127.0.0.1:8081/api/version
```

Web 接口返回当前 Web 插件的身份，示例如下。

```json
{"version":"0.5.0","revision":"0123456789abcdef0123456789abcdef01234567","dirty":false}
```

`revision` 是构建时完整的 Git 提交号，`dirty` 标记是否含有未提交改动。源码包缺少 Git 元数据时两者为 `null`。前端页面显示静态资源自身的版本，仅凭页面版本无法判断所有服务是否一致。

## 核对产物与制作镜像

`build/output/build-info.json` 记录交付目录的构建信息。`artifacts` 核对清单与实际程序、共享库、Worker 和前端。`image` 使用预构建产物制作本地镜像，镜像标签包含产品版本和提交号。下例用同一镜像启动基础 Compose 服务。

```bash
python3 tools/release.py artifacts
python3 tools/release.py image --tag flowsql:0.5.0
FLOWSQL_IMAGE=flowsql:0.5.0 docker compose up -d
```

`FLOWSQL_IMAGE` 默认是 `flowsql:latest`。标签只负责选择镜像，不改变其中的版本。需要数据库或数据探索时可组合[数据库配置](../docker-compose.databases.yml)或[探索配置](../docker-compose.exploration.yml)。镜像不包含数据卷中的通道、上传文件、算子和 Kafka 状态。

## 跨机器交付

基础部署用同一个镜像启动 Gateway、Web、Scheduler 和 Python Worker。构建机和部署机的 CPU 架构应相容。在部署机准备对应版本的 [docker-compose.yml](../docker-compose.yml)，并确认 Web 端口 `8081` 和 Gateway 端口 `18800` 的占用与访问范围。下面两种交付方式任选一种。

### 通过镜像仓库

在构建机为上面制作的镜像添加仓库标签并推送。把示例仓库名替换成有权限的实际地址。

```bash
docker tag flowsql:0.5.0 registry.example.com/flowsql:0.5.0
docker push registry.example.com/flowsql:0.5.0
```

在部署机进入 Compose 文件所在目录。后续管理同一部署时沿用相同的镜像名、项目名和文件组合。

```bash
export FLOWSQL_IMAGE=registry.example.com/flowsql:0.5.0
docker pull "$FLOWSQL_IMAGE"
docker compose -f docker-compose.yml config --quiet
docker compose -f docker-compose.yml up -d
docker compose -f docker-compose.yml ps
```

### 通过离线文件

在构建机执行 `docker save`，将生成的文件及 Compose 配置一起交付。镜像归档只包含镜像内容。迁移已有实例还要单独准备[运行数据](#持久化与恢复范围)。

```bash
docker save -o flowsql-0.5.0.tar flowsql:0.5.0
```

在部署机导入后禁止启动时拉取镜像。服务就绪后核对 Web 返回的版本和提交号。

```bash
docker load -i flowsql-0.5.0.tar
export FLOWSQL_IMAGE=flowsql:0.5.0
docker compose -f docker-compose.yml config --quiet
docker compose -f docker-compose.yml up -d --pull never
docker compose -f docker-compose.yml ps
curl -fsS http://127.0.0.1:8081/api/version
```

### 同时部署数据库

需要 MySQL、PostgreSQL 和 ClickHouse 时，再带上 [docker-compose.databases.yml](../docker-compose.databases.yml) 和整个 [config/clickhouse/](../config/clickhouse/) 目录，保持相对路径。部署前按实际环境设置账号、密码和端口。离线交付还需在联网机器准备叠加文件列出的全部数据库镜像，按上述方式一并保存和导入。可先用 `docker compose -f docker-compose.yml -f docker-compose.databases.yml config --images` 列出完整清单。

```bash
docker compose -f docker-compose.yml -f docker-compose.databases.yml config --quiet
docker compose -f docker-compose.yml -f docker-compose.databases.yml up -d
```

离线启动时在 `up -d` 后追加 `--pull never`。Scheduler 从 Compose 网络访问 `mysql`、`postgres`、`clickhouse`，在通道管理中登记连接后才能查询。探索服务需另按[探索部署条件](exploration.md#单独启动与检查)准备它读取的配置。

## 开发机单独启动数据库

原生运行 FlowSQL 时，可按需启动一项开发数据库。下表命令在仓库根目录执行。先检查配置中的示例账号、端口和卷，避免与其他部署共用业务数据。SQLite 直接使用执行进程可读写的本地文件。

| 服务 | 启动命令 | 宿主机默认端口 |
| --- | --- | --- |
| [MySQL](../config/docker-compose-mysql.yml) | `docker compose -p flowsql-dev-mysql -f config/docker-compose-mysql.yml up -d` | `3306` |
| [PostgreSQL](../config/docker-compose-postgres.yml) | `docker compose -p flowsql-dev-postgres -f config/docker-compose-postgres.yml up -d` | `5432` |
| [ClickHouse](../config/docker-compose-clickhouse.yml) | `docker compose -p flowsql-dev-clickhouse -f config/docker-compose-clickhouse.yml up -d` | HTTP `8123`，原生 TCP `9000` |

把同一命令末尾的 `up -d` 换成 `ps` 查看状态，换成 `stop` 停止服务。使用原生 FlowSQL 时从宿主机发布地址验证连接、目标库和表权限。手动试用 Kafka 见[本地示例](kafka.md#本地验证输入和发布)。自动化测试的资源和配置见[测试环境](testing.md)。

## 持久化与恢复范围

原生路径按 `./start.sh` 的工作目录 `build/output/` 解析。容器路径按[基础 Compose](../docker-compose.yml)列出。自定义部署需核对实际插件选项和卷挂载。

| 需要保留的内容 | 默认原生位置 | Compose 位置与恢复边界 |
| --- | --- | --- |
| 数据库和 Stream 通道配置 | `config/flowsql.yml` 在首次构建时初始化，后续构建保留已有文件 | `flowsql-config` 挂载到 `/opt/flowsql/config`。数据库内容和内存队列中的消息不在配置文件中。 |
| 任务历史、长期任务定义与恢复决定、配置修订、数据说明、算子目录 | `meta/flowsql_meta.db` | `pcap-uploads` 卷中的 `.meta/flowsql_meta.db`。同时保存运行意愿和重试次数。服务重启后按[长期任务策略](durable-tasks.md#设置自动启动与故障重试)处理。 |
| 抓包和网卡登记 | `uploads/pcapfile/`、`meta/flowsql_meta.db` 和 `meta/netadapter.db` | `pcap-uploads` 中的抓包文件、`.meta/pcapfile.db` 和 `.meta/netadapter.db`。文件与登记记录[一起备份](npm.md#pcap-文件通道持久化与备份)，换机后重新检查设备和权限。 |
| DataFrame 和自定义算子 | `dataframes/`、`uploads/binaddon/`、`operators/` | `pcap-uploads` 中的 `dataframes/`、`binaddon/`，以及 `python-operators` 卷。和算子目录一起恢复。已落盘的 CSV 重启后按需加载。 |
| [SQL 任务快照](sql-workflow.md#任务结果与图表) | Scheduler 的 `result_dir` 默认 `./task-results`，内含索引和 Arrow IPC 文件 | **基础 Compose 没有给默认结果目录挂卷。** 重建 Scheduler 容器时快照可能丢失。需要保留时，将 `result_dir` 指到独立持久卷，确保进程可设置目录权限 `0700`，同时备份 `index.sqlite` 和数据文件。每个目录只供一个 Scheduler 实例使用。 |
| Kafka 连接与通道 | [插件状态目录](kafka.md#连接与通道)位于构建目录之外 | `kafka-state` 中的配置、数据库和原主密钥必须一起恢复。消费组位点由 Broker 保存，不能还原尚未封闭的窗口或内存会话。 |
| 托管分析结果 | 目标数据库 | 数据库单独备份。[NPM](npm.md#保存所有实体并查询)按运行管理保留期。[Baseliner](baseliner.md#结果保存与恢复)还需保持检查点、输入进度和任务身份一致。 |
| 诊断会话、证据与报告 | 各诊断服务配置的持久目录 | 需另行部署和备份。[已保存报告](diagnosis.md#证据与报告)可以独立于任务快照继续读取。 |

任务记录、查询快照和通道当前内容各有生命周期。快照默认每任务 64 MiB、每实例 1 GiB、保留 7 天，分别由 `result_task_bytes`、`result_total_bytes` 和 `result_retention_ms` 控制。改变存储位置不会延长保留期。`python-ipc` 和[探索快照](exploration.md#dataframe-快照探索)用于临时交换数据。

## 升级与恢复检查

1. 记录正在使用的版本、镜像、Compose 项目名、配置和实际挂载位置。正常停止持续任务，核对最后的发布确认与消费进度。
2. 暂停相关写入，按上表取得同一时点的备份。对 SQLite 使用一致性备份或停服后备份完整目录，避免单拷主文件遗漏尚在日志中的提交。外部数据库和消息系统按各自的备份流程处理。
3. 确认配置和持久数据符合目标版本的当前契约。将 `FLOWSQL_IMAGE` 改为目标镜像，沿用原项目和挂载重新执行 `config --quiet`、`up -d` 和 `ps`。换机时先恢复数据及访问权限。不要用 `down -v` 做常规升级，它会删除项目管理的卷。
4. 用 `/api/version`、通道预览、历史任务和一份未过期结果核对恢复情况。先检查长期任务的当前状态、恢复详情、算子激活状态和源端位点。按第 1 步主动停止的任务会保持停止，需要继续时手动启动。若上次交付状态不明，先到出口核对是否已经写入。

## 发布校验

`python3 tools/release.py verify --version 0.5.0` 只读核对指定版本、`VERSION`、当前提交的 `v0.5.0` 标签和实际产物。源码有未提交改动、身份未知、标签缺失或产物版本不一致时会失败。校验不会创建标签、推送镜像或修改产物。
