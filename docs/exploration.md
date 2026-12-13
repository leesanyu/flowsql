# 数据探索与统计分析

要快速了解数据分布，可以在「数据探索」里切换字段和图表。需要重复计算、统计检验或追查异常样本时，可以在 [SQL 工作台](sql-workflow.md) 调用标准算子。两种方式都能分析数据库单表和 DataFrame，结果的保存方式不同。

| 需要回答的问题 | 建议入口 | 结果保留方式 |
| --- | --- | --- |
| 哪个月销售额最高？订单金额集中在哪个区间？ | [交互绘图](#交互绘图) | 同一会话内按来源保留工作页和绘图设置 |
| 哪些指标相关？哪些记录偏离同组样本？ | [标准统计与探索算子](#标准统计与探索算子) | SQL 任务快照保留数据、图形和计算依据，可独立保存为报告 |
| 今天的产量是否低于同一时段的正常范围？ | [基线分析](baseliner.md) | 可连续维护时间序列模型、评估和预测 |

## 交互绘图

数据探索支持 SQLite、MySQL、PostgreSQL、ClickHouse 和命名 DataFrame。每个工作页对应一个来源。切换来源会保留各页设置，关闭工作页后不再保留该页方案。同名表按数据库通道和 Schema 区分。

| 分析目标 | 图形与字段 |
| --- | --- |
| 比较不同门店 | 柱状图、分组柱状图或堆叠柱状图。按门店分类，可增加系列字段。 |
| 观察趋势和占比 | 折线图、面积图、饼图。日期可按日或月汇总。 |
| 比较两个指标 | 散点图使用两个不同的数值字段。圆点图和热力图适合比较分类组合。 |
| 查看分布 | 直方图按数值分箱。数据库明细还可绘制箱线图。 |
| 核对具体数值 | 表格和突出显示表格支持查看分类与数值组合。 |

读图时先看结果范围。「全量计算结果」覆盖筛选后的全部数据。「Top-N 结果」在聚合后取指定数量。「受限明细」只代表返回部分，基于它的箱线图也只描述这部分样本。默认结果上限为 10,000 行、8 MiB，计算期限 30 秒。超限时可缩小范围或改用聚合。

- 直方图默认 10 箱，可选 1～100 箱。普通箱左闭右开，末箱包含最大值。频数覆盖筛选后的非空值，常量只产生一个区间。
- 行数包含空值，字段计数和去重计数排除 NULL。空字符串仍是一个值。平均值忽略 NULL，例如 `10、NULL、20` 的均值为 15。
- 日、月分桶遵循源库日历或 DataFrame 时间字段声明。SQLite 使用 ISO 日期文本，整数时间戳不会按位数推断。SQL 的固定时间窗口另按 [UTC 窗口规则](sql-workflow.md#有限数据聚合与时间窗口)计算。
- 图上标为「近似数值」的点用于观察趋势。精度详情保留来源提供的精确文本。超出安全整数范围的值无法直接定量绘图。字段单位和聚合依据可从「所选字段说明」与「图表口径说明」查看。

符合交接范围的图表可以通过「诊断当前数据」把所选对象和计算范围交给[智能诊断](diagnosis.md#诊断工作台)。

## DataFrame 快照探索

工作页绑定打开时取得的只读快照。「重新绘图」使用这份数据，「获取最新快照」才切换到当前版本。因此，其他任务覆盖同名 DataFrame 时，正在比较的图表仍有一致的输入。字段结构变化时需要重新选择字段。

CSV 在首次读取时加载。未加载时行数未知，只有表头的文件加载成功后才显示零行。来源被删除或暂时不可用时，在有效期内仍可读取已有快照。

单份快照上限 256 MiB，来源端总量 512 MiB，最多同时保留 8 份。闲置有效期为 15 分钟，可见工作页会续期。过期提示 `SNAPSHOT_EXPIRED`，绘图设置保留，重新获取时数据可能已变化。DataFrame 路径支持过滤、分组、去重、排序、直方图和日月统计。需要分位数或箱线统计时可用 `statistic.basic`。

## 标准统计与探索算子

Python Worker 随包提供以下 11 个算子，首次发现时自动激活。它们分析一份有限输入，不要求手工上传源码。输入特征、分区和参数保存在结果依据中，模型分析仅服务于本次探索。

例如，`metrics` 表含数值列 `x`、`y`、`z`，希望知道前两个主成分能解释多少变化，可以使用以下查询。

```sql
SELECT * FROM dataframe.metrics
USING explore.pca WITH features='["x","y","z"]', n_components=2;
```

下表中的 `group` 和 `label` 为类别字段。将 `USING` 后面的内容替换为所需方法，并匹配实际列名。

| 算子 | USING 后的示例 | 主要结果 |
| --- | --- | --- |
| `statistic.basic` | `statistic.basic WITH features='["x","y"]'` | 每列摘要、直方图、箱线和完整离群记录 |
| `statistic.hist` | `statistic.hist WITH value_column='x', edges='[0,1,3]'` | 分箱频数、比例、密度及范围外数量 |
| `statistic.correlation` | `statistic.correlation WITH features='["x","y"]', method='spearman'` | 完整相关矩阵和可钻取散点 |
| `explore.pca` | `explore.pca WITH features='["x","y","z"]', n_components=2` | 得分、解释率、载荷及预处理参数 |
| `explore.kmeans` | `explore.kmeans WITH features='["x","y"]', k=2` | 样本簇、完整空间距离/中心、簇数量及 inertia |
| `explore.isolation_forest` | `explore.isolation_forest WITH features='["x","y"]'` | 异常分数、阈值、标记和分数分布 |
| `explore.regression` | `explore.regression WITH features='["x"]', target='y'` | OLS 预测、残差、系数和分区指标 |
| `explore.logit` | `explore.logit WITH features='["x"]', target='label', positive_class='"yes"'` | 概率、混淆矩阵、ROC/PR、系数和指标 |
| `explore.decisiontree` | `explore.decisiontree WITH features='["x"]', target='label', task='classification'` | 决策节点、训练统计、全部样本路径和预测 |
| `explore.anova` | `explore.anova WITH value_column='x', group='group'` | 单因素检验、效应量、分组摘要和箱线 |
| `explore.chisquare` | `explore.chisquare WITH col1='group', col2='label'` | Pearson 独立性检验及完整列联表 |

### 怎样理解统计结果

- **空值处理**会影响样本范围。`statistic.basic` 和 `statistic.hist` 逐列排除 NULL。其余算子默认拒绝分析字段中的 NULL，`null_policy='drop'` 可排除不完整样本。`row_id` 仍指向原始输入的零基行号。
- **描述统计**使用样本标准差和线性分位数，箱须采用 1.5 倍四分位距内的实际观测。相关性默认 Pearson，也可选 Spearman。常量或样本不足时系数为 NULL，原因随结果保留。
- **PCA 与 K-Means** 默认标准化。高维聚类图使用二维投影，距离、簇中心和簇内平方和在完整分析空间计算。孤立森林的异常分数用于排序，不能解读为发生概率。
- **回归、逻辑回归和决策树**默认保留 20% 验证集，分类使用分层划分。`evaluation='fit'` 标识样本内评估。逻辑回归须声明正类，树节点统计只计训练集，路径可追到验证样本。
- **单因素方差分析**要求独立观测、组内近似正态及方差齐性。卡方独立性检验会给出期望频数及各单元格贡献。期望频数偏低时需谨慎解释。两项默认显著性水平为 0.05。

### 从图表追查原始记录

算子可以同时返回主表、附属表和预设图形。`THEN`、`INTO` 只使用主表。比如 K-Means 主表每行对应样本，描述统计主表每行对应字段。需先核对粒度再接下游算子。

统计量使用所有有效记录。每个图形展示范围最多 5,000 行，超出时标明展示样本和抽样方法。点击分箱、簇、列联格或树节点可分页查看完整成员，散点选择指向实际显示的样本。报告保留完整数据和默认视图，临时坐标与分区选择只影响当前阅读。

单次输入最多 100,000 行、64 个特征，输入与计算矩阵估算上限 256 MiB，计算预算 20 秒。输出表合计最多 64 MiB。转存报告还受[报告单表限制](sql-workflow.md#任务结果与图表)约束。

## 可用入口与部署条件

原生默认启动提供 Web 的 `/explore` 和独立的 `http://127.0.0.1:18910/exploration/`。交互绘图不依赖 Python Worker，标准统计算子需要 Worker。数据库查询使用所选来源的原生计算能力。

DataFrame 快照要求 Catalog 的 `exploration_shared_dir` 与探索服务的 `dataframe_shared_dir` 指向同一私有 POSIX 目录，`dataframe_upstream` 指向来源服务。默认原生目录为 `/var/tmp/flowsql/exploration-shared`。未配置共享目录时仍可探索数据库。

[Compose 探索配置](../docker-compose.exploration.yml)提供数据库探索。`FLOWSQL_EXPLORATION_CONFIG` 和 `FLOWSQL_EXPLORATION_DATA` 分别指向已存在的通道配置文件和 SQLite 数据目录，均以只读方式挂载。此配置没有挂载 DataFrame 共享目录。

工作区集成 Kanaries Graphic Walker 0.5.3，保留 Kanaries 品牌和归属。发布包的 `/exploration/licenses/` 提供 Apache-2.0、Graphic-Walker Branding License v1.0 和适配说明。
