# 门店结算指标持续基线

PostgreSQL 中已完成结算的门店销售明细可以持续进入 `explore.baseliner`。每家门店每分钟形成一个销售额观测；新结算只处理新增完整桶，重启沿用原任务的模型和消费位置。这条链路使用 `retail.settled` 发布契约，无需加载 NPM 或登记输入的托管元数据。

## 准备执行节点与数据库

1. 从仓库根目录构建：`cmake -B build src`，然后 `cmake --build build --target flowsql_retail_metrics flowsql_baseline flowsql_baseliner -j$(nproc)`。产物在 `build/output/`。
2. 在既有执行节点合并[插件配置片段](../config/retail_metrics/deploy.example.yaml)，加载适配器和 Baseline 服务，保留数据库、Scheduler、配置、算子目录等现有服务。在算子管理中上传并激活 `libflowsql_baseliner.so`，提供 `explore.baseliner`。该片段用于合并，不是独立启动配置。
3. 登记 `postgres.retail` 输入和 `postgres.baseline` 托管出口。两者使用独立的实际数据库，输入保留同一个非空 `dataset_instance_id`。连接信息沿用现有私有配置，重启时保留通道配置、模型库和任务身份。
4. 在输入库的 `public` 安装[生产者 SQL](../config/retail_metrics/producer.sql)。例如在已通过私有 libpq 配置连接到输入库的终端执行：

```bash
psql -X --set=ON_ERROR_STOP=on --file=config/retail_metrics/producer.sql
```

生产者需要建表、触发器、函数和事务写入权限；消费账号需要读取输入关系与发布依据；托管出口需要建表和事务读写权限。输入只支持此 PostgreSQL 表结构及一分钟桶，不能把任意业务表直接标为 `retail.settled`。

## 构造并发布门店数据

以下语句在输入库执行一次，构造两家门店、42 个分钟桶，每店每桶两条销售明细。它使用相对桶号演示；真实数据用 `floor(Unix 时间秒 / 60)`，并按实际数据选择时区和日历。

```sql
BEGIN;
INSERT INTO retail_metric_scopes
VALUES ('store-demo', 'store-demo-epoch', 60000000000, 0, 0, 0);
INSERT INTO retail_sales_facts
SELECT 'store-demo', t, s, k, CASE WHEN k=1 THEN 60+s+(t%3) ELSE 40 END
FROM generate_series(0,41) t
CROSS JOIN generate_series(1,2) s CROSS JOIN generate_series(1,2) k;
INSERT INTO retail_metric_buckets
SELECT 'store-demo', t, 4, 'complete' FROM generate_series(0,41) t;
SELECT retail_publish('store-demo', 1, 40);
COMMIT;
```

此时事实表已有桶 40、41，但可消费范围只有 `[0,40)`。`scope_id` 区分独立结算范围；另一范围即使具有相同门店、桶号和发布位置，也不会混入本任务。

`retail_publish` 在同一事务锁定结算范围，核对新增范围的每桶均为 `complete` 且明细数等于 `row_count`，再一起推进发布记录和闭合边界。只有明细写完还不足以发布。写入器也锁定相同范围，因此发布与明细写入串行；已关闭桶的明细和完成记录禁止增删改。金额须为有限非负数，业务键不能为空。

## 提交任务并核对增量

将[完整基线配置](../config/retail_metrics/baseliner.example.json)发布为配置资源；把下列引用替换为实际返回的精确引用。配置的 `source` 必须与 SQL 来源一致，`producer_scope` 使用刚创建的 `store-demo`。通过 SQL 工作台或[异步 Batch 接口](sql-workflow.md#任务类型与结束方式)提交：

```sql
SELECT * FROM postgres.retail
USING explore.baseliner WITH config='config.store_baseline@1'
INTO postgres.baseline;
```

首次发布后再启动消费者。任务持续等待新发布，不会在一次读完后结束。第一轮得到 80 个销售额观测，桶 40 尚未进入模型；重复轮询不增加评估。随后在输入库执行：

```sql
SELECT retail_publish('store-demo', 2, 42);
```

只新增桶 40、41 的四个观测：102、103、103、104。最终 84 条评估的销售额合计为 8610。可在出口库核对：

```sql
SELECT COUNT(*), SUM(observed)
FROM baseline_results
WHERE task_key='store-minute-baseline' AND result_kind='evaluation';
SELECT generation, dataset_id, committed_position, closed_before_bucket
FROM baseline_source_positions
WHERE task_key='store-minute-baseline' ORDER BY generation DESC, dataset_id;
```

最新位置为 `settlement/2`，闭合边界为 42。结果、模型和来源位置在同一代联合提交；旧代可能保留，检查位置时查看最新代。预测的含义、冷启动和缺失值见[基线结果说明](baseliner.md#如何阅读评估与预测)。这个短示例用于验证消费与恢复，不用于证明预测质量；没有事实的桶不自动补零。

## 恢复与定位拒绝原因

正常停止后，以相同 `task_key`、配置、来源实例和托管出口重新启动。任务核验原代次、精确历史位置、仍保留的桶及适配器身份后续读。新增发布不能改变已关闭事实。适配器标识默认 `retail.settled`，更改插件配置中的标识会使已有检查点拒绝恢复。

| 现象 | 核对对象 |
| --- | --- |
| `publication retention gap` 或位置不在保留历史 | 是否已清理模型尚需读取的桶，范围的 `first_bucket` 是否越过消费位置 |
| `publication epoch changed` | 原 `scope_id` 的数据是否被替换或换代 |
| `publication missing or ambiguous` | 最新发布和原精确位置的记录是否仍在 |
| `publication incomplete or revoked` | 发布记录是否为 `pending` 或 `revoked` |
| 绑定变化或配置不相容 | 来源实例、表、结算范围、桶宽、适配器身份和原配置是否相同 |

拒绝恢复时不会自动从头重算。核对原发布记录和数据，再决定修复来源或建立新任务；新 `task_key` 会重新建模。这份生产者保留已关闭事实和历史发布，不提供历史修订、自动清理或跨代迁移功能；不要手工改写发布边界来代替结算函数。

## 性能样本与复测

2026-12-24，在 i9-13900H（20 逻辑 CPU）的 WSL2 上，原生 C++ 客户端访问 Docker PostgreSQL 16.13。使用当前 CMake 默认构建（`-g`，未显式开启优化）、4096 行分页、每店每桶两条明细、销售额 SUM、两桶预测。先发布 40 桶，再发布两桶。表内为最终复验的单次样本，不是百分位数或生产容量保证。

| 链路 | 门店数 | 总明细 / 总观测 | 前 40 桶 | 新增 2 桶 |
| --- | ---: | ---: | ---: | ---: |
| 读取与聚合 | 100 | 8400 / 4200 | 200.39 ms | 33.21 ms |
| 读取与聚合 | 1000 | 84000 / 42000 | 1644.95 ms | 116.76 ms |
| 读取、建模与托管提交 | 100 | 8400 / 4200 | 6464.53 ms | 360.63 ms |

初次计时包含输入初始化；托管链路还包含任务、模型与结果库初始化。增量计时从生产者发布事务开始，到聚合边界或模型、结果、位置提交完成。数据构造、已有明细写入和插件加载不计入上述时间。托管测量每四桶或每小时触发检查点，边界到达时仍提交进度，最终保存 4200 条评估和 8400 条预测。样例配置使用一秒定时检查点，实际提交频率可能更高。

当前样本中，托管模型与结果的处理、序列化和写库耗时明显高于独立读取；不能把读取吞吐当成完整建模吞吐。托管最终检查点约 485 KiB。整个测量进程峰值 RSS 约 57.5 MiB，包含此前读取样本和数据构造，不是独立模型内存。客户端 CPU 不包括数据库 CPU。本轮没有测量 1000 店完整托管、长期历史、并发任务、数据库资源上限或网络延迟矩阵。

复测使用[统一测试环境](testing.md)，私有配置由同一运行时配置提供：

```bash
cmake -B build src
cmake --build build --target test_retail_published -j$(nproc)
tools/test.sh integration --location native --config "$FLOWSQL_TEST_CONFIG" \
  --filter '^test_retail_published(_recovery|_cost)?$' --jobs 1
```

`test_retail_published` 核对结算隔离、分页和持久结果；`_recovery` 在两个发布之间重开进程，对照持续进程的完整结果和模型，并检查九类错误；`_cost` 输出三行 `COST` JSON。原始日志、样本、源码及产物摘要存于被忽略的 `evidence/published-metrics-poll/` 和标准测试证据目录，不入库；使用步骤无需这些本地缓存。
