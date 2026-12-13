# Feature：诊断模型配置与正式交付（diagnosis-model-release）

状态：`[x]` T1～T3全部完成并归档；优先级P1；创建日期：2026-11-30。
依赖[外置Agent与Skills](../archive/feat-diagnosis-skills.md)；不实施专用Agent或诊断工作台。

## 业务意图与 Non-Goals

让外置诊断的部署者和验收人员通过正式管理的模型、网关及秘密引用配置启动宿主、检查接入，
从可重复构建的分发包取得同一配置和工具，清理开发机临时目录后仍可独立部署和复验。

- 不交付F4/F5、模型选择GUI、通用模型代理或新的Agent运行时。
- 不改Skill方法、工具权限、DNS指标、评分与原有完整验收记录。
- 不将真实Key、机器绝对路径、私有会话或运行日志打入分发包。
- 不发起正式发布、Git提交/推送或未经本次变更影响的全仓/付费评测。

## 核心数据与接口契约

| 数据/入口 | 当前契约 |
| --- | --- |
| `ModelConfiguration` | JSON根为`codex/apps`；codex含model/profile/reasoning_effort/base_url/api_key_ref/pricing，apps含model_id/model_label/provider；Schema和标准库加载器共同约束当前格式 |
| 正式配置源 | `config/diagnosis-skills/models.json`；默认gpt-6.1-sol及用户已验证的Codex网关，Key为环境引用；用户可复制配置并改用私有文件引用 |
| 秘密引用 | `env:NAME`或`file:path`，文件相对模型配置本身，要求私有权限；不在加载/显示配置时读取，只在调用时解析，不把Key放入参数、结果和包 |
| 测试接入 | 测试environment的`models`仅为模型配置路径字符串；不接受旧内联对象；冻结时复制模型文档、重定位秘密引用并记录摘要，模型变化不影响数据库/Kafka资源身份 |
| 产品CLI | `diagnosis_models.py validate/probe/codex --config path`；validate不调用模型，probe一次有界Responses请求且禁重定向，codex把同配置交给真实外置CLI；无配置时定位随包模板 |
| 发布包 | `flowsql-diagnosis-host.tar.gz`，含CLI、模型配置/Schema、安装说明、完整Skill及SHA256清单；包身份覆盖全部内容，原Skill内容身份独立保留 |
| 费用 | 单价为可修改估算，绑定模型；测试未知价格前置失败，产品不将估算当实际账单；API200须包含完成事件及匹配模型方可通过probe |

公共Python接口：`ModelConfiguration(path)`、`.data`、`.codex_runtime(require_pricing)`、`.apps_runtime()`、`.probe(timeout)`；失败使用明确配置/认证/网络/协议错误，结果不含凭证。
测试冻结接口：`frozen_configuration(config, models_path)`返回仅引用冻结模型文件的环境配置；两份配置皆不含秘密正文。

## 主链路

1. 用户从分发包读取/修改models配置，绑定环境或文件Key → validate → probe或启动Codex → 加载随包Skill并连接F1/F2；发布步骤不依赖仓库或临时npm路径。
2. 统一测试环境引用同一模型文件 → 冻结两份配置与秘密引用 → 当前宿主测试使用同参数 → 记录模型身份/用量/结果，资源身份保持独立。

## Feature Tasks

- [x] **T1：交付产品与验收共用的正式模型契约，使网关、模型和秘密引用只有一个配置来源且运行快照可复现。**
  覆盖配置/引用校验、相对路径冻结、秘密保护、资源复用及受影响回归。
- [x] **T2：交付可独立使用的宿主接入工具及可重复分发包，使发布物完整携带配置、Skills和可核查身份。**
  覆盖标准库独立CLI、实际模型请求/失败语义、宿主参数、包内容/身份、仓库外解包和关闭测试时构建。
- [x] **T3：交付正式使用说明和归档验收，使维护者能从仓库复建交付、部署配置并区分实测与未验证能力。**
  更新文档/需求池、执行冻结定向清单和一次真实网关最小probe，归档Feature；不将协议探针写成业务全链路通过。

## 验收锚点

- 配置Schema/加载器、错误/重复字段、非法URL/秘密引用、价格绑定和旧内联格式拒绝有机器断言。
- 测试引用正式源，冻结后修改原配置不影响运行；模型或密钥路径不改变受管服务身份，相对文件Key从原模型目录解析。
- 产品probe在本地HTTP夹具验证认证、路径/模型、SSE完成、模型错配、401/403/404、重定向拒绝和秘密脱敏；未知账单不写零。
- 包至少两次字节一致，全部内容可按清单重算；改变CLI或配置改变发布身份；解包后无仓库PYTHONPATH可校验/运行，启动假宿主确认参数与环境且秘密不入参数。
- CMake正常入口及BUILD_TESTING=OFF均提供产品包target，主运行配置产物包含正式诊断模板；不以未构建的源码目录代替发布物。
- 定向配置/fixture/runner/cleanup/Skill/模型单测与新增包测试全部通过，无环境跳过；格式和本次diff通过。
- 实际网关/gpt-6.1-sol只验一次最小请求，完整Codex调查和MCPJam续查经此网关仍独立标为未验证。

## 完成证据

2026-11-30完成T1～T3：正式模型源、Schema、标准库接入CLI、可复建宿主包、运行配置初始化与完整文档已交付；未实施F4/F5。正式入口见[使用说明](../../docs/diagnosis.md#分析方法与外置-agent)。

| 范围 | 验收结果 |
| --- | --- |
| 唯一模型源 | 测试environment仅接受模型文件引用，旧内联对象拒绝；模型/Key文件相对路径、双配置快照、原文档变更不影响冻结内容、服务资源身份不受模型切换影响均通过 |
| 产品工具 | validate无Key可运行；probe核对完整流式事件和实际模型，覆盖401/403/404/重定向/模型错配/缺失完成/非法JSON/超时；codex启动参数和环境绑定、秘密脱敏通过 |
| 正式构建 | `cmake -B build src`及四个冻结target成功；全新BUILD_TESTING=OFF仍提供并成功构建两个产品包与runtime配置；重复构建保留运维修改 |
| 仓库外使用 | 解包后`python -I`且空PYTHONPATH执行validate及本地SSE probe成功，包文件清单可重算，两次构建字节一致，CLI/模型模板变化改变发布身份 |
| 完整定向回归 | 标准run `20261130T102513Z-ac535cfb`：11项选择/执行/通过一致，0失败/跳过/未执行，源码和产物摘要稳定 |
| 真实网关 | 正式CLI通过用户指定私有Key文件向Codex网关发送一次最小请求，HTTP200、response.completed、模型gpt-6.1-sol、输出OK；3.326秒、输入4158（缓存4158）/输出5，按配置估价$0.0009316、实际账单未知 |
| 质量和范围 | 新产品模块/包/诊断测试Ruff全绿，JSON格式与diff检查通过；共享工具23条既有lint告警无新增，其他任务改动保持；不声明全仓零告警 |

发布物：`build/output/flowsql-diagnosis-host.tar.gz`，产品版本0.5.0；清单内容身份`56fdb865aefa930f3b3494c5311a609ed0b258b5d88280e9fb632f29a133b6ed`，归档文件SHA256 `402c9475e0268c9f5e1f37501fda465fcecc13316e9a2544c4d76cf8b2e8310d`。
Skill身份保持`055c74aafe79ed87a779b1db97638bbda30efda40b9582732f6567d2e2f24e43`，原F3完整验收记录保持，不借新接口探针重写历史。

首次无测试构建暴露版本记录源码生成时机问题（target_sources引用尚不存在文件）；最小调整为配置阶段生成同内容文件，新增跨子目录首次构建及重复配置断言，并纳入版本/发布回归。首轮失败和随后成功均保留，未放宽断言。

真实Codex完整调查与MCPJam续查经此网关、其他模型/网关/系统、容器和正式对外发布仍未验证。估价保留F3口径，不代表供应商定价或账单。实际Key不进仓库或包；本机部署配置只使用秘密引用。不提交、推送或正式发布。
原始日志、复建快照和产物摘要保存在`evidence/diagnosis-model-release/`（本地缓存、不入库），仓库配置、CLI、包构建和使用说明不依赖该缓存。
