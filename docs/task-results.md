# SQL 任务结果与图表

有限 SQL 任务会保存本次执行结果的不可变快照。当前结果与历史“查看结果”使用同一视图，按语句和阶段选择结果，提供数据与图表，计算依据从工具栏按需打开。

## 有限 SQL 聚合的计算依据

[有限聚合](sql-workflow.md#有限数据聚合与时间窗口)的结果清单中，`basis.query_mode` 为 `finite_aggregation`。
`source`、`filter`、`group_by` 分别记录来源、源过滤和分组键。`execution_location` 为 `source` 时由数据库计算，
为 `local` 时按明细在本地计算。数据库输入还记录实际数据查询 `source_sql`。原生 SQL 的 `query_mode` 为 `native_sql`，遵循源库语义。

有窗口时查看 `basis.window` 的 `time_field`、`unit`、`width_ms`、`alignment` 和 `bounds`。时间列单位和输出边界单位可能不同。
`utc_epoch` 表示从 UTC Unix 纪元对齐，边界是左闭右开的 Unix 毫秒区间。`completion=input_end` 仅确认已读完本次输入。
`context.fields` 保存每列的函数、分组和空值规则。重读历史快照时，这些信息不会随来源、字典或同名 DataFrame 的变化重新计算。

## Kafka 流窗口的任务结果

持续窗口的逐行结果写入 Kafka。使用 `task_id` 查询 `/api/tasks/result`，在 `result.window` 查看水位、尚无进度的分区数、活动分组数和两类已确认行数。`result.publication` 记录本次发布身份及确认、未发送和未知数量。任务停止或失败后仍可查看这份摘要。查看[分区进度、正常停止和重放示例](kafka.md#结构化流时间窗口)。

## 使用

1. 在 SQL 工作台执行有限 DataFrame 或 SQLite 查询，例如 `SELECT * FROM dataframe.sales`。
2. 结果区默认显示数据；算子发布预设图表时默认展示图表。只有多语句/多阶段才显示结果选择器，多数据集才显示数据集选择器。
3. 数据页可选择主表或附属表，每页100行；图上选择可联动保存记录。选择只影响展示，不改变计算范围和已保存模型。
4. 从工具栏“计算与执行依据”直接阅读本次参数、作用范围、组件契约和算子提供的限制。输入/参数改变后重新执行SQL。
5. 历史列表的“运行拓扑”展示执行关系；“查看结果”展示本次分析数据和图形。

“详情”与“计算与执行依据”按需显示本次生产者、执行阶段、计算范围和到期时间，不占用常驻数据区域。工具栏与列头提供字段说明，重复列名按列位置分别读取。
图表不重复提供完整数据入口，完整结果统一从“数据”页按数据集分页读取。“重置缩放”仅在支持缩放的图表已改变显示范围时出现，点击后恢复全范围；不改变保存的数据或计算范围。
执行或加载失败时显示简短状态，从“详情”阅读完整原因；可重试的读取提供“重试”，保留 SQL、当前结果和报告标题草稿。历史任务的删除位于“更多”菜单，执行中的任务不能删除。
普通SELECT没有预设图表时，仍可点击“图表”，选择柱状图、折线图或散点图和横纵轴字段；散点轴只列数值字段。
绘图逐行使用同份快照，不重新聚合、分箱或训练，也不把第一页当完整结果。没有数值字段时明确提示原因。
自选字段是当前页面的临时阅读配置；“保存数据报告”保存快照数据和执行说明。算子发布的预设图表沿“保存为报告”整体保留。

同步、异步和多语句结果均使用结果引用。阶段输出在阶段 WHERE 之前捕获，过滤后的下游和最终输出有独立身份。
DataFrame被同名覆盖、来源删除或算子停用不会修改已保存快照；重启后可以在保留期内读取。
支持有限DataFrame、SQLite、THEN链及INTO DataFrame/SQLite出口。持续流和没有有限表输出的路径不提供分析图形。

## 算子发布

C++ 算子可实现 `IOperatorAnalysisOutput`，成功Work后交付本次附属Arrow表、计算依据与视图。主输出继续参与SQL编排，附属表只用于阅读。
Python 算子保持主表返回，在本次work内发布：

```python
from flowsql import OperatorBase, publish_analysis

class Analysis(OperatorBase):
    def work(self, frame):
        scores, explained, loadings = self.calculate(frame)
        publish_analysis(
            auxiliary={"explained": explained, "loadings": loadings},
            basis={"scope": "complete", "parameters": {"components": 2}},
            views=[{"view_id": "scores", "kind": "scatter", "dataset_id": "primary",
                    "title": "得分", "mapping": {"x": "f0", "y": "f1"}}])
        return scores
```

`calculate` 表示算子自己的计算实现，此Feature不提供PCA等算法。每次work最多发布一次，异常调用不会发布半份集合。
主表固定身份为`primary`；字段按Schema位置为`f0/f1/...`，允许重复显示名。Python各表走Arrow IPC，不把表放进HTTP控制响应。
当前机器契约见 `config/task-results/api.schema.json`，C++声明见 `ioperator_analysis_output.h` 和 `itask_result_store.h`。

支持table、text、bar、line、scatter、heatmap、histogram、box和tree。树节点身份/父节点/计数/摘要，直方图箱界/频数，箱线统计均由算子明确产生，页面不补算。
line可声明`options.x_type=value`，参考线使用`options.reference_lines=[{"axis":"y","value":0,"label":"阈值"}]`。
选择映射需声明目标dataset_id及source_field/target_field；不按同名列猜成员关系。
每图最多5000行，超过时由算子发布独立展示样本表并保存方法、种子、总量和展示数量；完整计算结果仍单独保留。

## 存储与读取

Scheduler插件Option是唯一结果配置来源：

| 选项 | 默认值 | 含义 |
| --- | --- | --- |
| `result_dir` | `./task-results` | 执行节点私有Arrow文件与SQLite索引目录 |
| `result_task_bytes` | 67108864 | 每任务总结果上限 |
| `result_total_bytes` | 1073741824 | 实例结果存储预算 |
| `result_retention_ms` | 604800000 | 保存7天 |

单目录由一个Scheduler独占。配额满时拒绝新快照，不提前驱逐未到期结果；不截断完整表冒充成功。
到期/任务删除后，无活动读取租约的数据会回收；清理每秒执行并在启动和访问时校验。历史引用显示expired，不重新查询来源。
SQLite索引和文件系统元数据有存储开销；部署应为配置预算留出SQLite日志和索引空间。到期引用的清单仍计入预算。
已写入数据库但最终快照失败时返回`RESULT_CAPTURE_FAILED`及已确认写入收据，不回滚外部写入、不自动重投SQL。
取消在有限算子阶段边界生效，保留已发布前缀；任意C++插件Work不能由框架安全强杀，Python桥接HTTP读取上限为30秒。

Web入口为POST `/api/tasks/results/describe|read|lease|select`，请求包含task_id/result_id；read再指定dataset_id及offset/limit。
默认100行，最多1000行/1MiB。NULL单独编码，其他单元格使用type和文本value，精确整数不经浏览器Number转换。
1MiB 是单次读取响应的大小预算，用于约束每次传输和解码的资源占用，不是 SQL 查询的总数据量限制。数据页与图表遇到此预算时自动减小传输批次，并按实际收到的行数连续读取；数据页仍按100行分页，图表在既有5000行预算内读取完整数据，不需要修改SQL或手工重试。单行本身超过预算或出现过期等其他错误时仍明确失败，不跳过记录。
lease acquire最多300000ms，release传lease_id；过期时已有有效租约继续读取同份数据。
错误引用、超限、越任务、过期及损坏使用非成功HTTP状态；结果引用沿用当前任务访问边界，不构成产物访问权限。

## 保存报告与导出

先在智能诊断使用已有身份登录，并为该主体配置产物read/write权限。SQL结果点“保存为报告”，输入标题即可。
页面复用同源HttpOnly工作台会话，服务端按该主体转存，浏览器不能指定owner、上传数据行或指定上游地址。
Web需配置`workspace_upstream`指向现有诊断工作台；工作台的data_url指向加载DataAccess与diagnosis_artifacts的服务。
产物插件与Task同进程可直接查找Task读取入口；分进程在产物配置加入`task_upstream`，例如`http://127.0.0.1:18803`，指向可信Task控制入口。
这是部署配置，不接受请求指定地址。Task访问资格与报告写权限分别核验；无登录或无写权限时拒绝。

所有数据集、字段、执行依据和已绑定视图转成独立证据；结果身份使用task引用，不伪造F1计算身份。
相同request_id和参数幂等返回同份报告，改变参数需新request_id。保存后在智能诊断报告列表查看，原Task结果到期或删除不影响报告。
转存最多60秒、64MiB，每表65536行；超限明确失败。报告沿用原生主体隔离、SVG图像与Markdown/PDF导出。
Markdown导出是含report.md、report.html、JSON与图像的ZIP包；PDF使用部署的Chromium与字体。树、参考线和标签与交互图共用映射规则。

本说明中的测试数据和容量限制不构成生产容量测量；本Feature没有实施标准统计与探索算子库。
