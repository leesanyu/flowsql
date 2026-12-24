# FlowSQL

FlowSQL 是一个**用 SQL 编排数据流的开源数据分析平台**。你可以查询 CSV 和数据库表，也可以按时间窗口汇总持续到来的 Kafka 事件。分析结果既能用来探索数据分布、追查异常，也能发布给其他系统。

**分析方法可以复用，分析结果也可以。** 通道负责读写数据，算子封装分析方法，SQL 决定如何组合两者。你可以[从明细逐层提取业务指标](#用通道和算子逐层萃取数据)，也可以从任何一张已发布的中间表出发，回答最初没有预设的问题。

https://github.com/user-attachments/assets/c24429ff-4f06-46fd-ae28-7702e78733e4

[快速开始](#快速开始) · [按问题找功能](#按问题找功能) · [SQL 任务能力矩阵](#sql-任务能力矩阵) · [数据流组合能力矩阵](#数据流组合能力矩阵) · [架构与技术栈](#架构与技术栈) · [部署与数据保留](#部署与数据保留) · [开发与扩展](#开发与扩展)

## 快速开始

用三笔订单比较两家门店的平均订单金额，再看看同一家门店在不同时间段的表现。这个例子只需要本机的 FlowSQL，无需连接外部数据库或 Kafka。

### 启动控制台

在 Ubuntu 24.04 x86_64 上准备 CMake 3.28+ 和 Python 3.11+，在仓库根目录运行以下命令。首次配置会联网获取依赖，并尝试安装缺少的系统包。权限要求和手动安装选项见[源码构建](docs/building.md)。

```bash
cmake -B build src
cmake --build build -j$(nproc)
./start.sh
```

打开 [Web 控制台](http://127.0.0.1:8081/)。默认原生配置包含 SQL 工作台、数据探索和 Python Worker。智能诊断需要另行部署服务并授权数据来源。

### 查询第一份 CSV

把下面的内容保存为 `orders.csv`，在「通道管理 → DataFrame」中选择「导入 CSV」。每行代表一笔订单，`ts` 是下单时间（Unix 毫秒），`store` 是门店，`amount` 是订单金额（元）。

```csv
ts,store,amount
0,A,120
1000,B,40
300000,A,180
```

在「SQL 工作台」运行以下查询。如果已有同名通道，请将 `dataframe.orders` 换成列表里实际生成的名称。

```sql
SELECT store, COUNT(*) AS order_count, AVG(amount) AS avg_amount
FROM dataframe.orders
GROUP BY store;
```

门店 A 有 2 笔订单，平均每单 **150 元**。门店 B 有 1 笔订单，金额为 **40 元**。切换到「图表」，选择柱状图，以 `store` 为横轴、`avg_amount` 为纵轴即可比较两家门店。

用同一份数据[按五分钟分组](docs/sql-workflow.md#有限数据聚合与时间窗口)，可以看到门店 A 的两笔订单分属相邻窗口，金额分别为 120 元和 180 元。

## 按问题找功能

| 你想了解什么 | 能得到什么 | 详细说明 |
| --- | --- | --- |
| 有哪些数据和算子可用？ | 查看通道结构、字段含义、单位、算子输入与参数，用 `DESC` 核对具体对象 | [通道与算子管理](docs/data-semantics.md) |
| 各门店每五分钟有多少订单，平均金额是多少？ | 对 DataFrame 或 SQLite、MySQL、PostgreSQL、ClickHouse 单表做过滤、分组和固定时间窗口聚合，回看数据、图表和计算依据 | [SQL 查询与任务结果](docs/sql-workflow.md) |
| 持续监控 SQL 如何在重启后继续运行？ | 保存为长期任务，按需开启重启自启和故障重试，核对各次运行的进度和缺口 | [长期任务](docs/durable-tasks.md) |
| 怎样持续统计和发布事件？ | 处理 Kafka JSON 事件，按分区事件时间划分窗口，将汇总结果发布到 Kafka 或[直接写入数据库](docs/sql-workflow.md#实时窗口直接写库) | [Kafka 接入与发布](docs/kafka.md) |
| 哪些字段相关，哪些样本异常？ | 交互绘图，或用 11 个内置 Python 算子做统计检验、降维、聚类、回归和异常识别，追查样本明细 | [数据探索与统计分析](docs/exploration.md) |
| 当前指标偏离常态多少？ | 用 `explore.baseliner` 对比观测值与预期区间，查看偏离程度和后续时段预测 | [基线分析与预测](docs/baseliner.md) |
| 如何核对异常原因并分享证据？ | 从问题或探索选区发起调查，关联授权来源，追问具体记录，导出带证据的 Markdown 或 PDF 报告 | [智能诊断、MCP 与报告](docs/diagnosis.md) |

在网络运维场景中，还可以从[实时网卡](docs/netadapter.md)或[抓包文件](docs/npm.md#pcap-文件通道持久化与备份)读取报文，用 `npm.basic` 提取[会话指标与协议事件](docs/npm.md)，再用上面的统计和探索工具分析这些数据。

## SQL 任务能力矩阵

先看 `FROM` 读取哪种通道，再看任务何时结束。**持续运行的任务也可以走 Batch 入口。** 例如，Kafka 订单流和离线 CSV 都可以按五分钟统计，前者持续发布，后者在读完文件后完成。下表中的 Batch 和 Stream 分别对应两类执行入口。

| 场景 | 语句数 | Web API 执行方式 | 结束条件或编排规则 | 可保存为长期任务 |
| --- | --- | --- | --- | --- |
| 有限 Batch | 1 | Batch，同步或异步 | DataFrame、数据库快照或离线 PCAP 读完后结束 | 否 |
| 持续 Batch | 1 | Batch，仅异步 | 网卡采集、Kafka 消费、Baseliner 轮询持续运行，正常停止时交付尾部结果 | 是 |
| 多语句 Batch | 多条 | Batch，工作台异步提交 | 按顺序执行。失败后停止，已完成的写入不统一回滚。持续语句运行期间后续语句等待 | 否 |
| 有限 Stream | 1 | Stream，`single` | 必须指定流式算子和 `INTO`，处理到输入结束 | 否 |
| 持续 Stream | 1 | Stream，`single` | 例如持续读取内存队列，需主动停止 | 是 |
| Stream 任务组 | 多条 | Stream，`group` | 按中间通道组成有向无环图（DAG），仍有节点等待输入时可停止整组 | 否 |
| 混合任务组（Mixed） | 多条 | Stream，`group` | 在同一张 DAG 中连接 Batch 和 Stream 语句 | 否 |

- **Batch** 使用 `POST /api/tasks/batch/execute`，默认异步。工作台对多语句统一使用异步。直接调用 API 时，全部语句都允许同步才能指定 `mode=sync`。
- **Stream** 使用 `POST /api/tasks/stream/execute`，仅异步。单条用 `execution_kind=single`，任务组用 `execution_kind=group` 和 `group_mode=dag`。多个单条任务支持[同源共享消费](docs/sql-workflow.md#共享消费与运行观测)。来源 `WHERE` 去掉首尾空白后须逐字一致。中途加入的任务从加入时开始读取，不回放历史。
- **[长期任务](docs/durable-tasks.md)** 保存一条持续 SQL 的具名定义，保存与启动都检查实际来源、算子和出口。保存后手动启动一次。可分别开启服务重启自启和有限故障重试。系统核实来源进度、算子状态和出口交付后才会自动恢复，主动停止的任务保持停止。

**提交后如何判断完成？** 异步提交返回 `task_id` 后，可用 `POST /api/tasks/result` 查询结果。同步 Batch 的 Web 代理等待上游响应为 30 秒，任务时限由 `timeout_s` 单独控制。响应丢失时先查任务历史和出口，避免重复写入。对支持停止的持续任务，正常停止会排空尾批。立即取消不保证交付尾批。具体支持范围见[停止、取消与失败处理](docs/sql-workflow.md#停止取消与失败处理)。

### SQL 任务类型判定规则

1. **逐条判断来源。** `FROM` 全是 Stream 通道时走 Stream，全是非 Stream 通道时走 Batch。PCAP、网卡和 Kafka 按块交付数据，均属后者。同一条 SQL 不能混用这两类来源。
2. **检查算子和出口。** `INTO` 不决定任务类型。`USING` 可以改变持续性和异步要求。例如对数据库做快照分析可同步，使用 `explore.baseliner` 持续轮询就必须异步。
3. **再组合多条语句。** 纯 Batch 顺序执行，含 Stream 的多语句按任务组提交。语句用分号分隔。单条只读 `DESC` 用来[查看对象说明](docs/data-semantics.md#在查询和图表中核对口径)，不创建执行任务。

例如，[混合任务示例](docs/sql-workflow.md#e06流式与混合任务的依赖关系)先从 DataFrame 写入一个已登记的 Stream 通道，再从该通道读取并写回另一张 DataFrame。第一条是 Batch，第二条是 Stream，两条一起提交时是 Mixed。程序可以在提交前[查询分类、异步要求和执行参数](docs/sql-workflow.md#任务类型与结束方式)。

## 数据流组合能力矩阵

按需要得到的结果选择输入和出口。表中列出可直接使用的典型链路，实际列类型、算子参数、通道方向和访问权限还需逐项满足。

| 分析或传输方式 | 输入 | 结果与出口 | 组合限制 |
| --- | --- | --- | --- |
| [数据库普通聚合](docs/sql-workflow.md#选择聚合的计算位置) | 已登记的 SQLite、MySQL、PostgreSQL 或 ClickHouse | 源库计算汇总，结果可直接交给相容算子 | 单库执行，按该库的分组和数值规则计算 |
| [DataFrame 聚合与固定窗口](docs/sql-workflow.md#有限数据聚合与时间窗口) | DataFrame，或显式指定固定窗口的数据库单表 | 本地计算，可 `INTO dataframe.<名称>` | 统一聚合使用一个来源。要继续调用算子，先发布汇总表 |
| [Kafka 流窗口](docs/kafka.md#结构化流时间窗口) | 单个结构化 Kafka 来源 | Kafka `event` 目标或已有的 SQLite、MySQL InnoDB、PostgreSQL 表 | 独占消费组并持有全部分区，按事件时间封窗 |
| [标准统计与探索](docs/exploration.md#标准统计与探索算子) | 符合输入要求的有限表 | 主表、附属表、计算依据和图表 | `THEN` 和 `INTO` 只传递主表 |
| [离线网络分析](docs/npm.md#选择模块和结果) | PCAP 或 PCAPNG | DataFrame 或托管数据库 | 普通输出用 `observing` 选一个实体，托管目标保存所有启用实体 |
| [持续网络分析](docs/npm.md#保存所有实体并查询) | 网卡或 Kafka 原始包 | SQLite、MySQL、PostgreSQL、ClickHouse 托管结果 | `npm.basic` 要求两段数据库目标，例如 `sqlite.npm` |
| [快照基线分析](docs/baseliner.md#输入与配置) | DataFrame 或四类数据库 | 评估、预测和可选模型参数，或托管结果 | 数据库出口支持 SQLite、MySQL、PostgreSQL。ClickHouse 可作输入 |
| [持续基线分析](docs/baseliner.md#结果保存与恢复) | 提供已提交位置和时间桶闭合依据的数据库来源 | 托管数据库中的结果、模型与消费进度 | `poll` 要求可验证的输入进度；参见[门店结算接入示例](docs/retail-metrics.md) |
| [结果事件发布](docs/kafka.md#分析结果发布) | DataFrame、数据库查询或相容的单一结构结果 | Kafka JSON 事件或按键更新 | NPM 多实体、基线专用结果先落表再选取发布 |
| [原始包远端发布](docs/kafka.md#原始包接入与发布) | 网卡 | Kafka `flowsql_packet` | 仅 `SELECT *` 直通，不能同时过滤、投影或使用算子 |
| [流式算子](docs/sql-workflow.md#任务组与流式通道) | Stream 通道 | Stream、可追加的 DataFrame 或明确的数据库表 | 单条 Stream 需要一个流式算子和 `INTO`，通道须支持对应读写方式 |

**选择串联方式。** 同一份数据可以用 `THEN` 顺次交给相容的算子。若要保留中间结果、切换数据粒度或选择多实体中的一张表，用 `INTO` 发布后再提交下一项任务。例如，先由 `npm.basic` 保存会话周期，再从其中一个运行的历史表[建立基线](docs/baseliner.md#从网络指标建立基线)。

### 过滤会影响哪些结果

`WHERE` 作用于紧邻它的阶段。例如，抓包分析在 `FROM` 后过滤 UDP 报文，会改变所有模块收到的输入。在 `npm.basic` 后过滤累计字节数，只筛选所选实体的前台结果，已经启用的托管实体仍按来源过滤后的输入入库。不同阶段可用的字段和表达式见[过滤能力与可执行示例](docs/sql-workflow.md#各阶段的过滤能力)和 [PCAP 包头条件](docs/npm.md#pcap-离线过滤)。

接入具体通道时，用 `DESC CHANNEL` 核对[来源字段和单位](docs/data-semantics.md#在查询和图表中核对口径)，用 `DESC OPERATOR` 核对参数与输出，再做[算子输入检查](docs/data-semantics.md#算子说明与输入检查)。

## 架构与技术栈

### 用通道和算子逐层萃取数据

FlowSQL 提供通用的分析框架，你用 SQL 定义业务所需的数据流。`FROM` 选择输入通道，`USING` 调用算子，`INTO` 将结果发布到输出通道。**这一层的 `INTO`，可以成为下一层的 `FROM`。**

回到快速开始的三笔订单。**有多少订单满 100 元？有多少门店平均每单满 100 元？** 两个问题用同一份数据、同一个直方图算子，区别在于统计前是否先按门店汇总。

```mermaid
flowchart LR
    CSV["orders.csv"] -->|导入| Orders["订单明细<br/>每笔订单一行"]
    Orders -->|statistic.hist| OrderHist["3 笔订单中<br/>2 笔满 100 元"]
    Orders -->|SQL 分组求平均| Stores["门店汇总表<br/>每家门店一行"]
    Stores -->|statistic.hist| StoreHist["2 家门店中<br/>1 家平均每单满 100 元"]
```

快速开始里算出的门店均值，正是第二个问题需要的输入。把汇总表发布到通道，后续分析就能直接从门店这一层开始。详见[多层分析的 SQL 示例](docs/framework.md#多层数据萃取)与[平台逻辑架构图](docs/vision.md#逻辑架构图)。

### 技术实现

- **运行框架**采用 C++17。同一个 `flowsql` 程序按配置加载 `.so` 插件，插件组合决定每个进程提供哪些服务。
- **数据交换**采用 Apache Arrow。运行 Python 算子时，调度服务通过 HTTP 调用独立的 FastAPI Worker，通过共享的 Arrow IPC 文件交换输入和输出表，避免把整张表编码成 JSON。
- **控制台与数据探索**分别使用 [Vue 3 和 Element Plus](src/frontend/) 与 [React 和 Graphic Walker](src/exploration/)。

[架构指南](docs/framework.md)沿用快速开始的 `GROUP BY` 查询，串起请求入口、聚合计算和结果存储的源码，并展示[默认部署的进程与通信方式](docs/framework.md#服务与数据流)。

## 部署与数据保留

- **原生部署**使用 [默认配置](config/deploy-single.yaml)。核心 C++ 插件共用进程，探索服务和 Python Worker 独立运行。需要分开部署 Web 和调度服务时可参考[多进程配置](config/deploy-multi.yaml)。
- **容器部署**使用[基础 Compose](docker-compose.yml)，镜像制作和启动命令见[版本与镜像](docs/versioning.md#核对产物与制作镜像)。[数据库](docker-compose.databases.yml)和[探索服务](docker-compose.exploration.yml)可按需添加，Kafka Broker 由部署方提供。
- **分析依赖**随场景变化。Worker 随包提供标准 Python 算子，系统首次发现时自动激活。NPM 和 Baseliner 需要在「算子管理」上传并激活对应的 C++ 算子。保存报告还需要[诊断服务和报告写权限](docs/diagnosis.md#证据与报告)。

### 重启或换机后能找回什么

| 需要保留什么 | 保留与恢复条件 |
| --- | --- |
| 当时的查询结果 | [任务快照](docs/sql-workflow.md#任务结果与图表)默认保留 7 天，每任务 64 MiB、每实例 1 GiB。基础 Compose 中的快照目录没有独立挂卷，重建 Scheduler 容器前需另外安排持久存储。 |
| 下游继续使用的表 | `INTO` 发布到目标通道。保留期和覆盖规则由目标决定。同名表的当前值可能与历史任务快照不同。 |
| 已保存的持续任务 | 定义和运行记录存放在任务数据库。重新启动后，[Kafka 位点](docs/kafka.md#结构化流时间窗口)决定从哪里读取，[基线检查点](docs/baseliner.md#结果保存与恢复)决定能否续算。 |
| 用来分享和复核的结论 | 将结果保存为[独立报告](docs/diagnosis.md#证据与报告)，报告保留当时的数据、图形与依据，任务快照到期后仍可查阅。 |

升级或换机前，按[持久化与恢复清单](docs/versioning.md#持久化与恢复范围)备份配置、元数据和对应文件。镜像可通过[镜像仓库或离线文件交付](docs/versioning.md#跨机器交付)，运行数据需另行迁移。

## 开发与扩展

- **参与核心开发**　[从一条查询读源码](docs/framework.md#从查询到结果) · [源码构建](docs/building.md) · [测试环境与命令](docs/testing.md)
- **准备开发环境**　[本机数据库](docs/versioning.md#开发机单独启动数据库) · [Kafka 收发示例](docs/kafka.md#本地验证输入和发布) · [独立探索服务](docs/exploration.md#单独启动与检查) · [DNS 诊断示例](docs/diagnosis.md#运行-dns-诊断示例)
- **扩展数据源或分析方法**　[插件与通道接口](docs/framework.md#框架插件与新通道) · [C++ 算子示例](samples/cpp_operator/README.md) · [Python 算子示例](docs/framework.md#python-算子) · [声明附属表与图表](docs/framework.md#输入契约与分析结果)
- **接入业务应用**　[控制请求与路由](docs/framework.md#控制请求) · [数据契约与修订](docs/data-semantics.md#按修订读取和保存说明) · [按页读取任务结果](docs/sql-workflow.md#通过接口读取结果) · [受控数据与 MCP](docs/diagnosis.md#受控数据与-mcp-接入)

[项目愿景](docs/vision.md) · [需求与规划](tasks/product_backlog.md) · [MIT 许可证](LICENSE)
