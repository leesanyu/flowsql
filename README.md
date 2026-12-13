# FlowSQL

FlowSQL 是一个**用 SQL 编排数据流的开源数据分析平台**。你可以查询 CSV 和数据库表，也可以按时间窗口汇总持续到来的 Kafka 事件。分析结果既能用来探索数据分布、追查异常，也能发布给其他系统。

**分析方法可以复用，分析结果也可以。** 通道负责读写数据，算子封装分析方法，SQL 决定如何组合两者。你可以[从明细逐层提取业务指标](#用通道和算子逐层萃取数据)，也可以从任何一张已发布的中间表出发，回答最初没有预设的问题。

[快速开始](#快速开始) · [按问题找功能](#按问题找功能) · [架构与技术栈](#架构与技术栈) · [部署与数据保留](#部署与数据保留) · [开发与扩展](#开发与扩展)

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
| 持续监控 SQL 如何保存后反复启停？ | 显式保存具名长期任务，手动启动、停止、编辑重跑，并核对各次运行 | [长期任务](docs/durable-tasks.md) |
| 怎样持续统计和发布事件？ | 处理 Kafka JSON 事件，按分区事件时间划分窗口，将汇总结果发布到 Kafka | [Kafka 接入与发布](docs/kafka.md) |
| 哪些字段相关，哪些样本异常？ | 交互绘图，或用 11 个内置 Python 算子做统计检验、降维、聚类、回归和异常识别，追查样本明细 | [数据探索与统计分析](docs/exploration.md) |
| 当前指标偏离常态多少？ | 用 `explore.baseliner` 对比观测值与预期区间，查看偏离程度和后续时段预测 | [基线分析与预测](docs/baseliner.md) |
| 如何核对异常原因并分享证据？ | 从问题或探索选区发起调查，关联授权来源，追问具体记录，导出带证据的 Markdown 或 PDF 报告 | [智能诊断、MCP 与报告](docs/diagnosis.md) |

在网络运维场景中，还可以从[实时网卡](docs/netadapter.md)或[抓包文件](docs/npm.md#pcap-文件通道持久化与备份)读取报文，用 `npm.basic` 提取[会话指标与协议事件](docs/npm.md)，再用上面的统计和探索工具分析这些数据。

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
- **查询结果**以[任务快照](docs/sql-workflow.md#任务结果与图表)的形式保存时，默认保留 7 天。要让后续查询读取结果，可用 `INTO` 发布到通道。需要长期分享时，可单独保存报告。

## 开发与扩展

- **参与核心开发**　[从一条查询读源码](docs/framework.md#从查询到结果) · [源码构建](docs/building.md) · [测试环境与命令](docs/testing.md)
- **扩展数据源或分析方法**　[通道接口](docs/framework.md#通道与执行方式) · [C++ 算子示例](samples/cpp_operator/README.md) · [Python 算子示例](docs/framework.md#python-算子)

[项目愿景](docs/vision.md) · [需求与规划](tasks/product_backlog.md) · [MIT 许可证](LICENSE)
