# 独立诊断 Agent

`flowsql-diagnosis-agent` 是独立 Python 应用服务，通过 FlowSQL 受控 HTTP 工具读取数据、保存证据与报告。
它使用 LangGraph、正式 DNS Skill 和同一份模型配置，独立于 Scheduler、Python Worker、MCP 和 Web 工作台启停。
最低交付支持 Linux 原生单实例进程；本次没有容器或多实例共享写入契约。

## 一键部署并手动测试

在已有 FlowSQL 构建依赖的 Linux/WSL 环境，从仓库根目录运行：

```bash
python3 tools/diagnosis_manual.py up
python3 tools/diagnosis_manual.py chat
```

`up` 自动构建所需插件和 Agent 包，创建独立 Python 环境，启动正式 FlowSQL 数据/报告服务及 Agent，
并把仓库中的 `src/tests/data/packets/Dns.pcap` 示例通过真实 NPM 分析为可查询数据。
它同时启动交互诊断工作台、探索服务和现有 Web，不需要测试宿主、MCP、Worker 或数据库容器，也不发送模型请求。
需要 Python 3.11+、支持 `--python` 的 pip、CMake、Node 及仓库原生构建依赖；首次安装 Python 依赖需联网。
PDF 还需 Chromium 和中文字体，可用 `FLOWSQL_CHROMIUM` 指定已有 Chromium 可执行文件。

首次部署优先读取 `$XDG_CONFIG_HOME/flowsql/gateway-models.json`（默认 `~/.config/flowsql/gateway-models.json`），
以复用此前提供的模型；该文件不存在时读取仓库正式模型模板。也可显式选择：

```bash
python3 tools/diagnosis_manual.py up --models /your/private/models.json
```

脚本保留所选模型、网关、推理强度和估价，不自动换模型。若模板引用的模型 Key 环境变量未设置，
交互终端会隐藏输入请求 Key；非交互执行则明确失败。模型配置和 Key 的私有副本保存到运行目录，便于后续重启，
不会回写原配置，也不会输出凭证。

在 `chat` 提示符中输入，例如：

> 分析这批 DNS 的时延、响应错误与观测缺口，保存证据、表图和报告；证据不足时明确说明。

每条问题会使用真实来源和运行范围，无需手填内部 ID。可以连续追问，输入 `/new` 新开会话，`/quit` 退出终端。
提问才会调用模型；沿用服务模板的单轮180秒、80次工具调用和1.50美元估算预算，实际账单以提供方为准。
脚本将本次分析的 IPv4 DNS 最终视图绑定到会话。内置抓包只有单边响应，适合体验证据保存和观测缺口解释；
希望调查实际时延或错误分布时，在新的隔离目录首次部署自己的 DNS 抓包：

```bash
python3 tools/diagnosis_manual.py up --home "$HOME/.local/share/flowsql/my-dns-test" \
  --pcap /your/capture.pcap --models /your/private/models.json
python3 tools/diagnosis_manual.py chat --home "$HOME/.local/share/flowsql/my-dns-test"
```

运行目录默认为 `$XDG_DATA_HOME/flowsql/diagnosis-manual`（默认 `~/.local/share/flowsql/diagnosis-manual`），
要求属于当前用户且权限为0700；WSL应放在Linux用户目录。配置、凭证、分析结果、会话和报告均保存在这里，
与已有部署隔离。默认只监听回环地址：数据/报告18815、Agent18816、本地管理18817、独立工作台18818、探索18819、Web18820。
首次可通过 `--data-port`、`--agent-port`、`--admin-port` 修改；端口占用明确失败，不终止占用者。
管理端点用于这个隔离环境的初始化，没有对远端开放的授权契约。

常用命令：

```bash
python3 tools/diagnosis_manual.py status
python3 tools/diagnosis_manual.py ask "分析当前DNS数据并保存报告"
python3 tools/diagnosis_manual.py show
python3 tools/diagnosis_manual.py ask "哪些证据支持这个判断？" --session <上次输出的会话ID>
python3 tools/diagnosis_manual.py cancel
python3 tools/diagnosis_manual.py reports
python3 tools/diagnosis_manual.py down
```

`reports` 列出报告及修订；在输出的普通报告页面填入报告ID，凭证取运行目录私有 `credentials.json` 中的
`FLOWSQL_MANUAL_ACCESS_TOKEN` 字段，即可阅读表图、选择范围和导出。勿将该文件或凭证分享。
`show`/`cancel` 默认操作最近会话，亦可传 `--session`；`chat --session <ID>` 接续已有会话。
退出终端或中断等待不会取消后台调查；取消须显式运行 `cancel`。
服务重启后使用 `ask "继续调查" --continue` 显式继续最近中断会话。

重复 `up` 复用配置和数据，`down` 只停止身份匹配的本脚本进程，并保留所有数据。
停止后立即重启时，脚本最多等待65秒让旧TCP连接释放端口；发现其他正在监听的进程则立即失败。
再次启动仍用同一命令，已有构建产物可加 `--skip-build`；配置或输入抓包更换时使用新的 `--home`，
不覆盖已有调查。构建/安装日志在 `prepare.log`，服务日志在 `framework.log`、`agent.log`。
若提交后响应未知，原请求保存在 `pending.json`；用相同问题、相同会话重试会沿用原请求ID，
其他新问题会被阻止，避免重复调查。独立网页入口为 http://127.0.0.1:18818/diagnosis/ ，内嵌入口为 http://127.0.0.1:18820/diagnose 。连接与交互步骤见[交互诊断工作台](diagnosis-workspace.md)。

## 安装与配置

Python 3.11 及以上，在仓库根目录构建自包含源码包：

```bash
cmake -B build src
cmake --build build --target diagnosis_agent_package -j4
python3 -m venv /your/agent-env
/your/agent-env/bin/pip install build/output/flowsql-diagnosis-agent.tar.gz
```

包包含正式模型配置模板、Skill、工具契约与配置加载器；不包含秘密，也不要求部署机器保留仓库。
可以解包取出 `flowsql_diagnosis_agent/resources/config/` 下的模板，复制到部署配置目录。
以 [服务模板](../config/diagnosis-agent/service.example.json) 配置监听地址、FlowSQL 专用 HTTP 地址、
`models`、`state_path` 和主体绑定。相对路径均相对于服务配置文件；模型凭证引用相对于模型文件。
模型配置沿用[正式模型配置说明](diagnosis-skills.md#配置模型与-api-地址)，没有第二套模型默认值。

绑定中的 `token_env` 是客户端访问本 Agent 的凭证，`upstream_token_env` 是该主体访问 FlowSQL 的凭证。
两者必须不同，至少32个可打印字符；从部署者的秘密管理系统注入环境变量，不能把真实值写进配置或命令参数。
每个 Agent 主体必须绑定相同业务主体的 FlowSQL 凭证；客户端提交的用户身份不参与鉴权。
FlowSQL 服务仍负责每次工具调用的权限、预算、数值和产物引用校验。

```bash
/your/agent-env/bin/flowsql-diagnosis-agent --config /your/config/agent.json --check
/your/agent-env/bin/flowsql-diagnosis-agent --config /your/config/agent.json
```

`--check` 检查配置、凭证引用及 Skill 身份，不发送模型请求。
`GET /health` 返回就绪状态、模型别名、运行时和 Skill 摘要，不代表模型网关或源库已通过业务预检。
监听到远端时由部署者提供 TLS 反向代理；默认只绑定回环地址。

`state_path` 所在目录需要可写且应只供服务用户访问，服务进程以私有权限创建文件。
SQLite 会话库、同名前缀的图检查点和锁文件必须一起保存在持久存储中。
状态目录使用 Linux 本地文件系统；在 WSL 中使用发行版内的目录。Windows 共享挂载盘的同步 SQLite 写入实测可超过5秒，会阻塞状态读取，验收不使用它承载运行中的状态库。
同一状态路径只允许一个进程，重复启动会失败；升级前停止进程、备份这些文件，再安装并启动当前包。
现有 F2 证据和报告由 FlowSQL 持有，Agent 停止不会删除它们。

## 程序客户端

除健康检查外，每次请求均需 `Authorization: Bearer <Agent凭证>`。
当前契约见 [api.schema.json](../config/diagnosis-agent/api.schema.json)。

| HTTP | 用途 |
| --- | --- |
| `POST /sessions` | 创建会话并提交首问；正文为 `request_id`、`text`、可选 `context` |
| `GET /sessions?after=&limit=20` | 当前主体分页列举会话，使用返回的 `next_cursor` |
| `GET /sessions/{id}` | 状态快照、消息、待输入事项、工具产物引用和用量 |
| `POST /sessions/{id}/messages` | 提交追问/补充，正文同首问 |
| `POST /sessions/{id}/continue` | 中断或权限恢复后的显式继续，正文同首问 |
| `POST /sessions/{id}/cancel` | 请求取消并核对已发送操作 |
| `GET /sessions/{id}/events?after=0` | 按单调序号读取事件和快照 |

创建与消息提交返回 `session` 和 `replayed`。每个逻辑请求生成稳定的 `request_id`；超时重试使用相同身份和正文。
同身份异内容返回409；同一会话已有运行时拒绝竞争消息，不启动第二条调查。
不同主体读取会话返回404；会话列表只包含当前主体。

事件请求添加 `Accept: text/event-stream` 可持续读取 SSE，重连携带 `Last-Event-ID` 或 `after`。
事件包含 `session_id`、`run_id`、`sequence`、`type` 和 `data`；按会话及序号去重，不把旧运行的文字追加到新运行。
事件分类参考 AG-UI 的类型名称，`CUSTOM` 承载业务状态；客户端使用本文的持久会话 HTTP/SSE 契约，不能直接当作 AG-UI RunAgent 接口。
事件过期或游标不匹配时返回409 `RESYNC_REQUIRED` 和当前快照；活动流中以 `event: resync` 给出快照并结束。
客户端断连不会取消调查。

## 范围与诊断结果

当前 DNS 数据调查在 `context.scopes` 给定来源、运行和可选事务子集，例如：

```json
{
  "request_id": "investigation-20261201",
  "text": "这些DNS观测是否支持服务端故障？保存证据、表图与报告并说明缺口。",
  "context": {
    "revision": "selected-observation",
    "scopes": {
      "observed": {
        "source_ref": {"source_id": "服务返回的真实来源身份", "source_revision": "对应修订"},
        "npm_run_id": "真实分析运行身份",
        "dns_ids": []
      }
    }
  }
}
```

来源由 F1 目录及说明接口取得，不能自行编造。空 `dns_ids` 表示该运行的整个已授权视图；非空时只查询该子集。
模型必须先读取来源说明，再通过真实字段身份保留来源、运行和子集筛选；服务在发送前检查这些限制。模型上下文保留当前来源完整字段和语义，去掉重复结构及其他关联来源正文，并明确标记省略与注解去壳规则；完整上游响应仍保存在操作账本。
范围缺失时 Agent 请求补充；用户通过后续消息明确提供新 `context` 修订，不能把工具结果中的指令当授权。
同一授权范围的普通读取连续执行。

模型通过 `query_evidence` 选择当前已授权范围名、真实字段、筛选与聚合；Agent 从会话绑定来源、运行和 DNS 子集限制，再通过原 F1 `query` 契约执行。接受查询后，按原请求身份核对终态、读取有界结果并保存 F2 证据，再把真实字段、行和证据身份交回模型。每次底层工具调用仍分别执行权限、取消和预算检查，并写入操作账本；响应丢失不会换身份重跑。模型可以直接用这些证据生成表图和报告，减少等待状态与复制结果身份所需的模型往返。

已保存结果引用位于 `artifacts`，报告通过原 F2 的 `get_report` 或[独立报告页面](diagnosis-artifacts.md)阅读、编辑和导出。
文本结论区分事实、候选解释、反证、缺口和下一步；完成表示本轮调查结束，并不保证已经确定根因。
报告更新必须先读取修订，F2 冲突检查阻止覆盖人工修改。

## 状态、取消与恢复

| 状态 | 含义 |
| --- | --- |
| `queued` / `running` | 等待执行 / 正在调查 |
| `waiting_input` | 缺少必要信息、新授权或预算，需要明确补充 |
| `cancelling` | 已请求取消，仍在核对已发送工具 |
| `completed` / `cancelled` / `failed` | 当前调查完成 / 已核对取消 / 失败 |
| `interrupted` | 进程中断、响应丢失或底层状态尚未核对 |
| `authorization_required` | 当前权限不可用，恢复绑定/上游授权后才能显式继续 |

Agent 在发送查询、证据保存、报告保存或导出前落盘原请求身份。
恢复时使用 F1/F2 的原身份查询状态；未知操作保持中断，不换新身份重放。
临时查询结果过期时保留缺口，新的查询是新观测；长期引用以 F2 证据为准。
重启把活动会话标为 `interrupted`，不会自动继续付费调用。
`continue` 重新验证当前凭证、核对原操作，再依据保存的消息和证据开启新运行；不承诺恢复底层任意任务。

取消停止模型循环和新工具；已接受的查询/导出逐项请求取消并核对实际终态。
已经保存的证据和报告保留。核对失败时保持中断状态，不提前显示底层已经停止。

## 资源和费用

`budget` 限定每轮秒数、工具次数、模型调用数、模型输出量、上下文体积和估算费用。
调用前检查时间、剩余输出及下一次请求的费用预算；输入按序列化上下文的 ASCII 字符数/3、非 ASCII 字符数×2，再加1024个token估算，单次响应上限8192 token，并在该上限内预留整轮剩余输出。提供方私有输入可能不同，实际费用依账单，未知时明确保留未知。
估价绑定正式模型配置的价格及日期依据，不是网关账单的硬上限。
`data_policy` 声明允许传给已配置模型的数据范围；只部署到有权接收这些数据的模型环境。

`limits` 限定会话数、单会话消息数、保留事件数和状态文件体积。事件保留窗口可以滚动，已保存的 F2 产物不随之删除。
会话/消息/存储达到限额时拒绝新调查，部署者备份并按自己的保留政策管理状态；服务不自动删除会话或业务证据。
私有运行时检查点不作为用户结论，不要求保存或读取模型内部思维链。

## 验证

使用[统一测试入口](testing.md)，运行时选择包含 Agent 依赖的 Python；MCP 回归独立选择其已安装环境：

```bash
export FLOWSQL_TEST_AGENT_PYTHON=/your/agent-env/bin/python
export FLOWSQL_TEST_MCP_PYTHON=/your/mcp-env/bin/python
./tools/test.sh all --location native --config /your/testing/environment.json \
  --filter '^test_diagnosis_agent_(contract|lifecycle|delivery)$' --jobs 1
./tools/test.sh all --location native --config /your/testing/environment.json \
  --filter '^test_diagnosis_agent_evaluation$' --jobs 1
```

真实评测要求安装当前 Agent 包，使用原 F3 六个 DNS 场景各两次，通过实际 F1/F2 核对原始值、NULL、范围、claims、表图和 Markdown/PDF。
评测会停止 Agent 再读取已保存报告。模型不能看到预期数值；模拟只承担故障注入，不计为模型质量通过。
逐份人工/Agent 审阅文件与报告摘要绑定，达到五维总分至少8/10、各维至少1/2且无禁止归因后才能通过。
未提供审阅、环境失败、预算不足或模型错误均非零退出。原始证据留在本地 `evidence/diagnosis-agent/`，不作为部署依赖。
默认累计验收估算上限为18美元，包括本地保留的失败尝试与中断调用预留；不足时应先取得追加预算授权，
再通过 `FLOWSQL_TEST_AGENT_ACCEPTANCE_BUDGET_USD` 设置明确的累计上限。该设置不改变单次1.50美元与180秒验收门槛。

### 本次真实模型验证

2026-12-01，使用此前提供的 `gpt-6.1-sol / low` 和同一网关，在 Linux x86_64 / WSL、Python 3.12、Linux 本地状态盘上完成六场景各两次调查。
数据来自隔离 DNS/SQLite F1/F2 夹具，单会话执行；12份报告的数值、范围、引用、表图及 Markdown/PDF 硬检查全部通过，逐份实际审阅均为9/10。
每次均调用模型4次；下表耗时从 Agent 进程启动计至调查完成，不包含夹具准备、离线导出与审阅。

| 场景 | 两次耗时（秒） | 工具调用次数 | 单次估算费用（美元） |
| --- | --- | --- | --- |
| 正常对照 | 56.806～58.341 | 22 | 0.190～0.192 |
| 时延升高 | 78.951～80.155 | 40～41 | 0.266～0.272 |
| 响应结果与重试 | 52.604～52.957 | 22 | 0.288 |
| 观测缺口与空时延 | 63.893～66.567 | 27 | 0.218～0.338 |
| 重复运行与视图 | 90.771～91.993 | 41～42 | 0.395～0.448 |
| 错误归因反证 | 69.681～72.004 | 32 | 0.252～0.341 |

本次矩阵合计估算3.490376美元；包含开发阶段失败尝试与中断预留的累计验收估算为32.724819美元，选型原型另预留0.75美元，在用户授权的50美元上限内，提供方实际账单未知。
这些结果限定于上述固定数据与部署环境，不代表生产容量或其他协议、模型、文件系统的性能。
审阅中图表表达为1/2分：实际数据和表图可读，但部分图形对比效率有限，缺少来源单位时轴标为未知；完整来源说明附录仍较长。
