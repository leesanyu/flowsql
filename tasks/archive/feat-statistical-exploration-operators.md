# Feature：标准统计与探索算子库

标识：`statistical-exploration-operators`；优先级：P2；状态：`[x]` T1～T5全部验收并归档。
前置：[SQL 任务结果快照与图表展示](../archive/feat-sql-task-result-visualization.md)、既有 Python Worker/Arrow、算子目录与执行契约。
目标是每个声明算法均交付“计算 + 默认视图 + 明细 + 口径”，不能仅用返回数值或上传示例脚本作为完成条件。
2026-12-12 实施完成：十一项生产算子、完整结果及默认视图、成员查询、历史、报告和离线导出已通过T1～T5验收。

## Non-Goals

- 不交付模型保存/注册/部署/重复推理、自动调参、AutoML、在线学习或持续流增量计算。
- 不纳入随机森林、XGBoost、CNN、LSTM、自编码器、DBSCAN 等额外算法，不扩展通用特征工程或任意公式语言。
- 不实现 SQL 分组/时间窗口新语法、NPM 多实体直接串联、任意附属结果作为 FROM/THEN 输入；相关能力按需求池独立 Feature 验收。
- 不将相关/回归系数当因果、离群评分当故障定论、p 值当效应大小或训练集指标当泛化表现。
- 不重写公共快照、绘图库、身份与报告系统；不保留测试版卡方算子的兼容别名或旧结果格式。

## 业务意图与运行边界

让通过 SQL 分析流量指标和业务表的用户直接使用标准统计方法，执行后就在任务结果页读图、查看记录和核对适用条件，
减少编写 Python 和手工配图；普通程序读取同一份结果，用户可沿前置 Feature 的入口保存为报告。
算法通过现有 Python 算子分发与 Worker 执行，统计依赖统一声明；C++ 执行框架、插件及 HTTP/Arrow 通道继续复用。
首期处理有限 DataFrame 和 SQLite 查询结果；NPM 场景先显式查询其已保存的事实，用户明确选择实体和范围。
不要求本 Feature 补齐其他源库/容器/实时矩阵；接入其他后端仍受其真实读取能力和统一契约约束。

## 算法覆盖与默认视图

下列十一项是本 Feature 的交付范围，名称为待实现的当前 SQL 契约；六种机器学习相关方法均在本 Feature 内。
`primary` 为该算子的主表，其余结果使用具名附属表；所有字段定义、单位、可空性及视图映射由 T1 机器契约承载。

| SQL 算子 | 冻结方法与输入角色 | 主输出 / 附属结果 | 必需默认视图 |
| --- | --- | --- | --- |
| `statistic.basic` | 显式数值字段；count/NULL/min/max/mean、样本 std(ddof=1)、type-7 分位数 | 每字段摘要 / 箱线五数与须、离群原行、直方图箱界及频数 | 摘要、直方图、箱线图 |
| `statistic.hist` | 单数值字段、显式箱界或等宽箱数，默认10箱 | 每箱频数/比例/分母 / 有效、NULL、上下溢出计数 | 直方图 |
| `statistic.correlation` | 数值字段集合；Pearson 或 Spearman，默认 Pearson | 字段对系数及有效 n / 对应样本与配对身份 | [-1,1]固定色域热力图；点选后显示对应两字段散点 |
| `explore.pca` | 数值矩阵、主成分数；中心化的普通 PCA | 样本主成分得分 / 解释率及累计率、载荷、中心与尺度 | 解释率图、可选主成分二维散点、载荷热力图 |
| `explore.kmeans` | 数值矩阵、显式 k；k-means++，n_init=10 | 样本簇与到中心距离 / 原单位及标准化中心、各簇数量、inertia | 原字段或 PCA 投影着色散点、簇数量图、标准化中心热力图 |
| `explore.isolation_forest` | 数值矩阵；100棵树，max_samples=min(256,n)，contamination 默认 auto | 样本异常评分与标记 / 阈值、评分分箱、展示样本 | 评分分布及阈值、异常标记散点；显式时间角色时增加时间图 |
| `explore.regression` | 数值自变量、连续数值目标；含截距的普通最小二乘 | 样本拟合值/残差/分区 / 系数、评价指标 | 实际与预测值散点及 y=x 线、残差及零线、系数条形图 |
| `explore.logit` | 数值自变量、二分类目标、显式正类；L2逻辑回归，C=1，lbfgs | 样本正类概率/预测类别/分区 / 系数、混淆计数、ROC/PR点及指标 | 概率分布、系数图、混淆矩阵、ROC/PR曲线 |
| `explore.decisiontree` | 数值自变量、目标；显式 classification/regression，默认最大深度4 | 样本预测/叶节点/分区 / 树节点、成员映射、评价指标 | 可展开树；节点显示条件/样本数/目标分布，点击看成员明细 |
| `explore.anova` | 一个分组字段和一个数值字段；单因素经典 ANOVA | F/p/自由度/eta² / 组摘要、箱线及离群行 | 分组箱线、组数量/均值图和检验摘要 |
| `explore.chisquare` | 两个分类字段的原始记录；Pearson独立性检验，无Yates修正 | chi²/p/自由度/Cramér's V / 观测频数、期望频数和单元格贡献 | 列联频数及贡献热力图、检验摘要 |

- `basic` 分位点固定为0/0.25/0.5/0.75/0.95/0.99/1，采用 [NumPy linear/type-7](https://numpy.org/doc/stable/reference/generated/numpy.quantile.html)；箱线用Q1/Q3与1.5 IQR内的真实观测须边界，n<2时样本标准差为NULL。
- 直方图左闭右开、末箱右闭合；NULL排除、NaN/Inf拒绝；有效样本数作为比例分母，显式箱界外数量单列。`bins` 为1～100，`edges` 为严格递增有限数组，两者互斥；未配置时10个等宽箱，basic按字段复用该默认口径。
- 等宽箱默认显示频数；不等宽箱默认显示概率密度 `count/(n_valid*(upper-lower))`，面积合计为覆盖比例。常量无显式箱界时保存 `[c,c]` 单箱、count=n，density=NULL，以标明取值的单柱显示；空集不造箱。
- isolation_forest 的公开评分为 `-score_samples`，越大越异常；阈值为 `-offset_`，`score > threshold` 才标异常，等于阈值为正常；auto 不保证异常占比。[评分依据](https://scikit-learn.org/stable/modules/generated/sklearn.ensemble.IsolationForest.html)
- ANOVA 要求独立观察、组内近似正态和方差齐性；展示假设与退化条件，首期不做自动换检验、Welch、事后两两比较。
- 卡方列出低期望频数单元格比例并提示渐近检验限制，不自动合并类别；全零边际或不足两类明确拒绝，不回退其他检验。
- 两项检验保存 `alpha`（默认0.05）、p值和效应量，`reject_null = p_value < alpha`；p≥alpha只表示未拒绝原假设，不输出“相同/独立已证实”。ANOVA组数≥2、每组有效n≥2且组内总平方和>0，否则失败，不把Inf写成有效F值。
- 各方法库调用以 [SciPy ANOVA](https://docs.scipy.org/doc/scipy/reference/generated/scipy.stats.f_oneway.html)、[卡方](https://docs.scipy.org/doc/scipy/reference/generated/scipy.stats.contingency.chi2_contingency.html)、[K-Means](https://scikit-learn.org/stable/modules/generated/sklearn.cluster.KMeans.html)、[孤立森林](https://scikit-learn.org/stable/modules/generated/sklearn.ensemble.IsolationForest.html)的真实契约为依据；显式设置上述参数，不随第三方默认值漂移。

## 输入、参数与统计口径

| 共同契约 | 冻结语义 |
| --- | --- |
| 字段角色 | basic/correlation及六种机器学习方法显式给出 `features` JSON数组；hist/anova使用 `value_column`，监督方法另需 `target`，anova另需 `group`，chisquare需 `col1/col2`；可选 `id_columns/time_column` 仅定位与展示 |
| 缺失值 | basic/hist按字段排除NULL并计数；其他方法使用 `null_policy=error/drop`，默认error，drop只删除实际分析角色缺失行；不补零或填均值，NaN/Inf始终明确拒绝 |
| 类型 | 数值须可安全进入float64，超精确范围的整数/Decimal拒绝并要求上游显式处理；分类值保留类型，NULL不隐式变成一个类别 |
| 标准化 | `standardize=zscore/none`；PCA/K-Means默认zscore(ddof=0)，逻辑回归默认none、可选zscore；其余none；保存实际中心/尺度与系数所在空间 |
| 退化输入 | PCA/K-Means/逻辑回归的常量特征、OLS秩不足、分类单类、样本/自由度不足、未收敛等分别失败；相关常量列系数NULL并附原因，不吞库警告伪报成功 |
| 随机性 | 涉及随机性的算法和划分显式使用seed，默认42；记录输入行顺序/组件/依赖身份，重复验收不以任意簇编号或PCA符号相同作为标准 |
| 规模 | 最多100000输入行、64数值特征，输入Arrow及工作矩阵预估合计不超过256 MiB；分类/分组至多64类，k≤64，树节点≤4095；结果另受快照预算限制，超限明确失败，不隐式训练采样或合并类别 |
| 迭代 | K-Means默认max_iter=300，逻辑回归max_iter=1000；树深度1～16、min_samples_leaf默认1；具体参数Schema在T1逐项落盘 |

- 多变量方法默认完整案例；相关矩阵同样用所选字段的完整案例，避免不同单元格样本范围不一致而不自知。
- Spearman对完整案例逐列使用平均秩处理并列，再算Pearson；相关至少两个字段，n<2时系数NULL并说明原因，不把常量对角线强设为1。分类角色只接受bool/整数/字符串，time_column必须已有明确时间类型和单位，不猜测普通数值的秒/毫秒。
- PCA中零方差特征明确拒绝；k≤有效样本不同点数，主成分数≤min(n-1,p)。单主成分仅显示一维得分图，不伪造第二轴。
- `row_id` 是进入本次work、删除缺失行之前的零起始行序号，跨本次数据集稳定；它不是业务键，也不承诺跨执行稳定。重复业务键和排除行均可定位；来源未保证排序时不承诺跨执行得到相同划分。
- SQL参数沿现有字符串配置通道解析，非法值、未知键、重复/含糊字段选择在边界失败；不自动选择前两列或恢复旧卡方格式。机器Schema和实际解析器共用有效默认值。
- 输出不默认复制全部输入列；保留分析特征、必要目标、显式标识/时间和定位关系，超出输出预算时失败或显式选择较小输入。

### 监督方法的拟合与评价

- OLS、逻辑回归和决策树统一 `evaluation=holdout/fit`，默认holdout，验证比例0.2、seed=42；二分类/分类树采用分层划分。
- 训练集拟合预处理及模型，验证集只做转换和评价；输出逐行 `partition=train/validation`，默认评价图及指标引用验证集。
- `fit` 明确标为样本内拟合描述；不能把它的指标标题改成验证表现。划分样本不足时失败，不自动降级成fit。
- 时序预测不在本Feature范围；有重复对象或时间依赖的数据不自动证明独立，结果说明提示用户随机holdout的适用限制。
- 逻辑回归正类必填，分类阈值默认0.5；混淆矩阵同时保存阈值和计数，ROC/PR使用未阈值化概率，AUC与曲线范围一致。
- OLS/回归树给出MAE/RMSE/R²，分类给出混淆计数/precision/recall/F1，逻辑回归另给ROC-AUC/average precision；零分母或常量目标导致的未定义指标为NULL并给原因。
- 本期系数只描述实际拟合结果，不默认输出p值/置信区间；不同单位系数不直接排名为“重要性”。
- 评价表分别保存train/validation或fit的范围及分母；分类树给逐类指标及明确标为macro的平均值。所有ROC/PR点保存顺序和阈值；ROC起点的无穷阈值用NULL与 `endpoint=all_negative` 表达，PR无阈值端点用NULL与 `endpoint=no_threshold` 表达。[ROC](https://scikit-learn.org/stable/modules/generated/sklearn.metrics.roc_curve.html)、[PR](https://scikit-learn.org/stable/modules/generated/sklearn.metrics.precision_recall_curve.html)

## 结果集合与展示契约

### 发布接口与通用表结构

复用现有 [Python发布接口](../../src/python/flowsql/operator_base.py) 及 [任务结果契约](../../config/task-results/api.schema.json)：

```python
def work(self, df_in: pl.DataFrame) -> pl.DataFrame | pa.Table: ...
def publish_analysis(*, auxiliary: dict[str, pl.DataFrame | pa.Table], basis: dict, views: list) -> None: ...
```

主表固定为 `primary`，仍由work返回并沿已有DataFrame路径参与 `THEN/INTO`；成功调用内仅发布一次附属表/依据/视图。
附属表只由结果读取入口访问，不伪装成多输出SQL端口；失败抛出错误，不返回一行error或半份分析。空附属表也保留Schema。
每张计算结果表只承载一种记录粒度，禁止摘要与明细混行、数组/模型JSON塞进单元格，禁止仅交付PNG/HTML而丢失数值。
适配已有渲染的box_plot是单独的展示表，以record_kind区分图形记录；它不能替代完整计算表或成为默认SQL主输出。

| 公共结构 | 类型、字段及规则 |
| --- | --- |
| 数值与身份 | 计算量float64，计数/row_id为uint64，组件/簇/节点序号int32，标记bool，名称/原因utf8；表内主键非NULL。下表 `?` 表示可空，其他字段非空；计算溢出失败，不输出NaN/Inf |
| 样本列 | `row_id`、`feature_0…`（原单位数值，hist/anova的单值角色命名value）、显式 `id_0…`（源类型）及可选 `time_value`（源时间类型/时区）；目标另存 `target_value`，类别/分组保留源标量类型；角色命名避免与输入同名冲突，basis保存原字段→输出字段和单位映射 |
| 直方图行 | `feature, bin_index, lower, upper, right_closed, count, proportion, density?, n_valid`；一个字段的一个箱一行，比例与密度不是频数，NULL样本不进分母 |
| 箱线行 | `group_key, n, minimum?, q1?, median?, q3?, maximum?, whisker_low?, whisker_high?`；每字段/组一行，min/max与须边界明确分开 |
| 评价行 | `partition, metric, class_value?, value?, n, undefined_reason?`；每分区/指标/适用类别一行，未定义数值与原因配对，n为实际评价样本数 |
| 预处理行 | `feature, center, scale, fit_partition`；记录实际转换 `(x-center)/scale`，none为0/1，PCA另保存中心化量；监督方法只从train拟合，所有变换与逆变换可核对 |
| 排除行 | `excluded(row_id, field, reason, id_0…)` 一次字段缺失一行；同一输入可有多原因，排除样本数按row_id去重，basic按字段分别计数，不把“该列NULL”误称为整行未参与；显式定位/时间列保留源可空性，不影响有效案例判定 |
| 分析依据 | `basis` 保存operator/实际组件与依赖身份、有效参数、roles、units、population、预处理/划分规则和limitations；值来自本次执行。只放说明和小型元数据，样本/指标/成员必须是表 |

### 各算子的结果表（冻结数据集名称与粒度）

下表复用上述类型规则和公共结构；所有输出字段的顺序、可空性和数据说明在T1转为机器Schema，动态字段按显式输入角色顺序生成。
描述统计/分布保留所选样本表供回查，basic样本中的NULL原样保留；其他方法只输出完整有效案例，排除记录另存。未选择的原始列不自动复制。

| 算子 | `primary`：粒度与字段 | 必需附属数据集 |
| --- | --- | --- |
| `statistic.basic` | 每字段一行：`feature,n_valid,n_null,min?,max?,mean?,std?,q25?,median?,q75?,p95?,p99?` | `histograms`、`boxes`；`outliers(feature,row_id,value)` 每个离群观测一行；`samples` 保留定位与所选字段 |
| `statistic.hist` | 每箱一行：公共直方图行，feature为所选value_column | `counts(n_input,n_valid,n_null,n_underflow,n_overflow)` 一行；`samples` 保留值、身份及 `bin_index?`，上下溢出无箱身份 |
| `statistic.correlation` | 每有序字段对一行：`feature_x,feature_y,coefficient?,n,undefined_reason?,x_field_id,y_field_id`，含对角线 | `samples` 保存同一完整案例矩阵；field_id绑定散点数据集的真实字段，对角常量同样为NULL，不默认输出显著性p值 |
| `explore.pca` | 每有效样本一行：样本列及 `pc_1…pc_k` | `explained(component,eigenvalue,ratio,cumulative_ratio)`；`loadings(component,feature,weight)`；`preprocessing`及 `pca_centers(feature,center)` |
| `explore.kmeans` | 每有效样本一行：样本列及 `cluster,distance`，距离为分析空间欧氏距离 | `centers(cluster,feature,center_original,center_analysis)`；`clusters(cluster,count)`；`preprocessing`；`metrics`含inertia；高维另有投影表（下文） |
| `explore.isolation_forest` | 每有效样本一行：样本列及 `score,is_anomaly` | `thresholds(threshold,contamination,n_anomaly,n_valid)` 一行，contamination记录有效配置文本；`score_histogram`；高维默认显示前两个显式特征，轴标真实原字段 |
| `explore.regression` | 每有效样本一行：样本列、`target_value,prediction,residual,partition`，residual=实际−预测 | `coefficients(term,coefficient,space)`含截距；`metrics`（MAE/RMSE/R²）；`preprocessing` |
| `explore.logit` | 每有效样本一行：样本列、`target_value,positive_probability,predicted_class,partition` | `coefficients`、`preprocessing`、`metrics`；`confusion(partition,actual_class,predicted_class,count)`含零格；`roc/pr(partition,point_index,threshold?,endpoint?,x,y)`；`probability_histogram`按分区保存 |
| `explore.decisiontree` | 每有效样本一行：样本列、`target_value,prediction,leaf_id,partition`；回归另有residual | `nodes(node_id,parent_id?,branch?,feature?,threshold?,label,summary,train_count,impurity,prediction)`；`node_statistics(node_id,class_value?,count,mean?,std?)`；`members(node_id,row_id,partition)`含整条路径；`metrics`，分类另有confusion |
| `explore.anova` | 一行：`f_statistic,p_value,df_between,df_within,eta_squared,alpha,reject_null,n,group_count` | `groups(group_value,n,mean,std)`；`boxes`按组；`outliers(group_value,row_id,value)`；`samples`保留group_value/value及身份 |
| `explore.chisquare` | 一行：`chi2,p_value,dof,cramers_v,alpha,reject_null,n,low_expected_count,low_expected_ratio` | `contingency(col1_value,col2_value,observed,expected,contribution,pearson_residual)`，每分类组合一行含零频格；`samples`保存两类值与身份 |

- PCA固定 `svd_solver=full, whiten=false`；weight明确为 `components_` 的轴系数，不混称变量与主成分的相关系数；`score=(预处理值−PCA中心)·weight`，解释率分母为全部特征方差。[PCA定义](https://scikit-learn.org/stable/modules/generated/sklearn.decomposition.PCA.html)
- K-Means固定Lloyd；inertia等于全部distance平方之和。高维二维展示投影对同一分析矩阵另做PCA，聚类仍在完整特征空间；一维输入显示字段值与样本序号，不制造第二特征。
- 投影输出为 `projection(row_id,projection_1,projection_2,cluster)`、`projection_centers(feature,center)`，projection_loadings/explained复用PCA对应表结构；保留全部有效行，展示采样另存。两维及以下直接显示原特征；一维展示用row_id作样本序号。
- 树的node_statistics与train_count均只描述训练成员，members包含各分区经过的每个节点；内部节点可查看全部后代样本。根parent=NULL，叶feature/threshold=NULL，非根branch明确 `le/gt`，不可只输出叶节点映射。
- 树的summary由算子从node_statistics生成简短文本用于现有tree映射，原数值仍可查；回归节点class_value=NULL，分类节点mean/std=NULL。系数表space明确original/standardized；logit系数描述所选正类的对数优势，不能直接作为概率变化量。
- 卡方contribution=`(observed-expected)^2/expected`，pearson_residual保留偏离方向；低期望频数指expected<5。ANOVA的eta²=组间平方和/总平方和；系数/概率/比例的单位必须区别原指标单位。

### 数据如何绑定图形

前端按视图声明绘制，不根据算子名称猜图。下表使用可读字段名；发布时绑定本数据集真实 `f0/f1/…` 字段身份，报告沿用相同绑定与数值。
每次只显示用户选中的主视图；默认入口为表中第一项，其余图从统一视图切换入口发现，完整主/附属结果从“数据”页读取。

| 算子 | 默认图及字段映射 | 交互与解释 |
| --- | --- | --- |
| basic | 摘要表；histogram(lower/upper/count)；box(group_key/whisker_low/q1/median/q3/whisker_high) | 选字段后看该字段分布，不同单位不共用数值轴；离群明细按row_id回查 |
| hist | 等宽histogram：x=[lower,upper]、y=count；不等宽y=density；常量bar：x=常量标签、y=count | Tooltip给区间闭合、频数/比例/分母，溢出为简短标记和详情；点箱按已保存bin_index查看完整成员 |
| correlation | heatmap：x=feature_x、y=feature_y、value=coefficient，色域[-1,1] | 点格打开对应特征散点，系数用完整案例，散点可采样；NULL格显示未定义原因，不涂成相关0 |
| pca | bar(component,ratio)与line(component,cumulative_ratio)分开切换；scatter(pc_i,pc_j)；heatmap(feature,component,weight) | 默认PC1/PC2，轴标解释率；单组件使用样本序号与PC1的一维得分图，载荷色域以0为中心 |
| kmeans | scatter(原字段或投影坐标，series=cluster)；bar(cluster,count)；heatmap(feature,cluster,center_analysis) | 点只选展示行，簇数量柱选择整簇；中心热力图仅zscore下跨特征比较，none按字段查看原单位中心 |
| isolation_forest | score_histogram加x=threshold参考线；scatter(所选两字段，series=is_anomaly) | 时间角色存在时另给scatter(time_value,score)及y=threshold，保留重复时间点；一维使用样本序号/所选字段，评分不称概率 |
| regression | scatter(target_value,prediction)加y=x；scatter(prediction,residual)加y=0；bar(term,coefficient) | 默认validation，fit标题标“样本内”；散点同单位，系数空间及单位在详情中，不以大小判断不同单位特征的重要性 |
| logit | probability_histogram加x=分类阈值；heatmap(predicted_class,actual_class,count)；ROC与PR有序line；系数bar | 概率横轴及ROC/PR双轴限定[0,1]，频数纵轴仍为计数；ROC x=FPR/y=TPR，PR x=recall/y=precision；阈值只读，AP不当作折线梯形面积 |
| decisiontree | tree(node_id,parent_id,label,train_count,summary)；另切换分类混淆或回归残差图 | 展开/收起与“查看成员”分开；按node_id先查完整路径成员，再按row_id分页查看样本，数量注明train/validation |
| anova | box：x=group_key（原group_value），五数和须来自boxes；组数量/均值bar；primary检验表 | 检验表同时给p值、效应量和n，点组查样本；组均值图不暗示已做两两显著性比较 |
| chisquare | heatmap(col1_value,col2_value,observed)，可切expected/contribution/pearson_residual；primary检验表 | 频数/贡献用非负色域，残差用0中心色域；点格以两个类型化类别条件查看原始成员 |

### 完整数据、展示数据与公共能力缺口

- 统计/分箱/检验/拟合/评价使用完整有效范围；每图最多5000行。散点超限由算子发布独立展示样本表，沿用所绘完整表的Schema/字段顺序并保留row_id，含原字段与所需预测/得分/投影；默认seed=42无放回均匀采样，不拿第一页代替总体。
- 孤立森林展示先取至多2500个最高分异常，再从剩余行均匀补足5000（不足则全取）；并列按row_id，注明非均匀抽样。完整异常数与评分分布不从该样本反算。
- 展示表统一为 `display_<原表dataset_id>`；监督样本按partition分别采样后合存，视图选择分区后至多5000点。`options.sample`的method/seed/total/displayed随所选范围准确绑定；多字段箱线同样先选字段再读取，不能把首5000行当筛选结果。
- 相关矩阵64²、列联64²及树4095节点可完整绘图；超过预算的结构图明确失败，不能抽样删除树节点或类别。控制项只有一个可用值时省略选择器。
- ROC/PR完整点保存于表，超过5000另存 `display_roc/display_pr`：按point_index等距保留首尾及当前分类阈值对应工作点，注明“曲线简化”及完整点数；AUC/AP仍按完整验证数据计算。箱线绘图表先保留全部摘要行，再从离群行均匀采样补足预算，标记离群点抽样。
- 箱线用 `box_plot(group_key,whisker_low?,q1?,median?,q3?,whisker_high?,outlier?,row_id?,record_kind)` 承接现有同表outlier映射；摘要行outlier/row_id=NULL，离群行统计量=NULL，避免复制全部摘要。完整boxes/outliers仍分别可读。
- 现有单字段 `selection` 复用给点→row_id、簇→cluster、节点→members.node_id；双类别回查复用现有select的类型化eq条件。样本选择仅代表图中点，整簇/整节点由完整表查询，不能因展示采样减少成员。

下列是本Feature必要的公共契约增量，T1先冻结并测试Schema；随T2～T4同步修改全部校验、SQL结果页、报告/静态导出消费方，不新建算法专用页面或兼容分支。

| 缺口 | 最小目标契约与验收责任 |
| --- | --- |
| 字段/分区选择 | ResultView增加声明式 `filters`（现有TypedCell等值条件）及 `controls`（字段/分区枚举，映射角色或条件、默认值）；保留原表row_indices，先筛选再分页/绘图；无表达式或重计算，T2/T4验证当前/历史/报告 |
| 相关格→散点 | `drilldown`声明目标view_id与本格提供目标x/y字段身份的源列；只允许同结果内已声明字段，不拼SQL或按名字猜，T2验证字段绑定及键盘选择 |
| 有序曲线 | line的 `mapping.order` 绑定point_index，同系列顺序唯一，允许重复x，按order连线；PR用 `options.line_step=start`，ROC不平滑；普通bar/line仍拒绝未声明的重复键，T4验证垂直段/端点及导出 |
| 箱线/时间/轴范围 | 修正离群点选中映射以保留row_id，摘要点不假装样本；时间轴按已声明单位/时区转换；`options.x_min/x_max/y_min/y_max` 支持[0,1]概率域，T2/T3/T4验证同一公共渲染 |
| 成员与图形阅读 | 树成员支持members→primary的显式row_id继续定位；类型化eq条件和空值原因从声明生成入口；公开显示名/单位取字段说明，T2～T4验证不暴露fN代替用户字段名 |

- 明细、口径和适用条件复用详情浮层/抽屉，采样/验证分区/未定义等只用简短标记及入口；保留SQL与选择上下文。明暗主题、键盘操作、1366/1024/768px窗口、空/NULL/长字段/加载失败/过期为必需浏览器状态。
- 计算参数（阈值、k、特征、预处理）改变须重跑SQL；阅读时切换图/轴/分区只读取原快照，不重训练。保存报告复制完整表和声明视图的默认配置，页面临时选择不自动变成新分析。
- 当前Worker表输出上限64 MiB，附属表≤32；快照默认每任务64 MiB，报告每表65536行/总64 MiB，具体以部署预算为准。100000行分析不保证可转存报告；超限沿当前错误路径明确说明，不能自动截断或只保存展示样本冒充完整报告。
- 描述统计空集返回零计数/NULL摘要和空分布；拟合与检验无有效样本失败。未定义值与执行失败分别呈现，空/NULL不绘成零，也不通过增加常驻说明面板占用结果区。

## 两条主链路

1. 分析：发现并激活生产算子 → 读取契约并显式选择来源/字段 → 现有SQL执行 → Worker计算和发布主/附属表 → 任务快照 → 默认图表/明细/说明；sync/async及历史共用结果。
2. 调查：从图中选择样本或分组 → 读取同份快照的明细与依据 → 显式修改SQL重新分析或保存当前结果为报告；新分析具有新结果身份，旧结果不变。

不新增语法；例如下列形式在实现后可用于已加载的有限DataFrame，当前只是契约示意：

```sql
SELECT * FROM dataframe.metrics
USING explore.pca WITH features='["latency_ms","bytes","duration_ms"]', n_components=2;
```

## Feature Task

| 状态 | Task：交付结果与价值 | 验收 |
| --- | --- | --- |
| [x] | T1：交付十一种算子的机器契约、数值锚点和共同预处理规则，使用户及执行器能准确选择输入并解释输出。 | A1；逐项参数/表Schema/视图/适用条件，冻结公共视图增量及消费方，生产分发和依赖策略 |
| [x] | T2：交付描述、分布、相关及两种检验的图数一致分析，使用户可直接比较数据分布、变量关系与组间差异。 | A2/A5；basic/hist/correlation/anova/chisquare五项，字段切换、箱线离群与相关钻取、完整成员 |
| [x] | T3：交付PCA、K-Means和孤立森林的可追溯探索，使无标签用户能观察多指标结构、模式分组及离群候选。 | A3/A5；三项、展示投影、采样范围与完整簇/异常成员、时间轴 |
| [x] | T4：交付回归、逻辑回归和决策树的拟合及验证视图，使有目标数据的用户能核对关系、规则与误差。 | A4/A5；三项、无泄漏划分、分区切换、有序曲线与树路径成员 |
| [x] | T5：交付全部生产算子的发现、SQL历史结果、报告与使用说明，使十一项能力可安装、可复验并完成受影响回归。 | A1～A6全覆盖、完整清单通过后归档 |

## 验收锚点与验证边界

| 锚点 | 可执行断言 |
| --- | --- |
| A1 共同边界 | 字段/参数错误、NULL drop计数、NaN/Inf/精度溢出、常量/秩/样本不足、未收敛、预算与取消；预处理仅训练集拟合，输入/输出身份与视图绑定准确 |
| A2 独立数值 | `[1,2,3,4,100,NULL]`：有效5/NULL1、mean22、Q1=2/median=3/Q3=4、须[1,4]/离群100；边界[0,2,4]对[0,1,2,3,4,NULL]计数[2,3]；完全正/负相关±1；两组[1,2,3]/[4,5,6]的F=13.5；列联[[10,20],[20,10]]无修正chi²=20/3、V=1/3 |
| A3 无监督数值 | 共线矩阵PCA首成分解释率1、重构误差≈0，按子空间/符号不变性验；两簇已知中心核对置换后的中心/成员/inertia；孤立森林独立固定参考值核对评分方向、阈值/标记和随机重复性，不只断言“返回了异常” |
| A4 监督数值 | fit模式y=2x+1得到截距1/系数2/零残差；holdout用独立参考核对拟合/残差/指标；固定概率/标签核对混淆和ROC/PR；简单可分树核对节点/路径/成员；不调用生产Helper计算期望值 |
| A5 图数闭环 | 真实SQL→生产Worker→主/附属表→同步/异步/历史→图/明细；十一项全部实际绘图，逐值核对箱界/系数/载荷/曲线/节点，采样范围和验证分区标识准确；按上述主题/宽度/状态检查布局与键盘入口 |
| A6 交付回归 | 生产安装/发现/激活、契约说明、THEN主输出及INTO、来源/同名输出替换和重启、报告转存/导出；十一项报告数据与图值一致、新增视图契约完整往返；不影响既有普通Python算子、任务说明和公共渲染 |

- A2补充：不等宽边界[0,1,3]对[0,0.5,1,2,3]得到频数[2,3]、密度[0.4,0.3]且面积1；常量[5,5]使用单柱且保留频数2；Spearman对[1,1,2,3]/[1,2,2,3]为5/6；上述ANOVA的eta²=27/35。
- A3/A4补充：K-Means以standardize=none分析[-2,-1,1,2]、k=2，中心±1.5、inertia=1；标签[0,0,1,1]与概率[0.1,0.4,0.35,0.8]在阈值0.5时TN=2/FP=0/FN=1/TP=1，ROC-AUC=0.75、AP=5/6，保留重复FPR点及无阈值端点。
- A5补充：5001个有效样本保留5001条完整记录、5000个展示点；未显示行仍可由整簇/节点回查；NULL排除后row_id不重排。box_plot有多个离群点时逐点身份正确，train/validation各用其完整分区分母、不因展示采样变化；相同时间两点均保留。
- A6补充：普通bar重复键仍失败，有order的ROC重复x可导出；常量直方图、不等宽密度、NULL热力格、PR阶梯、树内部节点在历史/报告一致；65537行单表的报告转存明确失败，原SQL结果仍可读，不截断为成功。

- T1先将数值锚点写成可执行测试，再实现算法；容差按float64及冻结求解器确定，不能用放宽容差隐藏统计口径差异。
- Python统一使用现有NumPy/SciPy/scikit-learn/statsmodels依赖渠道；实施时冻结实际可复建安装约束及版本清单，不在运行时下载或隐式升级。
- Worker调用必须具有任务私有状态及有界取消：单任务算法耗时不能阻塞所有任务，取消后不发布半份结果；T1冻结隔离接线、取消时间预算与实际可执行测试。现有线程池执行及桥接30秒读取上限不等于可中断拟合，不能以HTTP超时当释放完成。
- 工作台在每切片冻结实际CMake target及 `tools/test.sh unit|integration --filter` 清单；登记新增算法/真实Worker/浏览器用例的依赖和资源锁，逐项核对selected/executed/passed，必需用例零跳过。
- 必需依赖为隔离SQLite/命名DataFrame、安装后的生产算子与真实Worker、回环HTTP/Arrow、Chromium、前置结果服务和报告夹具；无外部数据库、Kafka、模型或Docker矩阵。
- 回归按实际影响选择Bridge/算子契约、Scheduler/Task/Web、前置结果/产物路径；不重复执行未修改算法或全仓测试作为默认门槛。
- 资源验收记录最大输入/特征下的峰值内存与耗时、展示采样和取消释放，不作生产容量保证；证据存 `evidence/statistical-exploration-operators/` 不入库。
- 用户说明集中维护一篇算法与结果阅读文档，由SQL/探索说明链接；Feature Task逐项完成后才勾选，全部通过后归档。
- T1冻结：Python≥3.11，NumPy2.3.4/SciPy1.16.3/scikit-learn1.7.2/statsmodels0.14.5，requirements为安装包与CMake单一来源。生产实现随包安装，组件安装器向既有目录写入含实现摘要的声明，再沿发现/激活链路使用。
- T1取消契约：[IOperatorCancellation](../../src/framework/interfaces/ioperator_cancellation.h)接收任务控制探针；Worker任务子进程预算20秒、50毫秒轮询，TERM后最多500毫秒再KILL并回收。线程数固定1；后续Task须完成实际Scheduler/Bridge/Worker接线及真实SQL取消验证，子进程单测不替代端到端验收。
- 规格边界复检：十一算法共享有限表分析→默认结果阅读的一条业务主线，五个面向结果的Task；按算法族组织交付，不因测试/文件数量机械拆分。

## 完成证据

- 2026-12-10：根据用户认可的算法与可视化贯通方案创建规格；T1～T5均未实施、未验收。
- 2026-12-12：补齐十一算子的主/附属数据集、字段类型/粒度、数值与图形绑定、展示预算及完整成员回查，明确当前公共视图缺口、报告限制与新增验收锚点；本次仍仅为规格，T1～T5均未实施。
- 本轮文档链接、覆盖/层级/范围及独立数值示例校核通过，正文184个非空行；一轮diff审查完成。证据缓存 `evidence/statistical-exploration-operators/spec-20261212/`（未入库），不代表算法或浏览器验收通过。
- 2026-12-12 T1首切片：新增 `flowsql.statistical_contract`，声明十一算子的字符串参数解析、既有目录格式的机器声明、按输入类型生成的主/附属Arrow Schema及发布边界校验；可选展示表显式选择且沿用原表字段身份。算法尚未注册/执行，不勾选T1。
- T1首切片验收：新契约15项单测通过（runner `20261212T050641Z-06ad3526` 1/1），既有Python注册/时间戳回归及环境夹具通过（runner `20261212T050844Z-f42fb553` 4/4），零跳过；CMake配置及契约检查target通过。尚余预处理、数值锚点、视图与隔离/分发契约，T1仍未完成；证据缓存 `evidence/statistical-exploration-operators/t1-contract/`，不入库。
- 2026-12-12 T1整体验收：参数/结果Schema、公共视图及报告Schema正反例、独立数值锚点、输入/行身份/训练预处理及真实子进程释放共38项Python单测通过；公共取消能力头文件经C++结果契约target编译。runner `20261212T053040Z-3052cb90` 业务4/4及环境夹具1/1通过、零跳过、摘要一致；格式/diff审查通过，证据缓存 `evidence/statistical-exploration-operators/t1-control/` 及前述切片目录。不声明算法已注册、视图消费方已接线或Feature验收完成，继续T2～T5。

- 2026-12-12 T2整体验收：五项生产算法、字段/单位控制、箱线离群身份、相关格钻取、复合成员及完整报告/SVG已接线；真实SQLite含NULL输入、sync/async/历史、1366/1024/768明暗全部通过。修正作者物理结构声明及SQL宽表横向滚动；runner `20261212T070000Z-eff9b97d` 7/7、零跳过、源码/产物摘要稳定。取消及共享模型/报告回归分别见runner `20261212T063753Z-14f5ddb1`、`20261212T064320Z-424e2d03`；证据缓存 `evidence/statistical-exploration-operators/t2-*/`，未入库。继续T3～T5，不声明Feature完成。

- 2026-12-12 T3整体验收：PCA/K-Means/孤立森林独立数值、退化输入、完整结果/展示抽样、真实SQL及高维投影/完整簇成员/显式时间重复点/时区刻度通过；八项生产算子的全部默认图、历史、完整报告及SVG、三宽度明暗通过。runner `20261212T071243Z-52a4fa06` 6/6，零跳过、摘要稳定，截图确认散点标签与阈值可读；证据缓存 `evidence/statistical-exploration-operators/t3-unsupervised/`，未入库。

- 2026-12-12 T4整体验收：三个监督算法（树含分类与回归）、训练预处理/划分、类型化正类、完整曲线及简化、NULL指标原因与全分区树路径通过独立数值断言；全部十一身份实际SQL/历史/报告/SVG、分区控件和键盘成员查询通过。runner `20261212T072048Z-b26f96e1` 4/4、零跳过、摘要稳定，证据缓存 `evidence/statistical-exploration-operators/t4-supervised/`，未入库。继续T5。

- 2026-12-12 T5交付检查点：wheel/sdist及十一项生产声明安装通过；最大100000×64相关分析在默认20秒预算内完成（runner `20261212T072716Z-5ff9cc46` 1/1），保留全部样本及5000展示行。十一项与空/常量/NULL格共15份实际报告、30份Markdown/PDF导出、THEN/INTO、同名输出/组件替换、65537行报告明确拒绝、真实SQL取消和Host/Worker重启后旧快照/报告稳定通过（runner `20261212T073250Z-ba2d3005` 3/3、零跳过）；补齐树回归残差图和默认树视图。仍待最终受影响回归及采样后完整树成员强化断言，T5暂不勾选。

- 2026-12-12 Feature最终验收：runner `20261212T074132Z-a886d545`，冻结的26项业务用例及17个环境夹具共43/43通过，零失败/跳过/未执行，实际用例集合与冻结清单一致，源码及产物摘要前后一致。原SQL结果页面、普通Python调用与注册、全部统计方法、公共结果契约/存储/执行、产物契约/存储/渲染/阅读/导出回归全部通过；不声明未选模块已验证。
- 5001行fit树回归实际生成5000展示行，完整根成员5001条可跨页读取，Host/Worker重启后仍完整；15个真实分析结果及完整报告、30份Markdown/PDF导出、65537行报告明确拒绝且末行仍可读、真实SQL取消回收全部通过。最大100000×64相关分析本轮11.27秒，峰值RSS 1239100 KiB，输入51206072字节/输出54809304字节，保留完整100000样本及5000展示行；仅为本地单线程样本，不作容量保证。
- 受影响CMake目标全部编译成功；前端分页工具10/10，clang-format严格检查及JS语法/diff检查通过。最终wheel/sdist逐字节匹配11个统计模块，精确依赖/安装入口/十一声明生成与运行目录核对通过。用户说明：[标准统计与探索算子](../../docs/statistical-exploration-operators.md)。证据缓存 `evidence/statistical-exploration-operators/t5-final/` 及 `t5-lifecycle/`（未入库）；本次未提交/推送，保留原工作区已有修改。
