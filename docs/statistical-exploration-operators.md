# 标准统计与探索算子

这组算子分析一份有限表，在 SQL 结果中同时提供完整数据、可切换图表和计算依据。支持同步、异步、历史结果、报告及 Markdown/PDF 导出。它们不保存可复用模型；修改特征、阈值或训练参数后需要重新执行 SQL。

## 部署与使用

使用 Python 3.11 及以上版本，在运行 Worker 的 Python 环境安装仓库包；依赖版本由 `src/python/requirements.txt` 统一固定，包括 NumPy 2.3.4、SciPy 1.16.3、scikit-learn 1.7.2、statsmodels 0.14.5 和 Arrow 22.0.0。

```bash
python -m pip install ./src/python
flowsql-worker --operators-dir /absolute/path/operators --port 18900
```

Worker 启动即从安装包注册下表中的十一项内置 Python 算子；Bridge 启动发现后，目录首次登记会自动激活，无需上传源码或执行专用安装命令。CMake 交付目录中的 `./flowsql-worker` 使用同一注册流程。`--operators-dir` 只存放用户自定义组件，可以是空目录；省略时使用当前工作目录下的 `operators`。部署与通道准备见 [SQL 使用指引](sql-workflow.md)。

在 Web 的“算子管理 → Python 算子”中可以查看内置算子、停用和重新激活；内置源码只读，更新通过安装当前 Worker 包并重启 Worker，再重启或刷新 Bridge 完成。包中实现摘要参与组件修订，原有结果和报告保持各自的快照。

重启和重新发现会保留已有激活状态，用户停用的算子不会被自动重新启用。需要重新启用时，在管理页激活，或调用 `POST /api/operators/activate`，例如 `{"type":"python","name":"explore.pca"}`。自定义组件仍通过上传/源码编辑发布，并按原流程手动激活。

自定义组件不能使用内置组件文件名 `builtin_statistical.py` 或声明同名算子（大小写也视为相同）；上传或启动遇到冲突会明确失败。部署到已有扩展目录前，先备份冲突的用户文件，再使用独立算子名称或将该文件移出扫描目录，避免旧的 `explore.chisquare` 等声明覆盖包内实现。

## SQL 与输入

以下示例假定已加载有限 DataFrame `metrics`，包含数值字段 `x/y/z`、类别字段 `group/label`；按实际字段修改。数据库来源也可使用，例如 `sqlite.stats.measurements`。字段名严格匹配输入；带 NULL 的数值必须由来源提供真实数值类型，不能把文本空串当数值。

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

```sql
SELECT * FROM dataframe.metrics
USING explore.pca WITH features='["x","y","z"]', n_components=2;
```

SQL 字符串中的数组、布尔和类型化类别使用 JSON。例如字符串正类用 `positive_class='"yes"'`，整数正类用 `positive_class=1`。`id_columns='["request_id"]'` 保留原始身份列；`time_column='observed_at'` 显式声明时间角色，支持 Arrow 的时间单位与时区。不会按列名猜测时间。

`THEN` 读取前阶段的主结果，`INTO dataframe.name` 写入最终主结果；附属表仍属于任务结果，不会混入主表。算法输出有不同粒度：例如 basic 主表每行代表字段，K-Means 主表每行代表输入样本。串接前先查看上一阶段字段。

## 统计口径与默认值

- basic/hist 按列排除 NULL；其他算子默认 `null_policy='error'`，可设 `drop` 对分析角色进行完整案例排除。身份、时间角色的 NULL 不删除样本。NaN、Inf 和不能无损进入 float64 的数值明确失败。`row_id` 始终是排除前的原始零基行号。
- basic 使用样本标准差（ddof=1）和线性分位数；箱须是 1.5 IQR 范围内的真实观测，离群记录完整另存。空列保留零计数和 NULL 摘要。hist 默认 10 箱；`bins` 与 `edges` 互斥，左闭右开、末箱右闭；不等宽图使用密度，面积为范围内占全部有效值的比例。常量使用单柱，密度为 NULL。
- correlation 默认 Pearson，也支持使用平均秩的 Spearman。选定字段共同排除 NULL；常量或样本不足时系数为 NULL 并附原因，包括对角格。
- PCA 默认 zscore（ddof=0）、完整 SVD，不 whiten；组件数不超过 `min(n-1,p)`。K-Means 默认 zscore、k-means++、10 次初始化、Lloyd、最多 300 次迭代。常量特征失败。高维 K-Means 的二维 PCA 仅用于显示，距离、中心和 inertia 来自完整分析空间。
- 孤立森林为 100 棵树，`max_samples=min(256,n)`，`contamination='auto'`，分数为 `-score_samples`，严格大于阈值才标异常。分数不是概率，auto 不保证异常比例。上述随机算法默认 `seed=42`。
- 监督算法默认先划分 20% 验证集、seed=42，预处理和模型只拟合训练集；分类采用分层划分，类别样本不足时失败。视图默认验证分区，`evaluation='fit'` 使用全部数据并标记“样本内”。预测保留所有有效样本及其分区。
- regression 为含截距的 OLS，秩不足失败。logit 要求显式正类，默认不标准化、L2/C=1/lbfgs、最多 1000 次迭代、分类阈值 0.5；可设 `standardize='zscore'`。常量特征或未收敛失败。ROC-AUC 与 AP 使用完整分区计算，PR 为阶梯线；未定义指标保存 NULL 和原因，不能当作零。
- 决策树必须声明 `task='classification'` 或 `'regression'`，默认深度 4、叶最少 1 个训练样本。节点统计只计训练集；路径成员包含训练和验证样本。展开节点和查看成员是独立操作。
- ANOVA 至少两组、每组至少两个值且组内平方和大于零；给出 F、p 和 eta²，适用条件包括观察独立、组内近似正态及方差齐性。卡方为无 Yates 修正的 Pearson 检验，零频数格保留，给出期望频数、贡献、带符号残差、低期望格数及 Cramér's V；观察须独立，低期望频数时需谨慎解释，不会自动换检验。两项默认 `alpha=0.05`，不包含组间两两比较。

完整参数与输入/输出类型可在算子详情的契约中查看。

## 阅读、选择与保存

结果页显示一张主图或表，通过图表、字段、坐标轴或分区控件切换。切换只读取已保存结果；详细口径、参数、单位、排除记录和未定义原因通过详情查看。

统计始终使用完整有效数据。每个展示范围最多 5000 行，超限时保留独立 `display_*` 表及抽样说明。监督方法按分区分别抽样；孤立森林优先保留最多 2500 个最高分异常，再均匀补足；曲线保留端点和当前阈值工作点后简化。AUC、AP、簇数量、异常数量和检验值不会从展示样本重算。

点击散点选择该展示样本；点击簇数量柱、分箱、列联格或树的“查看成员”查询完整成员，可分页阅读未绘制的行。相关热力格打开对应字段散点。箱线摘要不冒充样本；离群点保留原始行号。时间重复点保留，时间轴按声明时区显示。

保存报告复制完整数据及视图的默认配置，历史或报告不依赖当前来源内容。临时坐标/分区选择不会自动改写报告。报告阅读及导出说明见 [诊断证据、图表与报告](diagnosis-artifacts.md)。

## 预算与失败

输入最多 100000 行、64 个特征；输入 Arrow 与三个数值矩阵的估算合计最多 256 MiB。类别、分组及 k 最多 64，树最多 4095 个节点。该准入估算不等于进程 RSS 限制，构造结果及科学库还会占用内存。

Worker 使用每任务独立子进程，计算预算 20 秒，科学库线程固定为 1。取消后停止该子进程并回收，TERM 等待最多 500 毫秒后使用 KILL；失败不会发布半份结果。参数错误、超限、退化输入和不收敛会显示任务失败，并可查看错误详情。

主表加附属表输出总计最多 64 MiB，附属表最多 32；任务快照还受部署预算限制。报告每表最多 65536 行、总计 64 MiB。合法 SQL 分析不保证可以转存报告：超限明确失败，原 SQL 结果仍可读，不截断成一份看似完整的报告。

2026-12-12 本地 Linux/Python 3.12、上述依赖、单线程测得 100000×64 float64 相关分析约 11.3 秒，输入约 48.8 MiB、输出约 52.3 MiB，子进程峰值 RSS 约 1.18 GiB。耗时从生产子进程启动到完整 IPC 输出返回，含导入和构造结果；此样本不是生产容量保证。其他算法、身份列宽度和并发会改变开销。
