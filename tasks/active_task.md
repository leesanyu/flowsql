# 即时工作台

- WIP=0。2026-12-13 已完成 PCAP 文件通道持久化与备份说明归位。上一项 [SQL 结构化流时间窗口](archive/feat-sql-stream-windows.md) 已归档。
- 本轮仅变更 `README.md`、`docs/npm.md`、`src/tests/test_framework/test_native_deploy_config.cpp` 和本工作台。原有说明和备份表完整移至 NPM 的离线抓包示例之后，首页和专题目录均可直达。部署测试检查新入口和原有全部持久化要求，未改产品逻辑或配置。
- 编译 `test_native_deploy_config` 成功。构建时出现 0.27 秒时间戳偏差，复核目标已是最新且二进制包含新断言。原生定向回归 `20261213T040820Z-5e18cf32` 覆盖部署、SQL 文档和环境检查，3/3 通过，零跳过。正文比对、Markdown 渲染、292 项本地引用、clang-format、范围及 `git diff --check` 均通过。未运行全库或外部服务回归。证据在本地 `evidence/docs-pcap/` 与 `evidence/test-environment/`，不入库。
- 此前已将 `docs/` 顶层 Markdown 由 21 篇归并为 13 篇，保留归档和 NPM 六类实体的 270 项字段定义，README 现在为 99 行。通用平台文档示例及架构验证见本地 `evidence/docs-platform/` 和回归 `20261213T040146Z-e3c17cd8`。
