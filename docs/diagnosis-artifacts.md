# 诊断证据、图表与报告

通过普通 HTTP 或现有独立 MCP 服务，把 F1 的真实查询结果保存为持久证据，
保存、编辑和重读报告修订，并导出 Markdown 离线包或 PDF。独立阅读页支持表格、八类交互图形、文字、
静态 SVG、持久选区及导出/取消/下载，不依赖 Agent、模型或源库继续在线。

不同业务使用同一接口。服务不按表名猜单位、指标或统计含义，不接受调用方提供的数据行，不在保存或历史阅读时重查源库。

## 配置与启动

先按[受控数据与 MCP 接入](agent-data-access.md)准备 F1 主体凭证及受控来源。构建当前入口：

```bash
cmake -B build src
cmake --build build --target flowsql flowsql_data_access flowsql_diagnosis_artifacts -j4
```

构建会生成 `build/output/artifacts/`，包含阅读页、可复用组件和固定的服务端渲染脚本。
部署时将整个目录随二进制与插件一起安装；默认读取 `flowsql` 可执行文件同目录下的 `artifacts/`，
也可在插件 JSON 中用绝对 `web_root` 指定安装目录。服务进程的 `PATH` 必须能找到 Node，静态图和导出使用 Node 执行已安装的脚本；
运行时不需要 npm、联网下载图表库或独立前端开发服务器。持久证据库与这些可更新的应用资源分开存放。

PDF 还需要 Chromium、fontconfig 与 `Noto Sans CJK SC` 中文字体。配置示例使用 `/usr/bin/chromium`，
请将 `chromium_executable` 改为实际可执行文件的绝对路径；省略时从服务进程的 `PATH` 查找 `chromium`。
可以用 `fc-match -f '%{family}\n' 'Noto Sans CJK SC'` 核对字体。缺少 PDF 依赖明确返回 `RENDER_UNAVAILABLE`，
Markdown 包和在线阅读不依赖 Chromium。服务会在 `state_path` 后加 `.render-profile` 创建私有浏览器配置目录，
该目录与持久状态库均须可写；导出文件存入同一 SQLite 库，不依赖临时下载目录。

所有运行数据放到自选的持久目录，不使用开发验收目录 `evidence/`。例如：

```bash
ARTIFACT_DIR="$HOME/.local/share/flowsql/artifacts"
mkdir -p "$ARTIFACT_DIR"
chmod 700 "$ARTIFACT_DIR"
cp config/diagnosis-artifacts/service.example.json "$ARTIFACT_DIR/config.json"
python3 - "$ARTIFACT_DIR/config.json" "$ARTIFACT_DIR/artifacts.db" \
  "$PWD/build/output/config/diagnosis-artifacts/api.schema.json" <<'PY'
import json, pathlib, sys
p = pathlib.Path(sys.argv[1])
config = json.loads(p.read_text())
config.update(state_path=sys.argv[2], contract_file=sys.argv[3])
p.write_text(json.dumps(config, ensure_ascii=False, indent=2) + "\n")
p.chmod(0o600)
PY
```

将配置中的 `principal` 改成 F1 实际认证主体，并明确授予 `read`/`write`。只给来源权限不会自动获得产物权限；
只有 `read` 时不会发布保存工具。证据和报告只对其所属主体可见，ID 与链接不授予权限。

在已有 F1 部署的**同一服务**中追加插件，路径改为刚才的绝对路径：

```yaml
      - name: libflowsql_diagnosis_artifacts.so
        option: 'config_file=/home/your-user/.local/share/flowsql/artifacts/config.json'
```

插件只接受 `config_file=<绝对 JSON 路径>`。配置文件包含 `state_path`、`contract_file`、`subjects`，以及可选的 `web_root`、`chromium_executable`，
见[配置示例](../config/diagnosis-artifacts/service.example.json)和[机器契约](../config/diagnosis-artifacts/api.schema.json)。
框架插件参数以逗号分隔，因此配置 JSON 存放在文件中。

启动：

```bash
cd build/output
./flowsql --config /absolute/path/to/your/deploy.yaml
```

不需要产生新查询时，可以使用[历史产物服务示例](../config/diagnosis-artifacts/deploy.example.yaml)，
按实际部署修改策略、凭证环境、状态与插件配置路径。该示例不加载源插件；它重读既有产物，不能自行产生新的源查询结果。
状态库使用 SQLite WAL/FULL 和独占进程锁，同一路径只允许一个服务实例。部署后重启使用同一路径即可重读。

独立 MCP 仍使用原来的包、端点及主体到上游凭证映射，不启动第二个 MCP 服务。部署产物插件后动态出现下表工具；
未安装或未授权时不发布这些工具。升级 MCP 包使用 `python -m pip install ./src/mcp`；本次上游读取预算为 65 秒。

## 保存与重读

HTTP 继续使用 `GET /data-access/tools`、`POST /data-access/call`，请求体为 `{"name":"工具名","arguments":{...}}`。
MCP 使用相同工具名和参数；身份由凭证决定，参数不能指定主体。

| 工具 | 参数和行为 |
| --- | --- |
| `save_evidence` | `request_id`、真实 `result_ref`、可选 `input_evidence_ids`；服务租约读取全部分页并核对摘要、类型与完整性后返回 `evidence_id` |
| `get_evidence` | `evidence_id`、可选 `offset`/`limit`；返回受控分页、来源/查询依据、精确类型、历史说明和完整性信息 |
| `save_report` | `request_id`、`expected_revision`、`report`；新建时修订为 0，更新时增加 `report_id` 并传当前修订；返回新修订 |
| `get_report` | `report_id`、可选 `revision`；省略修订读最新，指定修订读不可变历史 |
| `list_artifacts` | `kind=evidence/report/selection`、可选 `offset`/`limit`；仅列举当前主体对象，报告按已保存修订列举；每项直接提供 `title`、`saved_at_ms` 摘要，`offset`/`has_more` 支持分页，展开时再读取完整报告 |
| `get_artifact_operation` | `request_id`；恢复保存回执或导出的当前状态，未受理时为 `NOT_FOUND` |
| `save_selection` | `request_id`、`rows`；直接选择中间证据传 `evidence_id` 与可选 `fields`，报告表图选区传 `report_id`/`report_revision`/`block_id`；两种来源互斥，服务端从保存证据提取精确值，不接受客户端 `values`。返回持久 `selection_id`，可供后续调查使用。 |
| `get_selection` | `selection_id`；重读固定报告/上下文修订、原行身份、精确字段和值、系列及限制说明 |
| `get_artifact_image` | `report_id`、`revision`、`block_id`；从同一保存定义生成授权 SVG，返回图像和证据摘要 |
| `export_report` | `request_id`、`report_id`、固定 `revision`、`format=markdown/pdf`；返回异步导出操作 |
| `cancel_artifact_export` | `operation_id`；取消所属主体的排队/执行中导出，终态保持不变 |
| `read_artifact_export` | `operation_id`、可选字节 `offset`/`limit`；到期前分块读取已完成文件，返回 Base64、大小、SHA256 和有效期 |

保存工具要求产物 `write` 权限；阅读、创建导出、取消及下载要求 `read` 权限，并且始终校验所属主体。
导出操作 ID 和文件名不能作为下载凭证。

例如，客户端已有 F1 返回的 `result_ref` 后，在配置好客户端凭证环境的 Python 进程中调用：

```python
import os, uuid, httpx

client = httpx.Client(
    base_url="http://127.0.0.1:18805", timeout=65, trust_env=False,
    headers={"Authorization": "Bearer " + os.environ["FLOWSQL_ACCESS_ANALYST_TOKEN"]},
)
def call(name, arguments):
    response = client.post("/data-access/call", json={"name": name, "arguments": arguments})
    response.raise_for_status()
    return response.json()

saved = call("save_evidence", {
    "request_id": str(uuid.uuid4()), "result_ref": result_ref,
})
evidence = call("get_evidence", {"evidence_id": saved["evidence_id"]})
report = call("save_report", {
    "request_id": str(uuid.uuid4()), "expected_revision": 0,
    "report": {
        "title": "分析结果", "context": {
            "revision": "context-1", "purpose": "检查观测结果", "observation": "historical",
        },
        "evidence_ids": [saved["evidence_id"]],
        "blocks": [{"block_id": "table", "kind": "table", "mapping": {},
                    "evidence_id": saved["evidence_id"]}],
        "findings": [], "author": {"kind": "program"},
    },
})
```

重试须复用同一个 `request_id` 和完全相同的参数；即使临时结果随后过期，成功回执仍返回原证据/报告。
同请求改参数返回 `REQUEST_CONFLICT`，并发编辑使用过时修订返回 `REVISION_CONFLICT`，均不覆盖原记录。
需要保留重试能力时，客户端应在发送前保存请求参数；成功保存是同步操作，最长转存预算 60 秒。

## 普通客户端编辑

读取报告后修改标题、上下文、内容块或结论，再带上读取时的修订保存。以下代码沿用上面的 `call` 与 `report`：

```python
current = call("get_report", {"report_id": report["report_id"]})
draft = {key: current[key] for key in (
    "title", "context", "evidence_ids", "blocks", "findings", "author",
)}
draft["title"] = "人工补充后的分析结果"
draft["author"] = {"kind": "human", "label": "人工补充"}
updated = call("save_report", {
    "request_id": str(uuid.uuid4()), "report_id": current["report_id"],
    "expected_revision": current["revision"], "report": draft,
})
historical = call("get_report", {
    "report_id": current["report_id"], "revision": current["revision"],
})
```

保存生成新修订，`historical` 仍为原稿。其他客户端已修改时返回 HTTP 409 `REVISION_CONFLICT`，
需重读后决定如何合并；服务不覆盖原稿。作者类别是调用方声明，结构化数值引用仍须与真实证据一致。
完整的可视编排由后续 F5 集成。

## 计算与图形映射

比例、直方图和箱线统计由 F1 的 `derive_result` 在已有结果上确定性计算，普通程序或 MCP 客户端先取得新 `result_ref`，
再交给 `save_evidence`。调用需要原结果所属主体凭证，继承其范围及输入摘要；保存或阅读不触发源查询。

```python
derived = call("derive_result", {
    "request_id": str(uuid.uuid4()), "result_ref": result_ref,
    "calculation": {"kind": "histogram", "field_id": "f2", "boundaries": [0, 2, 4]},
})
histogram = call("save_evidence", {
    "request_id": str(uuid.uuid4()), "result_ref": derived["result_ref"],
})
```

这里的 `f2` 必须替换为该结果真实的数值字段身份；箱界由调用方显式提供。将以下内容块放入报告，
并把对应证据加入报告的 `evidence_ids`：

```python
block = {
    "block_id": "distribution", "kind": "histogram", "title": "保存范围内的分布",
    "evidence_id": histogram["evidence_id"],
    "mapping": {"lower": "calc.bin_lower", "upper": "calc.bin_upper", "count": "calc.count"},
    "formats": {
        "calc.bin_lower": {"style": "fixed", "fraction_digits": 2, "unit": "ms"},
        "calc.bin_upper": {"style": "fixed", "fraction_digits": 2, "unit": "ms"},
        "calc.count": {"style": "plain", "unit": "次"},
    },
}
```

`ms` 仅为显式配置示例；更换业务只需改变数据、字段映射和元数据。展示不按字段名猜测含义。
数值格式支持 `plain/fixed/scientific`、显式 `fraction_digits` 和 half-up 舍入；`scale` 是乘数：
`identity=1`、`milli=0.001`、`micro=0.000001`、`kilo=1000`、`mega=1000000`，单位标签独立指定。
时间字段使用含偏移的 ISO 时间值并显式配置 IANA `timezone`；纳秒文本保留，NULL 显式显示。

| `kind` | `mapping` 必需字段与附加口径 |
| --- | --- |
| `line` | `x/y`，可选 `series`；横轴按保存行首次出现顺序排列，NULL 断线；时间用 `options.timezone` 或字段格式声明时区 |
| `bar` | `x/y`，可选 `series`；`options.orientation=horizontal` 为条形 |
| `pie` | `category/value`；显示比例时同时提供已保存的 `ratio/denominator`，零总量明确无可用占比 |
| `histogram` | `lower/upper/count`；要求 F1 显式分箱依据，可选 `series` |
| `stack` | `x/series/value`；`options.normalized=true` 时同时映射 F1 保存的 `ratio/denominator` |
| `scatter` | 数值 `x/y` 与可追溯的 `row_id`，可选 `series` |
| `box` | `group/q1/median/q3/lower/upper`，可选 `outlier`；要求 F1 箱线依据 |
| `heatmap` | `x/y/value`；重复维度坐标拒绝，缺失与零分开 |

F1 比例使用 `kind=ratio`、`field_id`、`denominator_field_id`，逐行相除，零分母为 NULL；输出保留原列并增加 `calc.ratio/calc.row_id`。
箱线使用 `kind=box`、`field_id`；直方图与箱线可传 `group_by` 字段列表，未分组时显式输出 `calc.group=all`。
箱线采用 type-7 分位数、1.5 IQR 范围内真实观测须边界，并保存离群点原行身份；直方图采用左闭右开、末箱两端闭合，
保存频数、有效/NULL 样本数、上下溢出数、比例及分母。所有新数值采用 IEEE754 float64，超出安全数值范围明确拒绝，
表格中的原始精确数值不受影响。派生结果受主体行数/字节/时间预算约束，临时有效期为 10 分钟，应及时转存。

## 认证阅读与选择

在 F1 服务选项中配置实际访问页的精确来源，例如 `"browser_origins":["http://127.0.0.1:18805"]`，
然后打开 `http://127.0.0.1:18805/artifacts/?report_id=<报告ID>&revision=1`。省略 `revision` 读取最新修订。
在页面输入该主体的 F1 Bearer 凭证后加载；凭证只保留在页面内存，不写入 URL、本地存储或 Cookie，退出按钮清除页面状态。
公共页面和脚本不含报告数据，报告、选区和静态图均经同一凭证授权。默认不允许 Origin；允许浏览器产物访问仍不开放源查询。

表格每页 50 行，点击列头排序，按保存范围内文本或显式字段的上下界筛选；大整数排序和筛选保持精确文本。
每张图提供完整对应数据、悬浮和静态 SVG 下载；折线、散点、堆叠图支持缩放，适用图形提供“框选范围”按钮。
“重置缩放”仅在图表支持缩放且显示范围已经改变时出现，恢复全范围后隐藏。SQL 结果已有“数据”页，因此不重复提供图表下的完整数据入口；独立报告仍保留该入口。
点击类别、点、箱或单元格，以及改变系列选择，均可保存选区。选区操作仅在实际选中后出现，从“选区详情”读取并复制服务重读的完整 JSON。
图表的计算说明、来源与字段依据及完整分页数据按需打开，不挤占图形。独立报告提供主题切换，MCP Apps 跟随宿主主题，保留数值、缩放和选区。
导出进度显示简短状态，从“导出详情”读取完整请求与操作身份；失败保留原因与可用的重试入口。Markdown/PDF 保留正文、图表说明和必要附录。

Selection 绑定固定报告、内容块、证据及上下文修订，`fields` 与按所选行顺序展开的 `values` 一一对应。
直方图单箱选择同时保留原输入字段、箱界及真实开闭边界；上下文已有的时间窗和时区原样保留。
选区指向保存行，不自动变成源过滤条件；不能精确映射的“其他”等集合可通过 `options.selection_limitation` 标明限制。
关联证据的选区带有对应字段的 `field_lineage`，记录输入结果、输入字段及左右角色，合成的匹配状态字段明确标为计算字段。
关联输出的 fN 不能直接当作某张源表的 fN；应从永久证据读取完整输入依据，核对后再决定源查询条件。
单次选区最多 1,000 行、128 字段、128 个不同系列和 512 KiB，受同一主体配额及幂等回执约束，重启后仍可重读。

交互与静态图共用同一个 ECharts SVG 模型，绘图库只计算位置、颜色等绘图几何，标签、悬浮、文字声明和数据读取已保存值。
绘图位置使用近似数值，精确原值可在对应表格核对。单图最多 10,000 行；超限明确失败，可另存显式范围的新结果，表格仍可完整分页。
静态渲染每次最长 10 秒，同进程同时一个请求，繁忙返回 `BUSY`；SVG 响应受 HTTP 1 MiB 上限约束。

## Markdown/PDF 离线导出

阅读页加载报告后，点击“导出 Markdown 包”或“导出 PDF”，页面显示请求身份和状态，完成后开始下载。
“取消导出”会取消当前操作。页面导出当前加载的固定修订；最新稿变化不会改变这次导出的内容。
页面退出不等于取消服务端任务，可凭原请求身份恢复状态。下载会核对完整文件的大小和 SHA256。

普通 HTTP/MCP 客户端使用相同三个工具。以下代码沿用 `call`，先在本地保存请求，再轮询并校验全部分块：

```python
import base64, hashlib, json, time
from pathlib import Path

target = call("get_report", {"report_id": report["report_id"]})
export_args = {
    "request_id": str(uuid.uuid4()), "report_id": target["report_id"],
    "revision": target["revision"], "format": "markdown",  # 或 "pdf"
}
Path("artifact-export-request.json").write_text(
    json.dumps(export_args, ensure_ascii=False, indent=2), encoding="utf-8",
)
operation = call("export_report", export_args)
deadline = time.monotonic() + 600
while operation["status"] in {"queued", "running", "cancelling"}:
    if time.monotonic() >= deadline:
        raise TimeoutError("轮询预算耗尽，可用原 request_id 继续查询")
    time.sleep(0.5)
    operation = call("get_artifact_operation", {"request_id": export_args["request_id"]})
if operation["status"] != "completed":
    raise RuntimeError(operation)

content = bytearray()
offset = 0
while True:
    chunk = call("read_artifact_export", {
        "operation_id": operation["operation_id"], "offset": offset, "limit": 65536,
    })
    part = base64.b64decode(chunk["data_base64"], validate=True)
    assert chunk["offset"] == offset
    assert chunk["next_offset"] == offset + len(part)
    content.extend(part)
    offset = chunk["next_offset"]
    if not chunk["has_more"]:
        break
    assert part, "下载游标未前进"
assert len(content) == operation["byte_size"]
assert hashlib.sha256(content).hexdigest() == operation["content_sha256"]
Path(operation["file_name"]).write_bytes(content)
```

需要取消时调用 `call("cancel_artifact_export", {"operation_id": operation["operation_id"]})`。
排队任务直接进入 `cancelled`，执行中先进入 `cancelling`，结束后为 `cancelled`；已完成、失败或中断的操作保持原终态。
状态还包括 `failed`、`interrupted`；可查看 `error_code`。重启会将未完成操作标为 `interrupted`，不会悄悄重放。

响应丢失时，用相同参数重试 `export_report` 或按原 `request_id` 查询，均返回原操作的当前状态。
修改参数仍用同请求身份会返回 `REQUEST_CONFLICT`。失败、取消、中断或文件过期后需要重新生成时，使用新的请求身份。
文件完成后有效期为 1 小时；到期读取返回 HTTP 410 `EXPORT_EXPIRED`，操作记录仍可查询，原证据和报告保留。
文件与完成状态原子发布，重启后仍可在到期前下载。

Markdown 下载为 ZIP，包含 `report.md`、可直接打开的 `report.html`、保存修订的 `report.json`、
`images/` 下的 SVG，以及 `evidence/` 下保留全部行和精确类型的 JSON。解压后保持相对目录，
使用支持表格的 Markdown 阅读器或直接打开 HTML，无需图片服务、Agent 或源库。HTML 和 PDF 不执行报告内的代码或外部资源。
PDF 使用同一保存定义及格式规则，嵌入中文字体，长表重复表头，宽表每六列分组并保留行号；
图形下保留对应完整数据，完整来源与计算依据集中在证据目录，不静默截断数据。

导出输入上限 64 MiB，排版上限 64 MiB/250,000 个展示单元格，单文件上限 32 MiB。
同一证据在多个块中展示时，每次展示均计入单元格预算。单任务执行预算 60 秒（不含排队），
全服务最多 8 个未完成操作、每主体最多 2 个，同一渲染器串行工作；超额返回 `BUSY`。
每主体未过期导出文件合计最多 64 MiB，并计入持久逻辑字节配额；每个操作另计 4 KiB 状态预留、一个对象及一个请求回执。
取消、超限、依赖缺失或渲染失败均不改变原报告或证据；文件过期释放逻辑配额，SQLite 文件占用不等于逻辑用量。

## 复用组件

其他前端可以直接复用已安装的 `/artifacts/component.js` 和 `/artifacts/style.css`，共用格式、图形与选区契约。
同源页面示例（`token` 由宿主从用户输入取得并保留在内存）：

```javascript
import { createArtifactClient, renderReport } from "/artifacts/component.js";
const client = createArtifactClient({ token });
const report = await client.call("get_report", { report_id, revision: 1 });
const controller = await renderReport(document.querySelector("#report"), report, client, {
  onSelection: selection => console.log(selection.selection_id),
});
// 宿主卸载视图前调用，释放图形及 ResizeObserver。
controller.dispose();
```

组件也导出 `renderBlock/buildModel/formatCell/compareCells/fieldFormat`。
`client.downloadExport(operation, {onProgress})` 返回已校验的 `{blob, file_name}`，可供宿主接管下载。
宿主应加载同一 CSS；跨源接入需配置对应 Origin。
宿主桥接和完整可视编排分别由后续 F3/F5 集成。

## 结果与边界

保存的是 F1 有界结果的全部内容，不代表源库全部数据。`basis.scope` 保留 `top_n` 等范围及实际工作流/SQL、参数、
来源与观测时间；`total_rows`/`byte_count` 是该结果的行数/字节数。查看 `has_more` 读取完整证据，不把第一页当全部数据。
NULL、整数、Decimal、二进制和时间沿用 F1 精确类型；不要先转换成 JavaScript Number。
`logical_type` 描述通用类型，`native_type` 可能为空；查询时保存的来源说明不会被当前说明替换。

`correlate_results` 产生的关联结果也可以通过 `save_evidence` 保存，仍为 `evidence_kind=data`。
其 `basis.correlation` 保留双方结果身份、内容摘要、来源清单、说明修订、完整查询依据及匹配覆盖，
`basis.field_lineage` 记录输出字段的输入角色；关联证据不伪造一个 `basis.source`。
保存时校验全部输入的完整性和来源树，内容摘要覆盖这些依据。已保存的关联行、报告和选区在输入临时结果过期、
来源删除或服务重启后仍可独立读取；保存重试复用原回执，不重新取得已过期输入。
可用 `input_evidence_ids` 引用已保存的输入证据；引用分析清单时，服务核对清单与关联输入树中的真实来源。

`evidence_kind=analysis_manifest` 是执行清单，不是可展示业务数据。调用方需根据清单的真实 `derived_sources`
显式经 F1 查询选定来源，保存新的数据结果，并在 `input_evidence_ids` 引用先前保存的清单。
服务核对清单声明的来源与真实数据来源，不抓取其他输出，也不把清单当表格数据。
结构化结论 `claims` 引用具体证据、行、字段及精确值，服务核对原单元格；自由文字和作者类别是调用方声明。

单结果上限 64 MiB/65,536 行，租约最长 5 分钟；证据分页最多 1,000 行且响应不超过 1 MiB，超限时减少分页大小。
单报告最多 512 KiB。每主体默认持久配额 256 MiB、10,000 个对象/修订以及 10,000 个成功请求回执；
配置可以收紧对象/字节配额，回执计入字节预算。配额不足返回 `ARTIFACT_QUOTA`，已有证据、报告和回执保留。
永久产物没有临时结果 TTL，不自动删除报告引用的证据；临时导出文件按上述有效期释放，不清理原始证据。

## 验证

使用本机隔离 SQLite、Arrow、真实框架/MCP 客户端、Node 与 Chromium，不要求模型、外部数据库或 Kafka。
表图验收用金额、设备测量、网络时延三种含义的数据，仅改变列名、值、映射和单位，共用同一接口及实现；这些样本不限制产品可用业务。
标准筛选同时验证计算锚点、真实浏览器点击/框选/缩放、24 张静态图、精确数值与时间、NULL/空集、主体隔离和重启后的历史重读。
离线验收另验证三类数据全部八图的 Markdown/PDF 打开、125 行长表分页与重复表头、宽表分组、中文嵌入、
多行与特殊字符、完整附件/文件摘要、固定修订/编辑冲突、浏览器取消/下载及真实 MCP 导出往返。
删除测试源表并重启后仍可导出，导出文件重启后可下载，原始证据摘要不变。
真实接入验收覆盖五种权限配置、十二个产物工具，以及 HTTP/MCP/浏览器的对象一致性和跨主体拒绝；
只读主体可导出自己的历史报告，只有源权限时不发布产物工具。未部署插件时不暴露产物，
独立 MCP 无需重启即可重新发现插件的安装/移除。卸载源插件后，已保存报告和附件仍可授权读取。
测试环境与依赖入口见[测试说明](testing.md)，验收范围记录在[已归档规格](../tasks/archive/feat-diagnosis-artifacts.md)；
未覆盖的后端/算子、容器和外部 Agent 宿主不声明已验证。

关联后执行 `derive_result` 时，`basis.calculation.input_basis` 保留直接输入的完整依据，
输出 `field_lineage` 区分原样字段与计算字段；计算字段不能直接解释为源表过滤。
阅读器的“来源与字段依据”及 Markdown/PDF 同时展示输入角色、关联键和字段映射，完整依据仍随精确 JSON 保存。
Apps 继续调查上下文通过 `source_contexts` 和 `provenance` 保留各输入自己的来源与查询范围，
同一表的不同时间范围不会被合并。上下文超过 16KiB 时明确要求缩小选区，不截断来源依据。
