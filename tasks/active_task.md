# 即时工作台

- 状态：已完成，WIP=0。
- 关联：已归档 Feature builtin-python-operators 的部署文件清理；不新增 Feature Task。
- 用户授权：explore_chisquare.py 若与内置算子冲突则删除。
- Atomic Slice：移除已确认占用 explore.chisquare 身份的扩展文件；时间盒 2026-12-12 16:54～17:04（UTC+8）。
- 业务意图：实际部署目录不再用用户扩展重复注册内置卡方算子。
- Non-Goals：不改生产代码、其他扩展、目录或数据库，不重启/刷新现有运行服务，不提交/推送。
- 允许文件：tasks/active_task.md、build/output/operators/explore_chisquare.py（先备份到 evidence 再删除）；证据写入 evidence/builtin-python-operators/conflict-cleanup/。
- 已核查契约：目标装饰器 category=explore、name=chisquare，与 statistical_operator.IMPLEMENTED 中 explore.chisquare 一致；注册器拒绝跨组件重复身份。
- 验收命令：PYTHONDONTWRITEBYTECODE=1 PYTHONPATH=build/output/python python3 运行独立 OperatorRegistry.discover(build/output/operators)，删除前记录重复身份错误，删除后断言 explore.chisquare 只有一项且 builtin=true、十一项内置完整；核对其他文件摘要、目标已不存在、备份摘要一致，git diff --check。
- 依赖与位置：本机现有 Worker Python 环境与部署模块，实际扩展目录；无 HTTP/数据库/Kafka/外部服务，不启动 Worker 或修改运行服务。
- 编译/回归选择：只清理运行目录中的 .py 扩展文件，生产源码与编译产物未变；用真实部署模块扫描验证，不重建 C++ 或重复已通过的功能矩阵。
- 停止条件：删除目标文件、实际扫描及摘要检查通过后记录完成并恢复 WIP=0。

## 完成证据

- 删除前独立注册器实际复现 duplicate operator identity across components，目标装饰器与内置 explore.chisquare 身份一致，核查结果 before.json。
- 先按原字节备份到 evidence/builtin-python-operators/conflict-cleanup/explore_chisquare.py，再删除 build/output/operators/explore_chisquare.py，备份 SHA256 与删除前相同。
- 删除后对实际部署目录 discover 通过：十一项内置完整，explore.chisquare 仅一项且 builtin=true，其他文件摘要完全未变；结果 after.json。
- 未修改生产源码/编译产物、其他扩展和运行服务，未提交/推送；当前清理切片完成。
