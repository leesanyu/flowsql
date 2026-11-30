# FlowSQL 外置诊断宿主接入包

本包包含 DNS 诊断 Skill、模型配置、Schema、标准库接入工具及文件摘要。
使用 Python 3.10 或更新版本；启动宿主还需安装 Codex CLI，业务调查需要另行部署 FlowSQL MCP 和产物服务。
当前接入工具在原生 Linux/WSL 验证，Skill 内容身份与宿主包发布身份分别记录在清单中。

## 配置模型

编辑 `config/diagnosis-skills/models.json`：`codex.model` 为模型名，`base_url` 为 API 基础地址，
`api_key_ref` 为 `env:变量名` 或 `file:私有密钥路径`。不要在基础地址上再添加 `/responses`。
文件引用的相对路径相对于模型配置文件；密钥文件必须为0600，保存在支持Unix权限的文件系统。
默认模型为 `gpt-6.1-sol`，已配置的网关使用 Responses API；用户可以按提供方修改模型和地址。

默认从 `FLOWSQL_MODEL_API_KEY` 读取Key。在启动工具的同一终端隐藏输入：

```bash
read -rs -p 'API Key: ' FLOWSQL_MODEL_API_KEY
export FLOWSQL_MODEL_API_KEY
```

也可把配置中的 `api_key_ref` 改为 `file:/your/private/model-api-key`，不需要把Key放入配置。
模板、Schema、程序和Skill可以归档发布；实际Key由部署环境管理，不属于发布包。

```bash
python3 tools/diagnosis_models.py validate
python3 tools/diagnosis_models.py probe
```

`validate`只校验配置，不读取Key或调用模型。`probe`发送一次“只回复OK”的请求，不调用业务工具，
检查HTTP200、流式完成事件及返回模型；错误非零退出，不重试或跟随重定向。默认总预算180秒，
连接/读取最多20秒并受剩余预算限制，`--timeout`可缩短预算；返回的费用估算来自配置，真实账单为未知。
`pricing`为每百万token的输入/缓存输入/输出估价，绑定所选模型，须按供应商实际口径维护。
切换模型还须确认该提供方支持的推理强度；工具不会自动换模型或协议。

## 启动外置宿主

先把 `skills/flowsql-dns-diagnosis` 复制到调查项目的 `.agents/skills/`。
在该项目的 `.codex/config.toml` 设置实际FlowSQL MCP地址和主体认证环境引用，例如：

```toml
[mcp_servers.flowsql]
url = "https://your-flowsql-host/mcp"
bearer_token_env_var = "FLOWSQL_MCP_TOKEN"
tool_input_schema_max_bytes = 131072
```

`FLOWSQL_MCP_TOKEN` 是 FlowSQL 工具权限，和模型Key不同，由服务部署者提供。
进入调查项目，通过包内工具启动真实Codex；把下列路径替换为解包目录：

```bash
python3 /your/package/tools/diagnosis_models.py codex --config /your/package/config/diagnosis-skills/models.json -- exec "用 flowsql-dns-diagnosis 调查当前授权范围并保存报告"
```

工具仅把模型、推理强度、提供方地址交给外置宿主，模型Key只进入子进程环境，不改宿主全局配置。
Codex自身的文件/工具审批仍按用户配置执行。接入后核对实际读取Skill并调用FlowSQL工具，
不能把probe成功当作完整诊断或MCP Apps验收。

MCPJam可用同一模型和API地址设置OpenAI-compatible自定义提供方，使用Responses协议；
其会话、安装和MCP连接由宿主管理。当前网关仅完成最小模型请求，尚未据此声明MCPJam续查全链路通过。

## 核对发布物

`manifest.json`的`files`列出全部受管文件SHA256，`content_sha256`标识该配置/CLI/Skill组合。
`skills/flowsql-dns-diagnosis/package.json`保留Skill自身身份。部署前核对摘要；本地修改模型配置后
文件摘要会变化，应保存部署配置与所用原始包身份，不能再把修改后的配置当作原始发布模板。
发布包不需要开发机的临时目录、npm缓存或测试日志即可执行上述配置与接入步骤。
