# 时间序列基线分析与预测

`explore.baseliner` 用历史观测估计当前时段的正常范围，并给出未来时段的预测。例如，一家餐厅午间的订单量通常高于下午。把今天中午的订单量与历史午间的预期区间比较，有助于区分日常高峰和值得调查的变化。

[模型选择](#模型选择) · [从网络指标建立基线](#从网络指标建立基线) · [评估与预测](#如何阅读评估与预测) · [结果保存与恢复](#结果保存与恢复)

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
