# 即时工作台

- 状态：已完成，WIP=0；当前无待执行 Atomic Slice。
- 关联 Feature：[Web 页面统一整改](archive/feat-web-ui-consistency.md) T5 浅色主题截图反馈。
- 时间盒：2026-12-11 16:45～17:10（UTC+8），在本时间盒内完成。
- 业务意图：浅色控制台的正文、表头、状态和启用操作清晰可读，保留深色主题配色。
- Non-Goals：不调整业务、布局、字号、操作路径或独立探索/诊断/报告配色；不提交或推送。
- 样式契约：仅 `html:not(.dark)` 映射 Element Plus 的文字、背景、状态、边界和悬停色；复用公共语义色。实际文字对比度至少 4.5、输入边界至少 3；禁用状态单独表达，不套用启用断言。
- 允许修改：本文件、`tasks/archive/feat-web-ui-consistency.md`、`docs/web-interface.md`、`src/frontend/src/style.css`、`src/tests/test_config_channel/web_ui_browser.mjs`。其余未提交整改保持原样。
- 依赖：原生 Node/Chromium、隔离 SQLite/HTTP 测试宿主和受管 Python 组件；配置及 fixture 沿用统一测试环境。只读现有本机服务用于截图，不改服务或用户数据；runner 期间源码与产物保持不变。

## 本轮交付

- 正文与启用操作使用深色文字；表头、搜索提示、灰色和绿色状态标签清晰可读，表格分隔线及输入边界更明确。
- 明确普通、悬停和按下状态的颜色组合；颜色仍表达既有状态语义，不新增说明块或布局容器。
- 浅色规则独立限定，不修改深色配色；实际内置算子场景的代表控件在移除本轮浅色规则前后，深色计算样式一致。
- [页面说明](../docs/web-interface.md)和[归档记录](archive/feat-web-ui-consistency.md)已更新；本轮之前的数量及结果页修正继续保留。

## 冻结验收与结果

- `cmake --build build --target flowsql_frontend -j4` 通过，保留既有 Vite 大包提示；`node --check src/tests/test_config_channel/web_ui_browser.mjs` 与 `git diff --check` 通过。
- 完整冻结范围：`tools/test.sh all --location native --filter '^(test_web_ui_browser|test_metadata_operator_browser|test_operator_contract_browser|test_task_result_browser|test_data_semantics_browser)$' --jobs 1`。
- runner `20261211T085408Z-37105301` 中语义管理、算子契约、算子说明编辑和 SQL 结果四项通过，保留真实编辑/草稿/契约/历史/重启/数据与图表断言；数量专项扩展的对比度用例曾读到过渡色，首次失败已保留，不计为通过。
- 核查实际主题过渡：继承颜色的过渡比背景更晚结束，固定延迟和强制结束单批动画都不能可靠取得稳定颜色；将专项改为等待实际 CSS 过渡结束，未放宽 4.5/3 阈值，生产 CSS 未再改变。
- `tools/test.sh all --location native --filter '^test_web_ui_browser$' --jobs 1`：最终 runner `20261211T090218Z-b861e125` 的专项及 fixture **2/2 通过，零跳过**；专项内部 **15/15**，48 张三窗口/两主题截图和 24 组浅色对比度检查通过，保留既有数量、发布、删除、草稿及错误恢复断言。
- 404 个稳定状态文字样本的最低实际对比度为 4.56；12 个输入边界样本最低 3.04。代表启用按钮的实际悬停也通过相同阈值。
- 实际本机页面前后测量：表头 2.89→4.71，正文/操作 5.74→14.84，绿色状态 2.08→4.56，灰色标签 2.80→4.71，搜索提示 2.30→5.25。同场景浅色截图已核查。
- 两次 runner 的源码/产物摘要前后一致；本轮增量与允许文件边界核对通过。
- 证据缓存在忽略的 `evidence/web-ui-consistency/light-theme/`：改前文件与实测、实际页面前后截图、过渡跟踪、首次失败、构建与回归、增量 Diff、最终验收和范围核对。管理专项原始矩阵及实际颜色样本位于 `evidence/web-ui-consistency/management/`，均不入库。
- 只声明所选五项前端回归已复测；未扩大到独立前端、外部数据库/Kafka 认证、消息读写或付费模型。所有修改仍未提交。
