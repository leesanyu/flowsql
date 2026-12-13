# 智能诊断、受控数据与报告

昨天的订单量下降，主要集中在哪些门店和时段？FlowSQL 可以从获准读取的数据中查找相关记录，对比异常时段与正常时段，并把结论连回表格、图形和原始字段。你可以继续追问一条记录，也可以把证据和人工判断一起保存为报告。

| 你的目标 | 适合的入口 | 得到的结果 |
| --- | --- | --- |
| 围绕一个问题持续调查 | [诊断工作台](#诊断工作台)或独立 Agent | 可追问的会话、采用的分析方法和支持判断的证据 |
| 从已有应用或外置 Agent 读取数据 | [受控数据与 MCP 接入](#受控数据与-mcp-接入) | 在授权和预算内查询，与其他结果关联或执行指定分析方案 |
| 复核过去的判断，向他人交付分析 | [证据与报告](#证据与报告) | 保存时的数据、图表、结论与修订，可离线阅读 |

需要在本机试用时，可按[运行 DNS 诊断示例](#运行-dns-诊断示例)启动整套服务。已有应用只需要受控查询时，可直接[部署受控接口和 MCP](#单独部署受控接口与-mcp)。

## 诊断工作台

工作台可以独立访问，也可嵌入 Web 的「智能诊断」。登录身份决定可见的数据域、会话和报告。只有一个可用域时自动选中。时间、来源和运行批次可作为关注点，Agent 仍能在同一授权域内发现其他相关来源。

可以**直接提出问题**，例如「昨天下午 DNS 的响应是否比前一天慢？哪些域名影响最大？」调查时可分别对比有完整请求和响应的事务、超时和单边观测。只有响应的记录缺少可计算的请求时刻，`latency_ns=NULL` 不能算作零时延。工作台将事实、候选解释、反证和观测缺口分开显示。

也可以**从图表开始调查**。在[数据探索](exploration.md)选中结果对象后，「诊断当前数据」会带入来源、字段、筛选和计算方式。可交接原始字段、组合过滤、常用聚合、排序和行数限制。派生表达式、时间桶、直方图和无法核对的旧快照不支持直接交接。需要重新查询时会标明这是一次新观测。

若要**围绕证据追问**，可以选中某一行、图上的点或一个范围。服务端从保存的记录还原精确数值和 NULL。选区可以限定下一次问题的关注对象。只读「探索证据」可对历史结果重新筛选、排序和绘图，保留原报告及其来源时间。

### 持续调查与恢复

调查记录保留公开计划、实际采用的方法、工具状态、阶段判断和证据。运行中补充的范围经核对后生效，缺少关系定义或必要授权时会提出具体问题。

| 状态 | 含义与可用操作 |
| --- | --- |
| 排队、运行中 | 可以补充信息。关闭网页不取消后台调查，重新连接后可继续阅读。 |
| 等待输入 | 回答当前问题，补充范围或恢复所需授权。 |
| 暂停中、已暂停 | 暂停阻止后续调度，当前操作核对完毕后可选择「继续调查」。 |
| 取消中、已取消 | 已发出的操作仍需核对，确认后才结束。已保存证据保留。 |
| 中断、需要授权 | 服务重启或调用结果未确定时保留原请求身份。恢复授权并明确继续后才会再次调用模型。 |
| 已完成、失败 | 可以回看判断和证据，失败原因在详情中查看。需要报告时可单独生成。 |

专用 Agent 是独立的 Python 服务。程序可用 [Agent 接口](../config/diagnosis-agent/api.schema.json)管理会话、接收事件流、补充问题和请求暂停或取消。会话按主体隔离，事件断线后可重读记录。

### 程序如何接续一次调查

1. 向 Agent 的 `POST /sessions` 提交新的 `request_id`、`text` 和需要的授权上下文 `context`。保留返回的会话 ID，用 `GET /sessions/{id}` 读取当前状态与 `context_revision`。
2. 用 `GET /sessions/{id}/events?after=0` 读取事件，后续从已处理的游标继续。也可用 `Accept: text/event-stream` 订阅，断线后带上 `Last-Event-ID`。若收到 `409 RESYNC_REQUIRED`，先用响应中的快照同步状态。
3. 追问用 `POST /sessions/{id}/messages`。传 `request_id`、`text`、`expected_context_revision`。运行中收到 `202` 只说明已接收，应继续查看消息是否生效或被拒绝。修订冲突时先重新读取会话。
4. 暂停和取消分别提交到 `POST /sessions/{id}/pause`、`POST /sessions/{id}/cancel`，携带请求标识和预期上下文修订。明确继续调查用 `POST /sessions/{id}/continue`。同一请求响应不明时，沿用原标识和原内容核对，避免重复发起调查。

## 分析方法与外置 Agent

工作台的 Skill 库展示可用方法。调查记录中的「已采用」只列出这次实际使用的方法，保留当时的内容和采用原因。

| 内置方法 | 解决的问题 | 需要核对的依据 |
| --- | --- | --- |
| DNS 异常诊断 | 请求变慢、失败或出现重试了吗？ | 事务结果、时延、重试和观测缺口 |
| 跨来源关联 | 同一对象在几份数据中能否对上？ | 实体键、重复值、未匹配行和覆盖率 |
| 时段基线对比 | 观察时段与对照时段的差异有多大？ | 指标口径、样本量、时区和可能推翻解释的证据 |

可用条件见[方法目录](../config/diagnosis-skills/catalog.json)。外置 Agent 可通过[宿主接入包](../config/diagnosis-skills/host-README.md)使用 DNS 诊断 Skill，以独立 MCP 服务访问获准的工具。支持 MCP Apps 的宿主可在内嵌报告里选中对象继续调查，普通客户端也可在独立阅读页打开报告。

## 受控数据与 MCP 接入

普通 HTTP 应用和 MCP 客户端共用一套[数据工具](../config/agent-data-access/api.schema.json)。FlowSQL 控制读取范围、计算预算和结果归属。专用 HTTP 入口通过 `GET /data-access/tools` 提供目录，`POST /data-access/call` 接收工具名和参数。独立 `flowsql-mcp` 提供 `/mcp` 入口，可在没有模型、诊断 Agent 和 Python Worker 的情况下使用。

| 能力 | 允许的范围 |
| --- | --- |
| 发现来源 | 查看已授权对象的结构、字段含义、修订和关系。Kafka 和网卡只公开获准的元数据，不触发消费或采集。 |
| 查询数据 | 对四类数据库的单表或授权视图做只读筛选、分组、聚合与排序。DataFrame 需显式获取快照。客户端不能提交任意 SQL、文件路径或写出目标。 |
| 关联结果 | 在同一主体可读的完整结果间按明确的兼容键做内连接、左连接或双侧比较。NULL 不匹配，重复键保留全部匹配。可继续关联第三份结果。 |
| 派生统计 | 在完整结果上计算比率、指定箱界的直方图或箱线统计，保留输入、参数和范围。分母为零时比率为 NULL。 |
| 固定方案分析 | 仅使用部署方批准的输入、算子、参数和目标，例如对登记的 PCAP 做 DNS 分析。分析清单说明产出了哪些来源，具体记录从相应来源读取。 |

请求以 `request_id` 识别，响应丢失后可以核对原操作。断开客户端连接不会取消业务操作。`read_result` 按页提供类型、数值、范围、计算依据和到期时间。显式 `limit` 或 `offset` 得到的局部结果不能作为完整关联输入。查询超过授权预算时会失败，结果过期后不会自动重新查询。

### 从发现来源到读取结果

对受控 HTTP 服务使用该主体的 Bearer 凭证。先向 `POST /data-access/call` 发送以下请求。返回的域只覆盖该主体获准读取的来源。

```json
{"name":"list_access_domains","arguments":{}}
```

| 步骤 | 工具与参数 | 需要核对的结果 |
| --- | --- | --- |
| 选择数据 | `list_sources` 可传 `domain_id`、`limit`、`offset`。把返回的 `source_ref` 原样交给 `describe_source` | 核对字段 ID、来源修订和操作是否可用。同名字段不能证明存在关联关系。 |
| 请求计算 | `query` 传 `request_id`、`source_ref` 和结构化 `workflow`。DataFrame 还需 `capture_snapshot=true` | 使用实际返回的字段 ID。固定方案先用 `preflight_analysis` 核对，再用 `submit_analysis` 提交。 |
| 取得结果 | 按 `operation_id` 或原 `request_id` 调用 `get_operation`，成功后用 `read_result` 传 `result_ref`、`offset`、`limit` | 读取结果时分页不会改变原计算范围。跨页需要保护时使用 `acquire_result_lease` 和 `release_result_lease`。 |
| 继续分析 | 用 `correlate_results` 关联完整结果，或用 `derive_result` 派生统计 | 核对左右输入的粒度、重复键和未匹配数量。若需长期引用，在有效期内保存证据。 |

例如，要对所有门店做关联，在 `query` 阶段限制为前十家会改变计算范围。可以查询完整结果，再用 `read_result` 每次只取十家查看。若完整结果超过预算，应缩小问题范围或预先聚合。

## 证据与报告

日常调查可以直接回答问题。需要留档时，用户可以请求生成报告、将选定内容固定到草稿，或从 [SQL 结果](sql-workflow.md#任务结果与图表)保存一份独立报告。报告阅读和写入权限单独授予，报告链接本身不授予访问权。

- **证据**保存当时取得的结果、来源和计算范围。若原查询只取前十名，保存的证据仍只代表前十名。关联证据还能追到双方的字段、输入记录数和未匹配数量。
- **阅读与修订**支持表格、交互图形和静态 SVG。缩放和筛选只改变视图，精确值可回到表格核对。用户可调整内容顺序、补充单独标识的人工结论、保存修订或另存副本。修订冲突时保留本地草稿。
- **离线交付**提供包含 Markdown、HTML、JSON 与图像的 ZIP 包，以及 PDF。PDF 需要服务端 Chromium 和中文字体。保存的报告在原始任务过期、源库离线或 Agent 停止后仍可读取。

### 程序保存、修订与导出

部署报告插件后，通过受控服务的 `/data-access/tools` 核对当前主体可用的[报告工具](../config/diagnosis-artifacts/api.schema.json)，沿用 `/data-access/call` 的请求格式。

| 操作 | 输入与约束 |
| --- | --- |
| `save_evidence` | 用 `request_id` 和 `result_ref` 固定已取得的结果，不能自行提交替换行。 |
| `save_task_report` | 提交 `task_id`、`result_id`、`title` 和 `request_id`，从尚可读取的 SQL 结果建立独立报告。 |
| `save_report` | 新建传 `report`、`request_id` 和 `expected_revision=0`。更新时增加 `report_id`，并把当前修订号作为 `expected_revision`。冲突后读取最新修订，再合并或另存。 |
| `get_report` | 只给 `report_id` 读取最新内容。审计或分享某次结论时加上 `revision`，固定到当时的证据和图表。 |
| `export_report` | 指定 `request_id`、`report_id`、`revision` 和 `format`。`markdown` 生成 ZIP，`pdf` 生成 PDF。按原请求标识用 `get_artifact_operation` 核对进度，完成后以 `operation_id` 调用 `read_artifact_export` 分段读取。 |

## 服务与权限

| 部署对象 | 配置依据与边界 |
| --- | --- |
| 受控数据服务 | [部署示例](../config/agent-data-access/deploy.example.yaml)和[主体策略](../config/agent-data-access/policy.example.json)限定可见来源、操作、行数、大小和期限。管理接口与受控客户端分开。 |
| MCP 服务 | [MCP 配置](../config/agent-data-access/mcp.example.json)绑定上游与公开地址。凭证只授予相应主体的工具权限。 |
| 专用 Agent | [服务配置](../config/diagnosis-agent/service.example.json)指定数据服务、持久会话库和每轮预算。[模型配置](../config/diagnosis-skills/models.json)统一管理模型、地址和密钥引用。费用是估算值，实际以服务商账单为准。 |
| 证据与报告 | [产物配置](../config/diagnosis-artifacts/service.example.json)分别授予读写权限。与任务服务分开部署时，`task_upstream` 指向可信的任务入口。可用功能见[报告接口](../config/diagnosis-artifacts/api.schema.json)。 |
| 工作台 | [工作台配置](../config/diagnosis-workspace/service.example.json)指定数据、Agent 和探索服务，[登录配置](../config/diagnosis-workspace/auth.example.json)绑定业务主体。默认原生 Web 的 `workspace_upstream` 指向本机 `18818`，独立页面路径为 `/diagnosis/`，内嵌页面为 `/diagnose`。 |

诊断服务需要单独部署，主站菜单不会自动授予数据权限。各服务的示例地址须与实际部署一致。连接外部模型前应确认所选来源、结果与证据允许发送给该模型。真实凭证保存在服务端环境或受保护文件中。

### 运行 DNS 诊断示例

在 Linux 开发机的仓库根目录使用[本机部署脚本](../tools/diagnosis_manual.py)。准备好[构建环境](building.md)和模型配置引用的私有环境变量。首次启动默认使用[示例 DNS 抓包](../src/tests/data/packets/Dns.pcap)，也可用 `up --models`、`--pcap` 指定已准备的文件。

```bash
python3 tools/diagnosis_manual.py build
python3 tools/diagnosis_manual.py install
python3 tools/diagnosis_manual.py up
python3 tools/diagnosis_manual.py status
```

`build` 构建服务、前端和 Agent 包，`install` 准备独立 Python 环境，`up` 启动服务并准备示例数据。`status` 会检查服务和认证，不发起模型推理。默认可访问 `http://127.0.0.1:18818/diagnosis/` 或 `http://127.0.0.1:18820/diagnose`。示例账号为 `analyst`，登录凭证按 `status` 的提示从本机私有目录取得。

确认允许将所选数据交给配置的模型后再执行 `ask` 或 `chat`，这会产生模型调用。下例随后查看最近会话和已保存的报告。

```bash
python3 tools/diagnosis_manual.py ask '哪些 DNS 请求有响应？哪些缺少计算时延所需的观测？'
python3 tools/diagnosis_manual.py show
python3 tools/diagnosis_manual.py reports
```

用 `python3 tools/diagnosis_manual.py down` 停止这套服务，配置、数据、会话和报告仍保留。默认目录为 `$XDG_DATA_HOME/flowsql/diagnosis-manual`，未设置时位于 `$HOME/.local/share/flowsql/diagnosis-manual`。自定义 `--home` 时各子命令使用同一路径。已有目录复用原配置，试用其他抓包、模型配置或端口时另选一个私有目录。

### 单独部署受控接口与 MCP

只需查询已授权的数据库或 DataFrame 时，可使用[受控服务部署样例](../config/agent-data-access/deploy.example.yaml)。它只加载配置、内置算子、目录、数据库和受控访问插件。报告、NPM 分析和 Agent 需要各自的服务或插件。

1. 在仓库根目录执行 `cmake -B build src` 和 `cmake --build build --target flowsql flowsql_data_access flowsql_config_channel flowsql_builtin flowsql_catalog flowsql_database -j$(nproc)`。
2. 首次部署准备私有 POSIX 目录 `$HOME/.local/share/flowsql/data-access`，权限设为 `0700`，创建 `config/agent-data-access/`、`meta/` 和 `dataframes/`。从[配置目录](../config/agent-data-access/)复制 `api.schema.json`、`deploy.example.yaml` 和 `mcp.example.json` 到同名配置子目录。把 `policy.example.json` 复制为 `meta/data-access-policy.json`，只保留实际获准的来源和操作。将已登记的通道配置放在 `config/flowsql.yml`，保留原有 `dataset_instance_id`。
3. 按策略中的 `token_env` 通过服务环境提供专用凭证。以下命令从仓库根目录执行，在私有目录中启动。保留运行目录，后续启动不覆盖已有策略、状态库和通道身份。

```bash
repo="$PWD"
cd "$HOME/.local/share/flowsql/data-access"
LD_LIBRARY_PATH="$repo/build/output${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" \
  "$repo/build/output/flowsql" --config config/agent-data-access/deploy.example.yaml
```

默认在 `127.0.0.1:18805` 提供受控 HTTP 服务。用 `GET /health` 检查存活，再带认证请求 `GET /data-access/tools` 核对权限。要接入 MCP，在另一个终端从仓库根目录安装[独立包](../src/mcp/pyproject.toml)。

```bash
python3 -m venv "$HOME/.local/share/flowsql/mcp-venv"
"$HOME/.local/share/flowsql/mcp-venv/bin/python" -m pip install ./src/mcp
```

把 `upstream_url` 指向上面的受控服务，`public_url` 填客户端访问的完整 `/mcp` 地址。为每个主体分别提供 `token_env` 和 `upstream_token_env` 指定的两份不同凭证，两端主体要一致。按需配置精确的 `allowed_origins`，远程访问使用 HTTPS。确认配置后执行以下命令。

```bash
cd "$HOME/.local/share/flowsql/data-access"
"$HOME/.local/share/flowsql/mcp-venv/bin/flowsql-mcp" --config config/agent-data-access/mcp.example.json
```

默认 MCP 地址为 `http://127.0.0.1:18804/mcp`。访问同端口 `/ready` 检查受控上游及凭证是否就绪。组合其他服务时先核对端口，例如独立 Agent 与受控服务的样例都使用 `18805`，同机运行需分配不同端口并同步上游地址。
