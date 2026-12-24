# 时间序列基线分析与预测

`explore.baseliner` 用历史观测估计当前时段的正常范围，并给出未来时段的预测。例如，一家餐厅午间的订单量通常高于下午。把今天中午的订单量与历史午间的预期区间比较，有助于区分日常高峰和值得调查的变化。

[模型选择](#模型选择) · [输入与配置](#输入与配置) · [从网络指标建立基线](#从网络指标建立基线) · [评估与预测](#如何阅读评估与预测) · [结果保存与恢复](#结果保存与恢复) · [索引建议](#数据库输入表的索引建议)

## 模型选择

| 模型 | 适用问题 | 统计口径 |
| --- | --- | --- |
| Value | 一条产线每小时的产量是否偏低？ | 按时间桶和业务身份汇总数值 |
| Ratio | 订单取消率是否上升？ | 先分别汇总分子与分母再求比值，避免小样本与大样本权重相同 |
| Relation | 同一地区各门店的订单量分布是否发生变化？ | 结合组内分布评估，提供分项结果，托管出口还可保存融合结果 |

同一任务可以声明多种指标。`series_keys` 区分独立建模的业务对象，时间桶宽度和时区决定比较范围，去重键决定哪些输入属于同一事实。

## 输入与配置

来源可以是已登记的 DataFrame、SQLite、MySQL、PostgreSQL 或 ClickHouse 表。DataFrame 使用有限快照，业务表应选取一致快照或固定的不可变范围。ClickHouse 适用于已完成运行或能保证数据不再变化的范围。

执行节点需要 [Baseline 插件](../src/plugins/baseline/README.md)，算子目录需已激活 `libflowsql_baseliner.so`。配置可通过 `WITH config='config.<name>@<revision>'` 引用已发布版本，也可通过 `WITH parameters='…'` 提供 JSON，二者选一。单表或 DataFrame 可用 `dataset`，两段数据库来源使用 `datasets`。

例如，已登记的 `dataframe.series` 包含业务身份、时间桶和数值，`config.series_baseline@1` 描述了这些列。以下查询同时保留评估与预测、最终模型参数。带完整输入及参数的例子见 [SQL 基线示例](sql-workflow.md#e04独立快照的评估预测与模型)。

```sql
SELECT * FROM dataframe.series
USING explore.baseliner
WITH config='config.series_baseline@1', model_output='dataframe.final_models'
INTO dataframe.predictions;
```

### 选择数据范围和去重方式

| 设置 | 怎么选 |
| --- | --- |
| `clock` 与 `bucket` | `bucket_seconds` 定义桶宽，`timezone` 定义日历时区。时间列要求 `int64`，单位为 `bucket_id`、`s`、`ms`、`us` 或 `ns`。桶编号已经分桶，不能当成 Unix 秒 |
| `scope` | `begin_bucket` 和 `end_bucket` 成对给出，左闭右开。DataFrame 默认分析整个快照。数据库快照用已完成运行 `npm_completed`、一致快照 `consistent_snapshot` 或不可变范围 `immutable_range`，须限定运行或范围。[持续轮询](#何时可以持续轮询)用 `contract` 和 `producer_scope` 指定发布范围 |
| `series_keys` | 决定分别建模的对象，例如每条链路一个模型。多个事实可以属于同一对象的同一桶 |
| `deduplicate.keys` | 标识一条输入事实。`on_duplicate=require_equal` 要求相同身份的重复事实内容一致。仅按链路去重会把不同时段的数据混在一起 |
| `row_semantics` | 默认 `immutable`。轮询只接受不可变事实。有限快照中，同一事实会修订时使用 `latest_revision` 并声明 `uint64` 的 `revision_column`。NPM 有限快照的周期增量使用 `npm_period_increment`，把运行、会话和修订都纳入去重键 |

字段类型要与源表相符。`read_policy.page_rows` 限制每页行数，`max_pending_bytes` 约束排序、转换和待输出数据的内存使用。减小页大小不能消除 DataFrame 整份快照排序的开销。

## 从网络指标建立基线

[NPM](npm.md#保存所有实体并查询) 的 Basic 周期结果能回答「这一分钟传输了多少字节」。基线分析再回答「这比这个时段的正常流量高多少」。两个任务通过已发布的结果衔接。

| 选择 | 原因 |
| --- | --- |
| 指定 `run_id` 和对应地址族的 `npm_basic_ipv4_history` 或 `npm_basic_ipv6_history` | 隔离不同运行，保留建模所需的各个周期。只看最新或最终记录会丢失中间变化。 |
| 使用 `period_complete=true` 和 `interval_wire_bytes_total` 等增量 | 累计值反复相加会放大流量，未满周期的尾部也会扭曲比较。 |
| 以观测域等业务键汇总，按会话身份和修订去重 | 同一观测域可能包含多条会话，同一会话也会发布多次快照。 |
| 让基线桶宽为统计周期的正整数倍 | 例如每 15 秒发布一次完整增量，按分钟汇总时每分钟覆盖四个周期。 |

以下示例假设 `config.link_baseline@1` 已定义数据库来源、运行范围和指标，并将结果托管到 `mysql.baseline`。

```sql
SELECT * FROM mysql.npm
USING explore.baseliner WITH config='config.link_baseline@1'
INTO mysql.baseline;
```

<details>
<summary>查看上述配置的完整 JSON，按分钟汇总一次已完成运行的 IPv4 字节增量</summary>

将 `completed-run-id` 替换为实际运行标识，核对 `source` 与 SQL 的 `FROM` 相同。示例假定 NPM 周期为 15 秒或 30 秒。向「配置资源」发布 JSON 后，将查询中的 `config.link_baseline@1` 换成返回的精确引用。也可以把 JSON 作为 `parameters` 直接传入，省略 `config`。

```json
{
  "schema_version": 1,
  "task_key": "link-byte-baseline",
  "source": "mysql.npm",
  "mode": "snapshot",
  "clock": {"bucket_seconds": 60, "timezone": "Asia/Shanghai"},
  "calendar": {"calendar_id": "cn-holiday", "calendar_version": "2026.1"},
  "forecast": {"horizon_buckets": 2},
  "read_policy": {"page_rows": 4096, "max_pending_bytes": 16777216},
  "persistence": {"checkpoint_every_buckets": 7, "retain_generations": 2, "restore": "if_exists"},
  "datasets": [{
    "id": "link",
    "table": "npm_basic_ipv4_history",
    "fields": {
      "__npm_run_id": "utf8", "session_id": "uint64", "revision": "uint64",
      "observation_domain_id": "uint64", "period_start_ns": "int64", "period_end_ns": "int64",
      "period_complete": "boolean", "interval_wire_bytes_total": "uint64"
    },
    "scope": {"run_ids": ["completed-run-id"]},
    "series_keys": ["observation_domain_id"],
    "row_semantics": "npm_period_increment",
    "deduplicate": {"keys": ["__npm_run_id", "session_id", "revision"], "on_duplicate": "require_equal"},
    "bucket": {"column": "period_start_ns", "unit": "ns"},
    "filter": [{"column": "period_complete", "op": "eq", "value": true}],
    "metrics": [{
      "id": "bytes", "kind": "value", "column": "interval_wire_bytes_total",
      "aggregate": "sum", "feature_type": "value_basic", "profile": "default"
    }]
  }]
}
```

</details>

## 如何阅读评估与预测

- **评估 `evaluation`** 将当前桶的 `observed` 与更新前模型给出的 `expected`、`lower`、`upper` 比较。`score` 反映偏离程度。冷启动时观测值仍在，缺少有效预期的字段为 NULL。可评估、可学习和 `can_alert` 分别表示不同条件。
- **预测 `forecast`** 面向未来的 `target_bucket`，因此没有实际观测值。`issued_after_bucket` 说明预测发布的时点，`model_basis_id` 标识使用的模型。同一未来时段可能有多次预测，比较准确性时需固定发布时间。
- **模型参数**记录正常结束时各序列的模型种类、成熟度和参数。它们反映最终状态，历史预测应以各自引用的模型依据为准。最终参数文件不包含完整恢复进度。

## 结果保存与恢复

| 出口 | 可用能力 |
| --- | --- |
| 两段数据库目标，如 `mysql.baseline` | SQLite、MySQL、PostgreSQL 托管模型检查点、消费位置和结果，同一代原子发布。支持恢复、关系融合和维护结果。 |
| 三段表名或 DataFrame | 有限快照分析，保存评估和预测。数据库限 SQLite、MySQL、PostgreSQL。可通过 `model_output` 另存最终模型参数。 |

托管任务按相同 `task_key` 与相容配置恢复。`require` 要求已有模型，`if_exists` 在已有模型时恢复，`fresh` 用于新的任务身份。持续读取还要求来源提供已提交位置、不可变前缀和时间桶闭合依据。一次有限抓包入库本身不提供持续进度。

指定结果表和模型表在同一实际数据库时可以共同提交。跨库或混合 DataFrame 出口分别提交，任务失败时仍可能有已保存的结果。`results_output` 和 `model_output` 分别给出目标、状态与确认行数。`unknown` 表示提交结果不确定，重试前应先核对已有记录。

### 何时可以持续轮询

`mode=snapshot` 读完约定范围后结束。`mode=poll` 通过[异步 Batch](sql-workflow.md#任务类型与结束方式)运行，需要两段托管出口。每个数据集必须能提供同一代来源身份、已提交位置、已关闭时间桶和仍可读取的历史范围。仅有时间戳列、不断插入新行或读到一次空结果，都无法证明前面时段的数据已经到齐。

当前内置的 `npm.basic` 发布契约支持 SQLite、MySQL、PostgreSQL 和 ClickHouse 中有发布记录的 IPv4、IPv6 历史关系。执行进程需加载 `libflowsql_npm_metadata.so`。输入无需登记为托管数据集。非网络指标也可使用 PostgreSQL [门店结算生产者](retail-metrics.md)，加载 `libflowsql_retail_metrics.so` 并选择 `retail.settled` 契约。仅有普通表或窗口写入成功记录时，请使用有限快照。

将[上面的网络指标示例](#从网络指标建立基线)用于持续轮询时，按以下步骤调整配置。

1. 为持续任务指定独立的 `task_key`，设置 `"mode": "poll"`。把数据集的整个 `scope` 换成下面的对象，填入一个实际发布进度的运行 ID。轮询不接受快照的 `run_ids` 和 `consistency`。
2. 删除 `row_semantics` 以使用默认值 `immutable`。保留以纳秒表示的 `period_start_ns`、运行与会话及修订组成的去重键，以及 `interval_` 增量指标。
3. 发布配置并在 SQL 中引用新修订。按异步 Batch 提交，继续使用两段数据库目标。

```json
{"contract": "npm.basic", "producer_scope": "your-run-id"}
```

每次轮询只读取尚未消费、仍保留且已完整发布的桶。可在 `scope` 中同时添加 `begin_bucket` 和 `end_bucket`，只处理指定的左闭右开区间。用户筛选只能进一步缩小范围。以 15 秒周期汇总 60 秒桶时，前三个周期完成后仍需等待第四个周期。整个桶已发布但没有匹配行时，复核发布记录后可以确认该桶。

恢复时保留原 `task_key` 和来源实例标识 `dataset_instance_id`。持久化数据库通道会保存此标识。发布位置由生产者解释，任务会核对来源、实际关系、契约、适配器、范围和桶宽，再核验原代次及精确位置。更换绑定、历史被清理或发布记录失效时任务会报错。先核对数据保留情况和原配置，更换 `task_key` 会从头建立模型。

- `persistence.checkpoint_every_buckets` 和 `checkpoint_interval_ms` 控制发布频率。检查点保存模型与消费进度，单独导出的模型参数无法替代检查点。
- 没有新发布时继续等待。正常停止会唤醒读取并提交尾批。核验失败或取消时，未确认的范围不会推进消费位置，已发布的结果仍保留。重新启动[长期任务](durable-tasks.md)时，新运行记录和基线模型的恢复身份相互独立。
- 结果、模型与来源不能指向同一实际对象。`staged` 表示暂存，`committed` 才计入 `rows_written`。托管结果已经发布后，即使另行导出模型失败，也应先按已发布代次核对，避免误判为全部失败。

## 数据库输入表的索引建议

大表分析会按时间范围筛选，并按时间、去重键及适用的修订列排序分页。输入索引由源库维护。先用 `EXPLAIN` 核对实际查询是否反复全表扫描或排序，再决定是否建索引。

- SQLite、MySQL、PostgreSQL 可先评估等值过滤列、时间列、其余去重列、修订列的复合索引。例如单次 NPM 运行可评估 `(__npm_run_id, period_start_ns, session_id, revision)` 对底层表的作用。多运行、字符串排序和 `latest_revision` 窗口查询仍需检查实际计划。
- ClickHouse 按运行和时间范围检查 MergeTree 排序键前缀与分区裁剪。DataFrame 快照不使用数据库索引。
- 托管结果表由算子维护 `(task_key, published_generation)` 索引。首次为大表建索引时要计入 `persistence.operation_timeout_ms`（默认 5,000 毫秒），并保持 `renew_ms + operation_timeout_ms < lease_ms`。这些设置不改变输入数据的完整性要求。
