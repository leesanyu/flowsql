# 外置 Agent 诊断与 Skills

FlowSQL 为使用通用 Agent 调查网络数据的用户提供 DNS 诊断 Skill。它使用已授权的 FlowSQL MCP 工具，保存真实证据、表格、图形和报告，让用户在普通网页或支持 MCP Apps 的宿主里选中对象继续调查。

## 安装与连接

构建完整宿主接入包（配置、标准库CLI、Skill、使用说明和SHA256清单）：

```bash
cmake -B build src
cmake --build build --target diagnosis_host_package -j4
```

产物为 `build/output/flowsql-diagnosis-host.tar.gz`。解包后的 `README.md` 给出独立使用步骤，
无需保留开发机临时目录；Python 3.10+ 可直接运行包内工具，启动Codex需另行安装宿主。
`diagnosis_host_package` 和下述 Skill 包目标在 `BUILD_TESTING=OFF` 时仍可构建。
包清单分别记录整个配置/工具组合与Skill自身内容身份，模板或程序变更可追溯；真实Key不在包内。

先完成[受控数据与 MCP 接入](agent-data-access.md)和[诊断证据、图表与报告](diagnosis-artifacts.md)的服务部署。宿主使用独立安装的 `flowsql-mcp` HTTP 端点，并配置对应主体的 Bearer token。MCP 地址通常形如 `http://your-host:your-port/mcp`；它与 MCPJam 自己的网页地址是两个不同端点。

构建可重复的技能包：

```bash
cmake -B build src
cmake --build build --target diagnosis_skills_package -j4
```

产物为 `build/output/flowsql-dns-diagnosis.tar.gz`，包含 Skill、调查说明和内容摘要。也可以直接复制源码目录；以支持项目级 Agent Skills 的宿主为例，在自己的项目根目录执行：

```bash
mkdir -p .agents/skills
cp -R /absolute/path/to/flowsql/skills/flowsql-dns-diagnosis .agents/skills/
```

Codex CLI 的本项目配置示例：

```toml
[mcp_servers.flowsql]
url = "http://your-host:your-port/mcp"
bearer_token_env_var = "FLOWSQL_MCP_TOKEN"
tool_input_schema_max_bytes = 131072
```

在启动宿主的进程环境中提供 `FLOWSQL_MCP_TOKEN`，不要把实际 token 写入 Skill、报告或示例配置。宿主的项目加载规则仍需按其实际设置确认；接入后检查它实际读取了 `flowsql-dns-diagnosis/SKILL.md` 及调查说明，且能调用 `describe_source`，不能仅凭安装目录存在认定方法已加载。

在 MCPJam Inspector 3.26.0 中，进入 **Connect → Add Server**，选择 HTTP，填写 FlowSQL MCP 地址，在 **Authentication → Bearer Token** 中配置服务颁发的 token，连接后检查工具列表。**Playground** 中选择单个 **MCPJam** 客户端，调用 `get_report` 并填写当前主体已保存的报告 ID，即可加载内嵌表图。不要把 MCPJam 启动链接中的会话 token 当作 FlowSQL Bearer token。若 MCPJam 重启，使用其终端输出的新私有链接重新进入。

## 发起调查与阅读结果

例如：

> 用 flowsql-dns-diagnosis 调查这次 DNS 时延是否比对照升高。只检查当前授权的抓包和运行范围，给出表格、合适的图形、反证和缺口，保存报告。不能确定发生在哪一段时明确说明。

Skill 提供调查方法；字段身份、单位、运行和来源范围从 FlowSQL 的当前说明取得。Agent 将事实、候选解释、反证、缺口和下一步保存到报告，数值声明引用实际证据单元格。`query_only`、`response_only`、截断、NULL、非零 RCODE 和重试各有不同含义，不能直接写成网络丢包或服务端故障；多个运行及 `history`、`latest`、`final` 视图不能直接相加。

已有来源和运行范围时，Agent 直接描述指定来源并保留这些身份；只有来源未知时才分页发现。来源说明中的其他运行或示例不能替换本次调查范围，查询空集也不代表可以换范围查找。

报告可从普通阅读页打开并下载 Markdown 离线包或 PDF，步骤见[报告使用说明](diagnosis-artifacts.md)。历史报告只读取保存的数据；缺少源服务仍能阅读已存证据，重新调查则需要对应来源仍可用且授权有效。

## 选中对象继续调查

普通宿主中，打开报告页，选择表格行或图形范围，点击复制追问，将文本粘贴回已连接 FlowSQL 的 Agent。页面保存 Selection 引用；Agent 通过 `get_selection` 读取真实选区，并以精确实体和运行身份重新查询。用户无需手填内部字段或拼接筛选条件。

支持 MCP Apps 的宿主会从 `get_report` 的 `ui://flowsql/report` 资源加载自包含页面。在内嵌表格或图形中选择对象后，等待“选区已保存并更新上下文”，再点“继续调查所选范围”。页面通过宿主调用工具，不在 iframe 中配置凭证；宿主收到准确选区及有界的来源、字段和原查询范围，查询时仍由服务端核验主体、来源与修订。

Apps 上下文最多 16 KiB，超过时要求缩小选区。对于不能承载完整来源说明和校验载荷的宿主，续查把新查询直接保存为证据并加入报告，让页面展示新表；模型只对实际读取的原选区值作结论，明确保留新结果和来源语义的读取缺口。无法映射来源时说明缺口，不扩大调查范围。

宿主停止生成不等于取消 FlowSQL 的后台操作。需要停止查询/分析时调用 `cancel_operation`，并通过 `get_operation` 核对终态；导出使用 `cancel_artifact_export`。Skill 不拥有绕过宿主或服务端权限的能力。

## 已验证的接入范围

| 路径               | 实测宿主                                       | 已验证能力                                                                                  | 限制                                                           |
| ------------------ | ---------------------------------------------- | ------------------------------------------------------------------------------------------- | -------------------------------------------------------------- |
| 标准 MCP 与 Skills | Codex CLI 0.172.0 / 模型配置别名 `gpt-6.1-sol` | 实际加载方法、DNS 查询、表图/报告、普通页面选区回传、报告更新、Markdown/PDF、权限与错误边界 | 提供方实际账单可能不可见；其他模型与宿主未据此声明通过         |
| MCP Apps           | MCPJam Inspector 3.26.0 / Claude Haiku 5.5     | 实际内嵌表图、选行、上下文回传、模型精确查询、保存新证据及报告修订、历史表图保留            | 访客额度、输入上限及登录由宿主控制；测试使用单个 MCPJam 客户端 |

不支持 MCP Apps 的宿主使用普通报告页。MCPJam 的其他客户端外观不代表已在真实 Claude、ChatGPT 或 Cursor 应用中完成验收；这些独立应用未验证。模型裁判不是数值和权限正确性的唯一依据。

## 配置模型与 API 地址

产品唯一模型配置为 [models.json](../config/diagnosis-skills/models.json)，机器契约为
[models.schema.json](../config/diagnosis-skills/models.schema.json)，加载与宿主接入工具为
[diagnosis_models.py](../tools/diagnosis_models.py)。这些文件和工具都随宿主接入包分发，不依赖本机私有配置才能复建。
当前模板为 `gpt-6.1-sol`、推理强度 `low`、基础地址 `https://api.kbsfdxc.com/backend-api/codex`，
Key引用为 `env:FLOWSQL_MODEL_API_KEY`。部署者可以修改模型、网关和引用；模板的网关仅完成最小Responses请求，
完整Codex调查与MCPJam续查经该网关仍未验证，上表保留此前真正测过的宿主组合。

复制模型文件到部署配置目录后修改，例如：

```json
{
  "codex": {
    "model": "gpt-6.1-sol",
    "profile": null,
    "reasoning_effort": "low",
    "base_url": "https://your-gateway.example/v1",
    "api_key_ref": "file:/your/private/model-api-key",
    "pricing": {
      "model": "gpt-6.1-sol",
      "input_usd": 4,
      "cached_input_usd": 0.2,
      "output_usd": 20,
      "basis": "示例估算单价；运行前按实际提供方修改"
    }
  },
  "apps": {
    "model_id": "gpt-6.1-sol",
    "model_label": "GPT-6.1 Sol",
    "provider": "openai"
  }
}
```

`base_url` 填API基础地址，按提供方要求保留 `/v1`、`/backend-api/codex` 等路径；
工具追加 `/responses`，地址中不放密钥。Codex和probe使用Responses协议。
[OpenAI配置参考](https://learn.chatgpt.com/docs/config-file/config-reference)说明宿主的提供方配置。
`base_url=null` 沿用Codex现有提供方与认证，此时probe因无明确地址失败；
指定地址而`api_key_ref=null`为匿名，不自动转发原宿主密钥。`profile`选择现有宿主配置档，
模型和推理强度仍以此产品配置为准；启动工具不修改宿主全局配置。

`api_key_ref`为 `env:变量名` 或 `file:路径`，相对文件路径相对于模型配置文件自身。
密钥文件须为0600，放在支持Unix权限的目录（例如WSL主目录），不要依赖Windows挂载盘的chmod。
默认环境引用可在同一终端隐藏输入：

```bash
read -rs -p '模型 API Key: ' FLOWSQL_MODEL_API_KEY
export FLOWSQL_MODEL_API_KEY
python3 tools/diagnosis_models.py validate
python3 tools/diagnosis_models.py probe
```

`validate`只读取非秘密配置；`probe`发送一次“只回复OK”的请求，禁重定向、无重试、无业务工具，
必须收到匹配模型的完整事件及OK输出才通过。默认总预算180秒，连接/读取最多20秒且受剩余预算限制，
用 `--timeout 30` 可缩短预算。认证/网关/网络/协议错误非零退出，密钥和远端错误正文不进入结果。
自定义文件使用 `--config /absolute/path/models.json`。

进入已配置MCP和Skills的调查项目，通过正式工具启动真实宿主：

```bash
python3 /absolute/path/tools/diagnosis_models.py codex --config /absolute/path/models.json -- exec "用 flowsql-dns-diagnosis 调查当前授权范围并保存报告"
```

模型Key仅通过子进程环境传递，FlowSQL MCP主体token仍独立管理。完整安装和调用方式也随包写在
[宿主接入说明](../config/diagnosis-skills/host-README.md)中。MCPJam可设置同模型/API地址的OpenAI-compatible
自定义提供方并使用Responses协议；测试程序在隔离宿主中设置该提供方、发送前核对实际模型/地址，
不改用户正在使用的会话。启动、选择和额度仍由宿主控制，不可用时明确失败，不换模型。

`pricing`依次为每百万token的非缓存输入、缓存输入和输出美元估价，`basis`说明来源。
它必须绑定当前模型；默认保留F3当时估价，并非本网关实时价格或账单。`pricing=null`表示未知：
产品启动/probe仍可用并记录未知估算，有美元预算的标准宿主测试会在调用前失败。
真实账单始终单独记录，不能用本地估价保证供应商扣费上限。

## 验收使用同一模型配置

统一测试配置 [environment.json](../config/testing/environment.json) 的 `models` 是**模型配置文件路径**，
默认 `../diagnosis-skills/models.json`，相对测试环境文件解析。测试不再接受内联模型对象，
不维护第二套默认模型或网关。私有测试环境只需把该路径改为自己部署的模型文件；
`tools/test.sh --config`依然选择整个测试环境文件，产品CLI的`--config`选择模型文件。
运行时冻结两份配置并保持文件Key原绑定；只更换模型不改变数据库/Kafka资源身份。

只验配置/包/调用契约，不发送付费模型请求：

```bash
tools/test.sh all --location native \
  --filter '^(test_environment_config|test_diagnosis_skills|test_diagnosis_evaluation_unit|test_diagnosis_models)$' --jobs 1
```

主构建的 `flowsql_runtime_config` 初始化 `build/output/config/diagnosis-skills/models.json`，后续构建保留运维修改；
Schema随构建同步。宿主接入包始终取仓库模板重新生成，不把本机改过的运行配置和Key误打入包。
部署时保存原包清单与本地配置；修改模板后的文件摘要变化不代表仍是原包发布身份。

## 重复评测

固定清单为 `config/diagnosis-skills/evaluation.json`：正常对照、升高时延、响应结果、观测缺口、重复运行/视图、反证六个场景，各运行两次；IPv6 调试场景不混入这 12 次成绩。模型只接收问题和真实范围，不接收预期数值。独立断言从实际保存的原始事务复核数值、NULL、筛选范围、引用、权限，以及真实表图与 Markdown/PDF。

正式清单显式使用运行时配置中的模型与推理强度（默认 `low`），不被测试内部常量覆盖。每个场景使用独立的真实 DNS/F1/F2/MCP 夹具和存储，同一场景的两次重复共用该夹具；保留产品每主体未过期导出文件 64 MiB 的限额。

每次预算为 180 秒、80 个工具调用和估算 1.50 美元，总估算 18 美元；硬性失败必须为零，事实、反证、缺口、展示和下一步各 0～2 分，每份至少 8/10 且每项至少 1 分。当前自动验收采用逐份、留理由的 Agent 审阅，明确标记为 `documented_agent_review`，不冒充人工评审。实际账单未知时记录 `unknown`，估算单列。

重跑会累计同一评测目录下先前请求的已知估算，单列无法取得估算的超时请求，不删除失败或把未知费用写成零。技能内容改变后重新执行完整清单，旧包的局部通过不计入新包成绩。

2026-11-30 在原生 WSL/Linux、上述 Codex/模型与低推理配置、固定隔离 DNS/SQLite 负载上，12/12 通过全部硬检查，逐份 Agent 审阅为 9～10/10，24 个 Markdown/PDF 文件均实际下载并核验。每次模型调用耗时 58.352～92.748 秒（平均 81.538 秒，不含随后独立的导出检查），业务工具调用 14～36 次；本轮估算 $3.496236，包含先前失败重跑的 T4 已知估算累计 $13.1835864，另有 4 次请求估算未知，实际账单均未知。这是固定小样本的实测结果，不构成其他模型、宿主、负载或生产容量保证。图形审阅的主要限制是部分分置图没有统一尺度；观测缺口报告对单边响应重试零值的解释仍可更充分。

在原生验收环境中，配置已独立安装的 MCP Python，然后运行：

```bash
FLOWSQL_TEST_MCP_PYTHON=/absolute/path/to/installed-venv/bin/python \
  tools/test.sh all --location native \
  --filter '^(test_diagnosis_skills|test_diagnosis_evaluation_unit|test_diagnosis_evaluation)$' --jobs 1
```

该入口调用真实 Codex 和已配置的模型提供方，要求已有可用凭证、Node、原生 Chromium 及 PDF 中文字体；只使用隔离的固定 DNS/SQLite 资源。运行后逐份检查当前运行目录里的 `report.json`、`evidence.json`、真实工具轨迹和导出文件，写入带报告摘要的 `review.json`；评分文件的每个维度需含 `score`、`reason`，每条禁止归因需含 `violated:false` 和理由。验收器等待评分并核对所有 12 份摘要；缺失、低分、失败和环境阻塞均非零退出。完整运行摘要和构建身份留在本地 `evidence/`，不作为使用者运行服务的依赖。
