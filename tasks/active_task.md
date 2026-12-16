# 即时工作台 · 当前无执行中切片

2026-12-16 已完成并归档 [算子执行与恢复策略声明](archive/feat-operator-execution-policy.md) T1～T3。WIP=0，按授权停止，未进入下一 Feature。

## 最近一次验收

在仓库根目录原生执行，`cmake -B build src`。使用共享依赖缓存及本地构建工具临时路径转写。原生测试配置由统一环境派生，`FLOWSQL_TEST_CONFIG` 指向 `evidence/database-native-query/implementation/environment.json`，依赖和资源锁按 `config/testing/dependencies.json`。三库使用受管专用库，预检只核实连接和查询，实际读写由夹具执行。其余使用本地 SQLite、测试插件和模拟输入。

`BACKEND_FILTER=^(test_npm_result_backends|test_baseliner_recovery|test_baseliner_lifecycle)$`

清单依据为共享的块调度及结果出口（含 Kafka 模拟）、长期任务及存储、NPM 实际结果和多库核验、基线声明和检查点、配置字典推导及 Task 结果传递。根目录 cmake --build build --target flowsql_config_channel/fast flowsql_npm_basic/fast flowsql_baseliner/fast flowsql_scheduler/fast 和下列 24 个同名测试 /fast 目标，按依赖分组并行。tools/test.sh doctor --location native --filter "$BACKEND_FILTER" --jobs 1，同前 3 个外部用例。taskset -c 0-3 tools/test.sh all --location native --filter "$POLICY_FILTER" --jobs 1，核对 summary 和源码/产物摘要。必需项全部实际执行并零跳过才勾选 T3 和归档，否则留在当前切片处理。

`POLICY_FILTER=^(test_npm_basic|test_npm_result_sqlite|test_npm_result_backends|test_baseliner_operator|test_baseliner_recovery|test_baseliner_lifecycle|test_baseliner_contract_invocation|test_scheduler_e2e|test_scheduler_mutation_guard|test_netadapter_web_e2e|test_durable_jobs|test_durable_job_store|test_kafka_execution|test_kafka_sink_scheduler|test_npm_data_contract|test_npm_result_semantics|test_operator_contract_check|test_operator_contract_output|test_operator_contract_outputs|test_operator_contract_block|test_operator_contract_execution|test_task_result_execution|test_kafka_packet_npm|test_kafka_packet_sink_scheduler)$`

## 已核实结果

- 最终运行 `20261216T102104Z-98973395` 选中并执行 38 项，24 个业务测试和 14 个环境检查全部通过，无失败、跳过或未执行。前后源码与产物清单逐项相同。格式化变动行、两个新头文件及 `git diff --check` 均通过。
- 覆盖执行声明、前台与托管隔离、动态插件、重启派发、待核对、互斥和基线检查点。三库为 MySQL、PostgreSQL、ClickHouse。Kafka 和网卡使用模拟输入，未执行真实集群、物理采集或全仓回归。
- 首轮 37/38 发现 Kafka 原始包测试仍按异步终态判断模式冲突。已核实提交即拒绝、零任务登记和零消费。专项复验发现空周期的未绑定 `MAX` 无返回类型，改为严格断言超过进度上限的记录数为零。专项和完整清单重新通过。
- 本地证据未入库，`evidence/operator-execution-policy/` 保留分轮工作台、构建与测试日志和摘要核对，`evidence/test-environment/20261216T102104Z-98973395/summary.json` 提供最终清单。
