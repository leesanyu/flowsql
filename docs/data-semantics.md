# 通道与算子管理

通道说明回答「一行代表什么、字段用什么单位」，算子说明回答「能接收什么输入、会产生什么结果」。两者让分析人员在写 [SQL](sql-workflow.md) 之前检查口径，也让阅读历史结果的人知道当时采用了哪份定义。

## Web 控制台

「通道管理」按数据类型列出已登记的对象，「算子管理」按内置、Python、C++ 分类。分类计数覆盖全部分页，`—` 表示尚未取得数量。搜索和筛选只影响当前列表。

| 对象 | 可以管理的内容 | 数据读取边界 |
| --- | --- | --- |
| DataFrame 与 CSV | 导入、预览、重命名、删除和字段说明 | 重启后按需加载 CSV。首次预览、查看未加载对象的字典、SQL 读取或获取快照会触发加载。 |
| 数据库 | SQLite、MySQL、PostgreSQL、ClickHouse 连接、表与公开视图 | 「浏览」按表查看结构，进入「数据预览」才读取业务行。 |
| 文件与持续来源 | 上传 PCAP/PCAPNG，管理 [网卡](netadapter.md)、Stream 和 [Kafka](kafka.md) 通道 | 已保存配置只说明对象已登记。设备权限、消费和发布能力取决于实际运行环境。 |
| 配置资源 | 发布 JSON、YAML 或 XML，查看原文和历史修订 | 任务以 `config.<name>@<revision>` 绑定不可变版本。配置资源供算子引用，不作为普通表或秘密存储。 |

常用操作在对象所在行，历史、技术详情和部分删除操作在「更多」中。失败时可从相关对象查看原因并重试。控制台、探索、诊断和报告支持明暗主题，关闭辅助窗口后可继续当前编辑或阅读。

## 字段说明与数据字典

数据说明可附在命名 DataFrame、具体数据库表或视图，以及 Kafka 结构化 `source` 或 `both` 通道上。名称、类型、可空性来自实际来源。人工说明可补充对象用途、行含义、字段角色、单位、取值范围和使用限制，不能改变底层数据类型。

| 容易混淆的含义 | 声明后的作用 |
| --- | --- |
| 时间点与时长 | Unix 时间戳标明秒、毫秒、微秒或纳秒。原生日期时间保留已有时区。时长只使用单位，不绑定纪元或时区。 |
| 身份与关联 | 单字段或联合字段可指向明确对象和字段。关联说明帮助判断能否比较，不会自动执行 JOIN。 |
| 数量与状态 | 零行表仍有结构。尚未加载、加载失败、未知和不适用分别显示。缺少说明时仍能查看已知结构。 |
| 指标与来源 | [NPM 托管表](npm.md#完整分析与入库字段字典)自带领域说明。静态定义解释字段，运行依据解释该批结果实际使用的来源和参数。 |

需要跨对象统一定义时，高级维护页 `/semantics` 支持标准、字典、来源绑定、历史修订、引用范围和 JSON/YAML 交换。保存定义与应用到指定对象是独立操作。版本冲突会保留草稿，已固定的历史引用不会随新定义变化。

默认原生部署把配置和说明存放在 `build/output/meta/flowsql_meta.db` 中。备份时应保留完整数据库和对应的数据源配置。

## 算子说明与输入检查

算子详情展示用途、输入、参数、输出、使用限制和调用示例。多实体算子会标明每种输出的条件和行含义。作者声明与本地补充分开保存，后者不能改写实际执行契约。

- **内置算子**由框架提供，在目录中按名称管理激活状态。
- **Python 算子**可维护自定义源码与说明。[11 个标准统计算子](exploration.md#标准统计与探索算子)由 Worker 随包注册，首次发现自动激活，源码只读。停用后重启仍保留这一选择。
- **C++ 算子**随 `.so` 插件上传和激活。一个插件可以包含多个算子，说明按具体算子查看。运行还要求执行节点已加载对应的依赖插件。

输入检查可对照 DataFrame、明确的数据库表或结构化 Kafka 来源，结合参数及可选输出目标给出 `compatible`、`incompatible` 或 `undetermined`。信息不足时应核对真实结构。检查只比较已声明的契约，不验证数据质量、认证或写入权限。

## 在查询和图表中核对口径

SQL 工作台支持单条只读 `DESC`。例如，导入[快速开始的订单 CSV](../README.md#查询第一份-csv) 后，可以分别查看订单表和直方图算子的说明。每次执行一条，对象名以实际目录为准。

```sql
DESC CHANNEL dataframe.orders;
```

```sql
DESC OPERATOR statistic.hist;
```

对于数据库通道，还要指定具体表。例如，查看 [SQL 示例](sql-workflow.md#查询示例)中 `sqlite.work` 的 `samples` 表。

```sql
DESC CHANNEL sqlite.work TABLE samples;
```

说明在独立的 JSON 窗口中展示，可复制或下载。`DESC` 不创建任务，也不会加载未读取的 CSV。结果列按位置区分，同名列不会合并，别名保留来源身份。聚合列附有函数、分组和空值规则。无法确定来源的表达式保留未知状态。

[数据探索](exploration.md)中的字段说明和图表口径对应实际选择的字段及计算方式。SQL 历史快照保存执行时的依据，修改说明只会影响后续查询。

## 程序接口

| Web 入口 | 返回信息 |
| --- | --- |
| `GET /api/channels/dataframe` | DataFrame 目录和加载状态。未加载对象的行数和结构可为 NULL。 |
| `POST /api/channels/database/query`、`POST /api/channels/stream/query` | 数据库连接和流通道实例。`/api/channels/stream/definitions/query` 提供可创建类型的定义。 |
| `GET /api/operators/list?type=python` | 指定分类下的算子，类型还可选 `builtin` 或 `cpp`。 |
| `POST /api/semantics/v1/describe` | 来源或算子说明。算子默认使用 `usage` 视图，`full` 提供完整契约。 |
| `POST /api/semantics/v1/describe-sql` | 与工作台 `DESC` 相同的说明。 |
| `POST /api/semantics/v1/operators/check` | 显式检查输入、参数与目标的兼容性。 |

## 从查看说明到执行查询

在仓库根目录运行[示例客户端](../examples/metadata_description/client.py)。默认只读取目录和说明。使用 [README 的订单数据](../README.md#查询第一份-csv)时，先在通道管理中预览 `orders`，确保来源结构已知。

```bash
python3 examples/metadata_description/client.py --web-url http://127.0.0.1:8081 --input orders
```

要自行接入，向 `POST /api/semantics/v1/describe` 提交 `{"target":{"kind":"operator","name":"builtin.passthrough"}}` 查看用法。再向 `POST /api/semantics/v1/operators/check` 提交实际输入、参数和目标。例如，检查能否把订单原样复制到另一张表。

```json
{
  "operator": {"category": "builtin", "name": "passthrough"},
  "parameters": {},
  "inputs": [{"input_index": 0, "locator": {"kind": "dataframe", "name": "orders"}}],
  "output_locator": {"kind": "dataframe", "name": "orders_copy"}
}
```

`data.check.state` 为 `compatible` 表示已知条件匹配，`incompatible` 表示存在冲突，`undetermined` 表示信息不足。预检不运行算法，也不保证目标一定写入成功。确认已激活 `builtin.passthrough` 且 `orders_copy` 尚不存在后，可显式运行下面的命令。示例会核对输入、解析详情、预检并在无明确冲突时提交同步任务，再按结果中的 `use_ref` 追查本次使用的契约和字典。

```bash
python3 examples/metadata_description/client.py --web-url http://127.0.0.1:8081 \
  --input orders --output orders_copy --execute
```

## 按修订读取和保存说明

下表操作均在 `/api/semantics/v1/` 下使用 POST JSON。成功读取 `data`，失败检查 `error.code`、`message`、`field_path` 和 `details`。同名对象的当前说明可能已经变化，复核历史任务应沿用结果保存的精确引用。

| 目的 | 操作与约束 |
| --- | --- |
| 取回原始定义 | 向 `POST /api/semantics/v1/resolve` 传 `exact_reference`。只需字段时用 `view="fields"`，可用 `field_ids` 选择字段，用 `cursor` 继续读取。查看单项算子规则时，用 `describe` 返回的同一条 `details[]` 中的引用和 `resource_pointer`，指定 `view="resource"`。 |
| 编辑本地说明 | `channels/save-description` 提交 `locator`、读取时的 `basis` 和 `editor_changes`。`operators/save-description` 按名称、组件修订和原说明引用保存 `notes`，不会替换算子作者的契约。 |
| 查看变化及影响 | `history` 按修订号倒序列出同一 `kind`、`name` 的历史。`references` 查询指定修订被哪些当前或历史对象引用。 |
| 导入并发布 | `export` 按精确引用与格式导出，`import` 解析为待保存文档。核对后调用 `save`，提交 `kind`、`name`、`document` 和 `expected_current_revision`。若已有新修订，先读取并核对差异。 |
| 将字典绑定到来源 | `channels/preview` 比较实时结构和候选映射，`channels/check` 核对现有绑定。确认字段重命名、删除等差异后，`channels/apply` 重新核验来源与绑定修订并保存。预览本身不会写入。 |

对接时可直接查阅 [OpenAPI](../config/semantics/openapi.json)、[请求与响应](../config/semantics/api.schema.json)、[语义文档](../config/semantics/documents.schema.json)和[算子数据契约](../config/semantics/operator-contract.schema.json)。
