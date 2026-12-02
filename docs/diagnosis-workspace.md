# 交互诊断工作台

工作台将连续对话、真实表图、保存证据和报告编排放在同一页面。专用 Agent 仍是独立 Python 进程；
工作台通过框架插件接入现有数据、产物和探索服务。当前诊断方法面向公开 DNS 结果关系。

## 一键启动与连接

在 Linux/WSL 仓库根目录运行：

```bash
python3 tools/diagnosis_manual.py up
```

脚本构建并启动正式数据/报告服务、Agent、探索服务、工作台和现有 Web，把示例抓包通过真实 NPM 分析为公开结果。
启动不调用模型。模型、Key、运行目录、抓包选择及终端命令见[独立 Agent](diagnosis-agent.md)。
构建期间详细输出写入运行目录的`prepare.log`，终端会在进入安装和启动阶段时继续显示状态。
默认运行目录可用以下命令查看实时进度；使用`--home`时换成对应目录：

```bash
tail -f ~/.local/share/flowsql/diagnosis-manual/prepare.log
```

等终端打印“部署完成”后，再运行`python3 tools/diagnosis_manual.py status`检查五个进程与HTTP就绪状态。
默认入口：

| 入口 | 地址 |
| --- | --- |
| 独立诊断工作台 | http://127.0.0.1:18818/diagnosis/ |
| Web 内嵌诊断 | http://127.0.0.1:18820/diagnose |
| 数据探索 | http://127.0.0.1:18820/explore |

原有主系统继续使用8081端口，智能诊断入口为 http://127.0.0.1:8081/diagnose 。
原生部署模板的Web已设置`workspace_upstream=http://127.0.0.1:18818`；
先完成上述一键部署以启动诊断后端，再用`./start.sh`启动主系统，即可从原菜单进入。
18820是单独的手测Web入口。诊断页面使用其配置的后端来源目录、会话与报告；接入主Web不自动注册主系统的其他来源。

已经运行主系统时，更新部署配置后需同步并重启主系统；不必重新安装前端依赖：

```bash
cmake --build build --target flowsql_runtime_config -j4
# 在原主系统终端按 Ctrl+C 停止后重新执行
./start.sh
```

主系统只运行一套；`./start.sh`在当前终端前台运行，结束时在该终端按`Ctrl+C`。
再次启动前先停止原实例。`DEFAULT_STATE_ALREADY_IN_USE`表示另一进程正在占用Kafka默认状态；
同时出现`18900: address already in use`时，应核对原主系统及其Worker是否仍在运行。
这类重复启动通过停止原实例处理，保留现有Kafka状态和数据。

若使用`--workspace-port`改变工作台端口，同步调整主Web的`workspace_upstream`。
`WORKSPACE_NOT_CONFIGURED`表示当前Web加载的配置缺少此项，应同步配置并重启；
`WORKSPACE_UNAVAILABLE`表示上游连接失败，应检查诊断后端的`status`与日志。

在“数据来源”卡片点击“连接服务”（页面顶部也有同一入口），默认地址使用同源适配入口，无需修改。
未连接时来源与批次选择框不可用；连接时显示加载状态，成功后显示可选来源数。
若显示“来源加载失败”，核对凭证与服务后点击“重新连接服务”；“没有可选的数据来源”表示当前凭证下目录为空，需核对来源配置与访问权限。
数据凭证取私有运行目录
`credentials.json` 的 `FLOWSQL_MANUAL_ACCESS_TOKEN`，Agent 凭证取 `FLOWSQL_MANUAL_AGENT_TOKEN`。
默认运行目录为 `~/.local/share/flowsql/diagnosis-manual`；凭证输入后只保留在当前页面内存，刷新需要重新连接。
模型 Key 由 Agent 管理，不能填到浏览器。URL 不携带凭证。
点击“连接”后会分页读取来源目录，加载完成后弹窗关闭；较大的目录需要等待。
随后从“数据来源”选择公开DNS结果关系，再选择实际运行批次即可提问。

首次部署可用 `--workspace-port`、`--exploration-port`、`--web-port` 修改页面端口；数据/Agent/管理端口也可分别配置。
再次 `up` 复用当前配置；`status` 查看全部服务，`down` 停止本脚本进程并保留会话、数据和报告。
若有早期终端试用目录，先备份并一次性补齐当前部署配置中的六个端口，或使用新的 `--home`；产品只支持当前配置契约。

## 从问题或探索开始

独立页面连接后，选择公开 DNS 来源及运行批次，再输入问题。页面显示调查状态、工具进度、回答、缺口和保存的表图。
取消按钮发送实际取消请求；重启中断的调查需要点击“明确继续调查”。仅关闭浏览器不会取消后台任务。

在探索页选择公开 DNS 视图并绘图，点击“选择对象”打开面板，选择实际结果对象，再点击“诊断当前数据”。
工作台核对实际来源身份、结构和字段，展示筛选及工作流，确认后生成新观测。返回探索保留原页面；
再次展开工作台沿用原会话。已有调查运行时，须先完成或取消，再重新核对新的探索范围。

对默认 DNS 抓包样本，可依次选择横轴 `outcome`、聚合 `count`、纵轴 `entity_instance_id`，再点击“绘图”。
该口径统计有实体身份的记录；示例结果为1条 `response_only`，`latency_ns=NULL` 不代表零时延。
大整数时间戳不适合默认定量聚合；合成“行数”产生的表达式不在当前交接子集中，使用明确原始字段计数。

目前交接支持原始字段、过滤组合、count/distinctCount/sum/mean/min/max 聚合、排序和 limit。
派生字段、表达式、时间桶、直方图以及不能核验租约的旧 DataFrame 快照会明确拒绝交接并保留原上下文。
页面传递的行数据不进入证据链；没有可核验保存结果时会通过受控查询生成新证据，并明确标记新观测。
不同来源即使名称相同也不能替代。

## 核对表图并追问

表格排序筛选和图形缩放只改变展示。表格“选择此行”、真实图形点击及支持图形的框选，会保存 F2 Selection。
服务端从保存证据绑定原始字段；下次追问使用原来源、批次、固定筛选与选区的交集，模型不能删除这些范围约束。
不能映射回原始字段的派生选区会说明缺口，不自动扩大查询。

画布复用产物服务的八类图形及表格、文字；单位、NULL、精确数值、保存范围及证据摘要可核对。
新调查执行时，当前画布等待本轮产物；此前报告仍可从历史列表阅读。刷新和断线使用持久事件游标，
过期游标使用服务端快照同步，旧会话的迟到响应不会覆盖当前画布。发送结果未知时只能按原请求重试。

点击“探索证据”打开只读证据探索，可选择过滤、排序及表格/柱状/折线/散点/饼图。
计算复用现有 DataFrame workflow 引擎，数据只来自当前主体获准读取的 F2 保存证据，最多10,000行、8MiB。
整数及 NULL 保留，高精度小数支持现有引擎38位精度；超限或不支持类型明确失败。重复图形坐标须选择系列或进一步过滤，
不隐式聚合。结果显示输入证据 ID、输入摘要和计算口径；源库离线仍能操作，不改写原报告，也不以“最新数据”替换历史。
“回到诊断会话”关闭只读探索；顶部“返回探索”回到原探索页面，二者分别保留各自状态。

## 编排、保存与导出

使用“固定此内容到报告草稿”或“编排报告 / 编辑结论”，选择内容块、上下移动、修改标题并填写人工结论。
可以从多个保存报告固定内容；原始证据和已保存事实保留，人工结论单独标识，作者信息记录依据的报告与修订。
“保存报告修订”携带预期修订；“另存报告副本”创建独立报告。修订冲突保留本地草稿并展示服务端版本，
可先查看该版本、另存副本，或明确以当前修订作为新的保存依据，不自动覆盖他人修改。
草稿与待保存请求保存在当前标签页的 sessionStorage，凭证不在其中；放弃草稿会清除本地草稿。

保存后直接使用现有“导出 Markdown 包 / PDF”。页面显示生成、取消、下载及服务端文件有效期，
下载验证分块、大小和 SHA256；失败不会重新调查。PDF 需要服务端 Chromium 和中文字体。
Agent 不可用时，报告阅读、编辑和导出仍可使用；来源变化不会改变保存的历史证据。

## 独立构建与部署

```bash
cmake -B build src
cmake --build build --target flowsql_diagnosis_workspace diagnosis_workspace_package -j4
```

输出 `build/output/libflowsql_diagnosis_workspace.so` 及 `build/output/flowsql-diagnosis-workspace.tar.gz`。
静态包解压得到 `diagnosis/`，包括已打包 JS/CSS 和配置；部署时无需源码、Node 或现有 Web 外壳。
仍需正式 FlowSQL 框架及其运行库、F1/F2、独立 F4 和探索服务。框架按正常 IPlugin 批次生命周期加载工作台 `.so`。
以[服务选项模板](../config/diagnosis-workspace/service.example.json)配置插件：

- `static_dir` 指向解压的 `diagnosis/`，`host`/`port` 控制工作台监听。
- `data_url` 指向正式 F1/F2，`agent_url` 指向 F4，`exploration_url` 指向现有探索服务；它们是固定服务端上游，不能由请求指定。
- 当前原生适配上游为 HTTP，远程访问可在统一反向代理提供 HTTPS；浏览器只访问部署者配置的公开入口。

`diagnosis/config.json` 配置浏览器的 `data_url`、`agent_url`、`exploration_url`、`trusted_origins`。
默认 `data_url=""`、`agent_url="/agent"`、`exploration_url="/exploration/"` 使用同源适配，
其中数据地址是同时提供工作台来源接口与 F2 工具的公开适配入口，不能直接换成只提供 F1 的地址。
跨域公开地址须由部署网关提供相应认证和 CORS 契约；默认推荐同源部署。
`trusted_origins` 是额外允许嵌入的完整 HTTP/HTTPS origin，不含路径；同一配置也生成服务端 frame-ancestors 策略，修改后重启工作台。
窗口消息仅接受这些来源及已知父窗口/opener，不使用通配目标。

现有 Web 插件设置 `workspace_upstream=http://host:port` 并保持 `visualization_upstream`，
菜单 `/diagnose` 即嵌入同一包。独立工作台不要求 Web 运行。浏览器来源发现仅开放受控目录、描述和服务端生成的批次枚举；
通用查询仍由 F4 经 F1 执行，工作台代理只允许 F2 产物工具。

当前交付为 Linux 原生单实例部署和 SQLite/DNS 双入口验收，不声明其他数据库、容器或协议矩阵已经验证。
