# 即时工作台

2026-12-19 WIP=0，数据库间有界批量传输已完成并归档。

## 完成结果

- 四种数据库均实现逐批读取，直传统一经过源端读取、目标确认和可选快照留存。
- 必测方向 SQLite→独立 SQLite、SQLite→ClickHouse、MySQL→PostgreSQL、PostgreSQL→MySQL、ClickHouse→SQLite 均通过。
- 预算默认 128 KiB 单批、4 MiB 总在途。报告包含读取、转换、IPC、目标参数、快照和受管总峰值。
- 事务目标按提交确认，ClickHouse 按同步 INSERT 响应确认。未知结果停止传输，不自动重试。SQLite 同物理关系拒绝，MySQL 目标限定 InnoDB。
- Web 结果支持 summary、snapshot、零行和完整快照。快照逐批落地临时 Arrow 文件。配额或存储失败返回 RESULT_CAPTURE_FAILED，并保留已确认交付范围。
- SQL 工作流文档已补充语法、限制和性能口径。规格已移入 tasks/archive，backlog 已标记完成。

## 验收证据

- route3.test：相关 CTest 6/6 通过。
- pg.test：数据库传输及环境预检 2/2 通过。
- matrix-*.jsonl、verify_matrix.log：五方向 20 组，窄宽行各覆盖超过预算 10 倍和 100 倍，20/20 独立连接校验通过。
- performance.sha256：最终产物摘要。
- clang-format、git diff --check：通过。
