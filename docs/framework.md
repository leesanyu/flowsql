# 系统架构与插件接口

FlowSQL 将数据接入和发布抽象为通道，将分析方法封装为算子。调度器按 SQL 选择通道和算子，上一层发布的表又能参与下一层计算。下面沿用 [README 的订单数据](../README.md#查询第一份-csv)，先看一条查询如何执行，再看同一份汇总如何参与后续分析。

[从查询到结果](#从查询到结果) · [多层数据萃取](#多层数据萃取) · [通道与执行方式](#通道与执行方式) · [服务与数据流](#服务与数据流) · [接入插件与算子](#接入插件与算子) · [部署组合](#部署组合)

## 从查询到结果

首页查询按 `store` 分组，用 `COUNT(*)` 和 `AVG(amount)` 统计各门店的订单数与平均订单金额。整个查询由内置 SQL 引擎完成，无需加载额外的分析算子。

| 关注点 | 这条查询中发生了什么 | 源码入口 |
| --- | --- | --- |
| Web 请求 | 工作台把 SQL 提交给 `POST /api/tasks/batch/execute`。Web 通过 Gateway 将 `/tasks/batch/execute` 转到 Task | [Web API](../src/services/web/web_server.cpp) · [任务入口](../src/services/task/task_plugin.cpp) |
| 任务与调度 | Task 向 Scheduler 确认任务类型，在 SQLite 中记录任务，通过进程内的 `ISchedulerControlService` 提交执行 | [调度客户端](../src/framework/core/scheduler_control_client.cpp) · [任务记录](../src/services/task/task_store_sqlite.cpp) |
| 解析与绑定 | Scheduler 解析 SQL，找到 Catalog 管理的 `dataframe.orders`，根据实际列名和类型绑定分组键 `store` 和数值列 `amount` | [SQL 解析器](../src/framework/core/sql_parser.cpp) · [调度入口](../src/services/scheduler/scheduler_routes.cpp) · [DataFrame 目录](../src/services/catalog/) |
| 分组与聚合 | 调度器读取 Arrow 数据，按门店计算订单数和平均订单金额。换成数据库单表后，源库执行这条分组查询，调度器只接收汇总行。显式指定 `WINDOW TUMBLING` 时，调度器读取必要列并在本地计算窗口 | [本地聚合](../src/framework/core/sql_aggregation.cpp) · [原生查询](../src/services/scheduler/scheduler_stream_executor.cpp) · [数据库窗口](../src/services/scheduler/scheduler_aggregation.cpp) |
| 结果回看 | Scheduler 将结果表保存为 Arrow IPC 快照，用 SQLite 维护索引。工作台按任务、结果和数据集读取分页数据或绘图 | [结果存储](../src/services/scheduler/task_result_store.cpp) · [结果接口](../config/task-results/api.schema.json) |

**任务记录、结果快照和输出通道各有用途。** 任务记录回答「这次查询成功了吗」，快照回答「当时算出了什么」。要让下一条 SQL 读取这份汇总，可以用 `INTO` 将它发布到输出通道。覆盖同名通道不会改写历史快照。保留期限与外部写入确认见[任务结果与图表](sql-workflow.md#任务结果与图表)。

## 多层数据萃取

[逻辑架构图](vision.md#逻辑架构图)中的回路可以通过一张中间表实现。上游用 `INTO` 发布这张表，下游用 `FROM` 读取它。只要约定好字段、类型、单位和每行数据的含义，下游就能独立选择分析方法，无需知道上游如何取得这些数据。

**同一个算子能回答什么问题，取决于一行数据代表什么。** 下面用 [README 的三笔订单](../README.md#用通道和算子逐层萃取数据)和 Python Worker 提供的[直方图算子](exploration.md#标准统计与探索算子)比较两种统计口径。每段 SQL 单独提交，等上游通道发布后再读取。

**按订单看，有多少笔满 100 元？** 直接统计订单明细的 `amount` 列。两个区间分别是 `[0, 100)` 和 `[100, 200]` 元，覆盖了本例的全部金额。实际数据超出范围时，还要检查下溢和上溢计数。

```sql
SELECT * FROM dataframe.orders
USING statistic.hist WITH value_column='amount', edges='[0,100,200]'
INTO dataframe.order_hist;
```

**按门店看，有多少家平均每单满 100 元？** 给快速开始的查询加上 `INTO`，把每家门店的订单数和平均金额发布到 `dataframe.by_store`。

```sql
SELECT store, COUNT(*) AS order_count, AVG(amount) AS avg_amount
FROM dataframe.orders
GROUP BY store
INTO dataframe.by_store;
```

现在每行代表一家门店。把同一个算子的输入换成汇总表的 `avg_amount` 列，沿用原来的分箱边界。

```sql
SELECT * FROM dataframe.by_store
USING statistic.hist WITH value_column='avg_amount', edges='[0,100,200]'
INTO dataframe.store_hist;
```

查看两张直方图第二个区间的 `count` 和 `proportion`。3 笔订单中有 2 笔满 100 元，占约 **66.7%**。2 家门店中只有 A 店平均每单满 100 元，占 **50%**。门店 A 有两笔订单，在第一份统计中计两次，在第二份统计中只计一次。

### 如何衔接下一层分析

- **同一条 SQL** 可以用 `THEN` 串联输入输出兼容的算子，适合连续处理同一份数据。
- **多个任务**用 `INTO` 发布中间表，后续查询用 `FROM` 读取。这种方式允许从同一层分出多个问题，也可以只重算下游。图中的循环表示这个组合可以重复使用，每一层由相应的查询触发。
- **多实体输出**需要明确下游读取哪张表。例如，`npm.basic` 和 `explore.baseliner` 目前通过[已发布的周期指标](baseliner.md#从网络指标建立基线)分两次提交，不能直接用 `THEN` 串联。

## 通道与执行方式

[IChannel](../src/framework/interfaces/ichannel.h) 用类别和名称标识通道，描述数据结构，并约定资源如何打开和关闭。接入新来源时，按数据的交付方式选择具体的读写接口。

| 数据形态 | 核心接口 | 现有实现与用途 |
| --- | --- | --- |
| 有限表 | [IDataFrameChannel](../src/framework/interfaces/idataframe_channel.h) | [DataFrame](../src/framework/core/dataframe_channel.cpp) 读写一份表，适合导入 CSV、传递算子结果或保留中间表 |
| 数据库表 | [IDatabaseChannel](../src/framework/interfaces/idatabase_channel.h) | [数据库插件](../src/services/database/)提供查询、分批读取和写入，驱动处理各数据库方言与连接 |
| 按块读取的来源 | [IBlockStreamChannel](../src/framework/interfaces/iblock_stream_channel.h) | [PCAP](../src/channels/pcapfile/)、[网卡](../src/channels/netadapter/)和 [Kafka](../src/channels/kafka/) 按块返回数据，读取方区分暂时无数据、输入结束和取消 |
| Stream 通道 | [IStreamChannel](../src/framework/interfaces/istream_channel.h) | [Stream 服务](../src/services/stream/)管理通道，[流式算子](../src/framework/interfaces/istream_operator.h)处理批次，多条任务可通过中间通道形成有向无环图 |

**为什么实时采集也走批任务入口？** 调度器按通道接口选择入口。离线抓包读到文件末尾就结束，网卡持续产生报文，两者都通过块通道将数据交给 `npm.basic`，因而共用批任务入口。专用的 Stream 入口用于 Stream 通道的单条查询和任务组。选择规则见[任务类型与结束方式](sql-workflow.md#任务类型与结束方式)。

**何时能确定一个时间窗口的最终值？** 有限表读完后，所有窗口都可以结束。持续的 Kafka 事件没有这个终点，[窗口执行器](../src/services/scheduler/scheduler_stream_window.cpp)根据各分区的事件时间推进水位，封窗后把最终行发布到 Kafka。进度最慢的分区会影响所有分组的封窗时间，详见[水位如何决定封窗](kafka.md#水位如何决定封窗)。

## 服务与数据流

[默认原生配置](../config/deploy-single.yaml)将核心 C++ 插件放在 `all` 进程中。[探索服务](../src/services/visualization/)和基于 FastAPI 的 [Python Worker](../src/python/flowsql/worker.py)各自独立运行。图中标出主要调用关系和默认端口。

```mermaid
flowchart LR
    subgraph Core["all · 核心 C++ 进程"]
        Web["Web · 8081"] --> Routing["Gateway · 18800<br/>RouterAgency · 18803"]
        Routing --> TS["Task<br/>Scheduler"]
        TS --> Catalog["Catalog"]
        TS --> Bin["BinAddon"]
        TS --> Bridge["Bridge"]
    end
    Web -->|探索请求| View["visualization · 18910"]
    Catalog -.->|只读快照| View
    Bridge <-->|HTTP 和 Arrow IPC| Py["pyworker · 18900"]
```

[程序入口](../src/app/main.cpp)根据部署配置组织服务。Web 代理控制台发出的探索请求。探索服务可以直接查询数据库，也可以从 Catalog 获取 DataFrame 快照。Python Worker 专门运行标准和自定义 Python 算子。

### 控制请求

跨服务的任务提交、状态查询和停止请求使用 HTTP。[Gateway](../src/services/gateway/route_table.cpp) 按路径段选择最长匹配前缀，保留完整 URI 转发。[RouterAgency](../src/services/router/router_agency_plugin.cpp) 在目标进程按 HTTP 方法和路径精确分派，并定期向 Gateway 续期。过期路由会移除，`GET /gateway/routes` 可查看当前入口。

同一进程内，插件通过 [IQuerier](../src/common/iquerier.hpp) 按接口标识（IID）查找能力。例如，Task 获取 Scheduler 提供的[调度控制接口](../src/framework/interfaces/ischeduler_control_service.h)，无需依赖调度器的具体类。独立部署 Web 时，Task 和 Scheduler 仍在同一进程中。

选择请求地址时，先区分调用方。Web 对外路径由各功能单独映射，不能统一去掉 `/api` 推断内部地址。

| 调用方 | 使用的入口 | 接收方与边界 |
| --- | --- | --- |
| 工作台、业务客户端 | `POST /api/tasks/batch/execute` | Web 转到 `/tasks/batch/execute`，由 Task 管理任务记录和执行生命周期。`/scheduler/` 下的调度路由供部署内部使用。 |
| 字典与算子客户端 | `POST /api/semantics/v1/describe` | Web 转到 `/semantics/describe`。对外契约和[修订查询](data-semantics.md#按修订读取和保存说明)使用带版本的 Web 地址。 |
| 探索页面 | `/exploration/`、`/api/visualization/` | Web 直接代理到 `visualization_upstream`，无需向 Gateway 注册探索路由。 |
| 部署维护人员 | Gateway 上的 `GET /gateway/routes` | 检查注册前缀和服务地址。业务结果要通过目标服务的接口核对。 |

### 表数据如何跨进程

Apache Arrow 用列式数据和 Schema 表达一批记录。进程内的块通道交付 `RecordBatch`，跨进程时用 Arrow IPC 保存列类型、空值和数据。控制请求只需携带参数与数据引用，避免逐行传递整张输入表。

- **Python 算子**由 [Bridge](../src/services/bridge/python_operator_bridge.cpp) 将输入写成 Arrow IPC 文件，Worker 读取后把输出写回。Bridge 优先用共享内存目录 `/dev/shm`，可用空间不足时使用 `/tmp`。两个进程必须能通过相同路径访问文件。[基础 Compose](../docker-compose.yml)同时共享 IPC 命名空间和 `/tmp` 卷。
- **DataFrame 探索**由 [Catalog](../src/services/catalog/dataframe_transfer.cpp) 发布带有效期的只读快照，[探索进程](../src/services/visualization/dataframe_transfer.cpp)从共享目录读取。两端目录必须指向同一处。「重新绘图」沿用当前快照，「获取最新快照」才会重新读取源表。详见 [DataFrame 快照探索](exploration.md#dataframe-快照探索)。

## 接入插件与算子

接入新数据源或提供新服务时，扩展框架插件。在已有数据上增加分析方法时，编写算子即可。框架插件和可上传的 C++ 算子都使用 `.so`，两者的加载入口和生命周期不同。

### 框架插件与新通道

[加载器](../src/common/loader.hpp)通过 `pluginregist` 注册插件和接口。每批插件先全部完成 `Option()` 配置，再全部 `Load()`，最后才进入 `Start()`。启动时先准备基础能力，再启动任务运行时，最后开放对外入口。启动失败时按逆序停止已启动的插件，避免请求进入尚未就绪的服务。

- **增加服务**可参考 [Scheduler 注册代码](../src/services/scheduler/plugin_register.cpp)。[IPlugin](../src/common/iplugin.h) 管理生命周期，[IRouterHandle](../src/framework/interfaces/irouter_handle.h) 声明 HTTP 路由，供其他插件直接调用的接口单独注册 IID。
- **增加块数据来源**可参考 [PCAP 文件插件](../src/channels/pcapfile/)。[通道管理接口](../src/framework/interfaces/iblock_stream_manager.h)管理具名来源，[读取器工厂](../src/framework/interfaces/iblock_stream_reader.h)为每次读取创建独占实例。这样两个任务可以从同一份文件的开头分别读取，互不推进对方的游标。

停机时先停止接收请求，再等待任务及取消操作结束，最后释放依赖。宿主串行调用同一实例的生命周期方法，`Stop()`、`Unload()` 不得与该实例的业务调用并发。业务方法本身的并发保证由各接口定义。

| 需要的能力 | 接口及责任 |
| --- | --- |
| 读取原始抓包块 | [ICaptureBlockStreamReader](../src/framework/interfaces/icapture_block_stream_reader.h) 提供采集专用读取能力。抓包数据交给支持这种输入的算子。 |
| 确认消费进度 | [IBlockStreamAcknowledgement](../src/framework/interfaces/iblock_stream_acknowledgement.h) 是可选能力。处理及本次输出交付成功后才确认。`ReleaseBlock` 只释放资源。 |
| 读取指定修订的配置 | [IConfigChannelRegistry](../src/framework/interfaces/iconfig_channel_registry.h) 提供配置资源查找。任务绑定的修订决定实际使用的内容。 |
| 使用 Kafka 连接 | [IKafkaConnectionService](../src/framework/interfaces/ikafka_connection_service.h) 管理连接与客户会话，通道负责具体的消费或发布。 |
| 匹配流量标签、计算基线 | [IFlowLabelingProvider](../src/framework/interfaces/iflow_labeling.h) 提供匹配器，[IBaselineService](../src/framework/interfaces/ibaseline_service.h) 提供不同模型的任务实例。 |

### 为数据库中的托管结果提供元数据

生产者创建或更新输出后，通过数据库通道的 [IManagedDatasetRegistry](../src/framework/interfaces/imanaged_dataset.h) 一次提交生产者标识和已创建的关系名。登记按通道实例和物理目标隔离。文件位置和多进程配置见 [NPM 历史结果](npm.md#停止采集后查看历史结果)。

查询进程只需加载数据库插件和对应的只读元数据插件。后者按 `IID_MANAGED_DATASET_PROVIDER` 注册，`Producer()` 返回与登记一致的标识。每个标识只加载一次。插件、通道和结果遵循同一生命周期，先释放查询结果和结构，再卸载动态库。

例如，[零售报表测试插件](../src/tests/test_database/fixture_order_metadata.cpp) 用 `Candidate` 筛选候选表，再在 `Inspect` 中通过本次请求的只读查询回调查找销售目录。回调仅在核验期间有效。目录证明归属后，插件给出实体、关系角色、字典资源和可用的规范结构。未命中返回空说明，读取失败返回具体错误。已有声明无人核实、多个插件认领同一关系或结构已变更时，发现和单表查询都会报错。

字段字典沿用 `producer_metadata.dictionary_source` 指向已登记的作者契约。发现结果保留数据库原生类型和可空性。单表查询在 Arrow 结构的 `flowsql.producer`、`flowsql.entity`、`flowsql.role` 和 `flowsql.dictionary_resource` 中记录来源。只有能追溯到原字段的投影使用规范结构，连接和集合运算不推断单一来源。

### 为数据库结果提供发布进度

生产者能证明某个范围内的数据已完整提交、不会修订且仍可读取时，可以为[持续轮询](baseliner.md#何时可以持续轮询)提供发布进度。该能力可独立于托管元数据使用。参见[发布接口](../src/framework/interfaces/idatabase_published_source.h)、[NPM 适配器](../src/operators/npm_basic/npm_published_adapter.cpp)和[独立批次插件示例](../src/tests/test_baseliner_contract/fixture_published_dataset.cpp)。

1. 在数据库通道所在进程按 `IID_PUBLISHED_DATASET_PROVIDER` 注册提供者。用 `Bind` 匹配实际来源、库内关系与发布契约，返回任务独占、身份稳定的适配器。没有匹配或多方匹配时，通道拒绝读取。
2. 用传入的只读会话查询发布记录。`ReadProgress` 收到空位置时选择最新记录，指定位置时只核验该记录。返回代次、位置、按目标桶宽计算的可读区间 `[first_bucket, closed_before_bucket)` 以及适用的来源周期。位置失效或历史不足时返回具体错误。
3. 由适配器解释 `producer_scope`，为选定位置给出带类型的筛选条件、必读列和逐页核验函数。通道将条件与用户筛选取交集，沿用该只读会话分页。适配器应在聚合前核对每行的归属和发布依据。无法使用一致事务的后端还需明确保证所选范围不可变。读完后，即使结果为空，消费者也会按原位置复核发布依据。

### C++ 算子

从[可编译示例](../samples/cpp_operator/README.md)开始。`sample.row_count` 实现 [IOperator](../src/framework/interfaces/ioperator.h)，接收有限表并输出行列数。需要跨批次维护状态时，可以参考 [NPM](../src/operators/npm_basic/npm_basic_operator.h) 如何用 [IBlockTransformOperator](../src/framework/interfaces/iblock_transform_operator.h) 为每个任务创建独立的处理实例。

[BinAddon](../src/services/binaddon/) 按[算子插件 ABI](../src/framework/interfaces/cpp_operator_plugin_abi.h)读取算子描述、创建和销毁对应的接口实例。同一动态库可导出多个算子。宿主卸载库之前须释放相关任务、算子实例以及它们产生的 Arrow 结果和 Schema。导出函数和构建选项见[示例源码](../samples/cpp_operator/plugin_exports.cpp)和[构建说明](../samples/cpp_operator/README.md#编译)。

每个算子库导出五个必需符号。`flowsql_abi_version` 声明 ABI，`flowsql_operator_count` 和 `flowsql_describe_operator` 枚举算子，`flowsql_create_operator_capability` 和 `flowsql_destroy_operator_capability` 配对管理实例。可选的 `flowsql_operator_data_contract` 按算子索引提供数据契约。

#### 声明块算子的执行与恢复策略

多实体算子在提供 `IBlockTransformOperator` 的同一对象上实现[执行策略接口](../src/framework/interfaces/iblock_transform_execution_policy.h)。`DescribeExecution` 接收精确来源、`WITH` 参数、输入是否持续及目标是否托管。分析 SQL、保存长期任务和启动时都会查询声明。这里只解析配置，不创建任务、读取数据或打开写入器。

- `requires_async` 要求异步提交，`continuous` 表示执行会持续运行。有限任务也可以要求异步。必须写入托管数据库时设置 `requires_managed`。
- 选定前台实体后返回其 Arrow `foreground_schema`，用 `allow_projection` 和 `allow_filter` 分别授权选列和结果过滤。启动时实际结构须与声明一致。托管输出未选前台时仅允许 `SELECT *`，不能加算子阶段的 `WHERE`。普通单表算子沿用自身输出契约。
- 实时采集需隔离新旧运行时，实现[独立运行核验](../src/framework/interfaces/iisolated_run_recovery.h)。托管结果提供 `output=isolated_run`、`run_id` 和核验依据。`InspectRun` 只读核实原运行，返回原标识与原因，无法证明时返回空标识。需要从已发布代次续算的算子实现[检查点核验](../src/framework/interfaces/icheckpoint_recovery.h)。

调度器还会检查来源、插件修订、配置和交付状态。任一项无法确认时，[长期任务](durable-tasks.md#核对恢复结果)保留待核对原因，停止意愿优先。插件需按当前接口头文件编译并重新激活。

### Python 算子

要找出首页 CSV 中金额最高的一笔订单，可以把下面的代码保存为 `largest_order.py`，在「算子管理」上传并激活 `demo.largest_order`。普通自定义算子的 `work()` 接收 Polars DataFrame，可以返回 Polars DataFrame 或 PyArrow Table。

```python
from flowsql import OperatorBase, register_operator


@register_operator(category="demo", name="largest_order", description="取金额最高的一笔订单")
class LargestOrder(OperatorBase):
    def work(self, df_in):
        return df_in.sort("amount", descending=True).head(1)
```

在工作台运行 `SELECT * FROM dataframe.orders USING demo.largest_order;`，会得到 `ts=300000`、`store=A`、`amount=180` 这一行。算子名称由装饰器中的 `category` 和 `name` 决定。接口定义见 [OperatorBase](../src/python/flowsql/operator_base.py)，发现与加载逻辑见 [OperatorRegistry](../src/python/flowsql/operator_registry.py)。

### 上传与激活

在「算子管理」上传后先看详情，核对实际注册的名称，再激活并从 SQL 调用。程序接入可用 `GET /api/operators/list?type=python` 查询目录，上传使用 `POST /api/operators/upload`。`POST /api/operators/activate`、同前缀下的 `deactivate`、`detail` 等操作按以下对象定位。

| 类型 | 操作对象 | 修改方式 |
| --- | --- | --- |
| 内置 | `name` 为 `category.name` | 随程序发布，可管理启用状态。 |
| Python | `name` 为 `category.name` | 自定义 `.py` 通过 Worker 加载。仅对可编辑对象使用 `update`，标准算子随 Worker 发布。 |
| C++ | `type` 为 `cpp`，使用目录返回的 `plugin_id` | 按 `.so` 整库管理。库内多个算子共享激活状态。代码变化后重新编译并上传，切换前核对受影响的任务。 |

### 输入契约与分析结果

- **输入检查**依赖[算子数据契约](../config/semantics/examples/operator-contract-passthrough.json)，用于核对输入列、类型和参数。Catalog 管理算子目录，[配置插件](../src/channels/config/config_channel_control.cpp)提供契约注册和查询接口。自行组合调度服务时，需保留 `libflowsql_config_channel.so`，以便 Bridge 注册标准 Python 算子的契约。
- **分析结果**可以包含供后续计算使用的主表，以及供结果页查看的附属表、计算依据和预设图表。两种语言的接入方式见 [C++ 分析输出接口](../src/framework/interfaces/ioperator_analysis_output.h)和 [Python 的 `publish_analysis` 示例](../src/tests/test_bridge/test_operator_registry.py)。

例如要把各门店均价交给下游，同时保留金额最高的一笔订单供人核对，可上传以下独立的 `store_mean.py`，激活后运行 `SELECT * FROM dataframe.orders USING demo.store_mean;`。

```python
import polars as pl
from flowsql import OperatorBase, publish_analysis, register_operator


@register_operator(category="demo", name="store_mean", description="门店平均订单金额")
class StoreMean(OperatorBase):
    def work(self, df_in):
        means = df_in.group_by("store").agg(pl.col("amount").mean()).sort("store")
        publish_analysis(
            auxiliary={"largest": df_in.sort("amount", descending=True).head(1)},
            basis={"measure": "各门店订单金额的算术平均值"},
            views=[{"view_id": "by_store", "kind": "bar", "dataset_id": "primary",
                    "mapping": {"x": "f0", "y": "f1"}}],
        )
        return means
```

`return` 决定主表，`THEN` 和 `INTO` 只接收这张表。图表按列位置把 `f0` 映射到门店，`f1` 映射到均价。改变列顺序时需同步修改映射。附属表 `largest` 从[任务结果](sql-workflow.md#任务结果与图表)读取。

一次 `work()` 最多调用一次 `publish_analysis`。附属表最多 32 张，标识不能占用 `primary`，计算依据与视图声明合计最多 1 MiB。C++ 执行实例在 `Work` 成功后、释放前由宿主调用一次 `CollectAnalysisOutput`。两种语言的视图字段都应符合[结果契约](../config/task-results/api.schema.json)。

## 部署组合

- [默认原生配置](../config/deploy-single.yaml)由 `./start.sh` 加载，适合在本机开发和运行上面的示例。环境要求见[源码构建](building.md)。
- [Guardian 多进程配置](../config/deploy-multi.yaml)拆分 Gateway、Web、Scheduler 和 Worker。Web 有独立的路由端口 `18802`。需要探索时另配[探索服务](../config/deploy-visualization.yaml)及 Web 上游。
- [基础 Compose](../docker-compose.yml)用同一镜像运行上述四个角色，可叠加[数据库](../docker-compose.databases.yml)和[探索服务](../docker-compose.exploration.yml)。
- [智能诊断](diagnosis.md#服务与权限)按需部署。[受控数据](../src/services/data_access/)、[证据与报告](../src/services/diagnosis_artifacts/)和[工作台](../src/services/diagnosis_workspace/)使用框架插件。[专用 Agent](../src/diagnosis_agent/) 和 [MCP 服务](../src/mcp/) 各自独立运行，权限由诊断服务单独配置。
