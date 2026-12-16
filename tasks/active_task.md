# 即时工作台

2026-12-16，WIP=0。[托管数据集元数据](archive/feat-managed-dataset-metadata.md) T1～T3 已验收并归档。只交付结构与来源核验，未进入发布进度或非网络指标轮询任务。未提交。

- 本机定向验收共 30 个业务用例，覆盖 SQLite、MySQL、PostgreSQL、ClickHouse、独立插件、字典及受影响的读写与调度。最终批次 40/40（22 个业务用例、18 个环境或夹具检查），另 8 个用例在对应切片通过。无失败、无跳过，前后源码和构建产物哈希一致。未执行全仓测试或镜像启动。
- 已修复只读夹具的写端连接池释放时机，并按工作区隔离 Baseliner 测试登记库。零售目录接入前后 311 份公共及生产源码哈希不变，变动行格式和 git diff --check 通过。
- 可复核清单、命令、各轮边界与结果在本地 `evidence/managed-dataset-metadata/{execution.md,acceptance.json}` 和 `evidence/test-environment/20261216T123214Z-53211fc0/summary.json`，未入库。
