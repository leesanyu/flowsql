# 测试环境与命令

`tools/test.sh` 从仓库根目录使用已有 [CMake 构建](building.md)，按所选测试准备隔离资源。服务、身份和地址来自[运行时配置](../config/testing/environment.json)，每项测试需要的服务、执行位置和资源锁见[依赖清单](../config/testing/dependencies.json)。

## 选择范围

| 入口 | 用途 |
| --- | --- |
| `tools/test.sh unit` | 只选未登记外部或专用夹具依赖的本地用例。 |
| `tools/test.sh doctor` | 只读检查已有依赖的配置、连接、认证和元数据。不会创建表或 Topic、消费、发布或提交位点。 |
| `tools/test.sh integration` | 运行依赖清单中的用例，包括只需本机服务和隔离夹具的测试。 |
| `tools/test.sh all` | 同时选择以上两类测试。无筛选时覆盖全部注册用例，适用于明确需要全量检查的场景。 |

`--filter` 接受测试名正则表达式，所需的环境检查会自动加入。`--location native` 从原生环境访问服务，`--location docker` 使用容器网络。位置要符合依赖清单。`--jobs 1` 适合串行运行。

```bash
tools/test.sh all --location native --filter '^test_sql_workflow_' --jobs 1
tools/test.sh doctor --location native --filter '^test_mysql$'
tools/test.sh integration --location native --filter '^test_mysql$' --jobs 1
```

第一条覆盖 [SQL 文档与示例](sql-workflow.md#查询示例)，使用临时 SQLite、文件和本地服务。后两条分别检查已有 MySQL 环境和运行集成用例。`doctor` 显示的 `unverified` 表示还没有证实相应读写能力。

## 依赖与隔离

`--config` 或 `FLOWSQL_TEST_CONFIG` 可选择另一份环境文件。`managed=false` 表示使用已准备的外部测试资源。私有状态默认放在 `/tmp/flowsql-test-<uid>/`，可用 `FLOWSQL_TEST_STATE` 指向支持 Linux 私有权限的目录。凭证使用受保护文件或环境变量引用，不写入仓库、命令行和日志。

| 选中的范围 | 额外条件 |
| --- | --- |
| 原生插件和 HTTP | 对应的 `build/output` 产物、临时目录和本地端口。 |
| 浏览器与图表 | Node、项目依赖和 Playwright Chromium，可用 `FLOWSQL_TEST_CHROMIUM` 选择浏览器。[探索](exploration.md)的多库用例还需要对应的测试库。 |
| 数据库 | 受管环境需要 Docker CLI、Compose 和 Docker socket。容器内使用服务名，原生进程使用配置声明的发布端口。涉及写入、建表或取消的用例需要相应测试库权限。 |
| Kafka | 按所选认证准备 Broker、信任材料、KDC 或 OIDC 服务。原生真实认证矩阵需要 JRE 21、OpenSSL、Python cryptography 和 MIT Kerberos 工具。流窗口用例使用独立双分区 Topic 和专用消费组。 |
| 诊断与报告 | `FLOWSQL_TEST_AGENT_PYTHON`、`FLOWSQL_TEST_MCP_PYTHON` 分别选择独立 Python 环境。PDF 依赖 Chromium、中文字体和 `pdftotext`。真实模型测试使用统一配置的[模型引用](diagnosis.md#服务与权限)，会产生实际费用。 |
| 镜像和部署 | 构建上下文单测需要 Python `docker==7.1.0`，无需 Docker Engine。真实容器测试需要相应的镜像和引擎权限。 |

Kafka 容器认证用例使用以下本地镜像。它们只在相关清单需要时构建。

```bash
python3 tools/release.py image --tag flowsql:test-runtime
docker build --build-arg CLIENT_IMAGE=flowsql:test-runtime \
  -f src/tests/test_kafka_connection_auth/Dockerfile.auth-harness \
  -t flowsql:test-harness .
```

## 结果与常见问题

每次运行的 `evidence/test-environment/<run_id>/summary.json` 列出选中、实际执行、通过、失败、跳过和未执行的用例，脱敏日志位于同目录。必要依赖失败、跳过或漏执行会返回非零。构建或修改源码会影响运行前后的摘要核对。

| 返回类别 | 下一步 |
| --- | --- |
| config_missing / config_invalid | 核对配置版本、字段、凭证引用和 fixture 复用身份；配置改变时选择新的测试项目。 |
| execution_denied | 核对当前进程的本地 socket/Docker socket 权限或工具执行权限。 |
| artifact_missing | 构建对应目标或准备声明的固定镜像/运行工具。 |
| authentication_failed | 核对同一凭证引用与已有测试卷内身份；禁止猜密码或清卷绕过。 |
| database_missing / permission_denied | 核对测试库角色与授权；外部模式由测试资源管理员准备。 |
| network_unreachable / broker_address_unreachable | 从当前测试位置核对发布端点或服务名，以及 Kafka 返回的 broker 地址。 |
| tls_validation_failed / mechanism_unavailable | 核对 CA、SAN、安全协议、服务端机制与客户端能力；保持校验开启。 |
| kerberos_unavailable / token_service_unavailable / credential_expired | 核对独立身份服务、信任与续期，初次认证成功不能替代续期验收。 |
| preparation_timeout / test_failed | 查看该轮脱敏日志与明确失败阶段，修复后重跑相同选择。 |
| resource_busy | 等待该项目测试结束，核对卷/网络引用；不要强制清理正在使用的项目。 |

## 清理测试资源

`tools/test.sh cleanup --project flowsql_test` 默认只预览，项目名应与环境文件相符。追加 `--apply` 会删除该测试项目的容器、卷及其中的数据和网络。清理使用项目独占锁，资源仍被使用时会拒绝操作。此入口只管理受管 Docker 资源，不会终止原生 Kafka 进程。
