import { renderBlock } from '../artifacts/src/component.js';
const el = (tag, text) => { const node = document.createElement(tag); if (text !== undefined) node.textContent = text; return node; };
export async function openEvidenceExplorer(id, client, compute, formats = {}) {
  const evidence = await client.evidence(id);
  const dialog = el('dialog'); dialog.className = 'evidence-explorer'; dialog.setAttribute('aria-label', '只读证据探索');
  const heading = el('h2', '只读证据探索'), note = el('p', `输入证据 ${id} · SHA256 ${evidence.content_sha256}；此处计算使用保存数据，源库离线仍可操作。`);
  const controls = el('form'); controls.className = 'snapshot-controls';
  const select = (label, options) => {
    const host = el('label', label), node = el('select'); node.setAttribute('aria-label', label);
    for (const [value, text] of options) { const option = el('option', text); option.value = value; node.append(option); }
    host.append(node); controls.append(host); return node;
  };
  const fields = evidence.fields.map((f) => [f.field_id, f.name]);
  const filtered = select('证据过滤字段', [['', '全部行'], ...fields]);
  const operation = select('证据比较方式', [['eq', '等于'], ['lt', '小于'], ['gte', '大于等于'], ['is null', '为空']]);
  const value = el('input'); value.setAttribute('aria-label', '证据过滤值'); value.placeholder = '精确文本/数值'; controls.append(value);
  const sorted = select('证据排序字段', [['', '原始顺序'], ...fields]);
  const direction = select('证据排序方向', [['ascending', '升序'], ['descending', '降序']]);
  const chart = select('证据图形', ['table', 'bar', 'line', 'scatter', 'pie'].map((k) => [k, ({table:'表格',bar:'柱状图',line:'折线图',scatter:'散点图',pie:'饼图'})[k]]));
  const x = select('证据横轴字段', fields), y = select('证据数值字段', fields);
  const series = select('证据系列字段', [['', '无系列'], ...fields]);
  y.value = evidence.fields.find((f) => f.logical_type === 'number')?.field_id || fields[0]?.[0] || '';
  const apply = el('button', '计算并绘图'); apply.className = 'primary'; apply.dataset.snapshotApply = ''; controls.append(apply);
  const status = el('p'), output = el('section'), close = el('button', '回到诊断会话'); close.type = 'button'; close.dataset.snapshotClose = '';
  dialog.append(heading, note, controls, status, output, close); document.body.append(dialog); dialog.showModal();
  let controller, generation = 0;
  const dispose = () => { ++generation; controller?.dispose(); dialog.remove(); };
  close.onclick = () => dialog.close(); dialog.onclose = dispose;
  controls.onsubmit = async (event) => {
    event.preventDefault(); const current = ++generation; apply.disabled = true; status.textContent = '读取保存证据并计算…';
    try {
      const workflow = [];
      if (filtered.value) workflow.push({ type: 'filter', filters: [{ fid: filtered.value, rule: operation.value === 'is null' ? { type: 'is null' } : { type: 'comparison', op: operation.value, value: value.value } }] });
      workflow.push({ type: 'view', query: [{ op: 'raw', fields: fields.map(([id]) => id) }] });
      if (sorted.value) workflow.push({ type: 'sort', by: [sorted.value], sort: direction.value });
      const result = await compute({ evidence_id: id, query: { workflow } });
      if (current !== generation || !dialog.open) return;
      controller?.dispose(); output.replaceChildren();
      const mapping = chart.value === 'table' ? {} : chart.value === 'pie' ? { category: x.value, value: y.value } : { x: x.value, y: y.value };
      if (chart.value !== 'table') {
        if (series.value && chart.value !== 'pie') mapping.series = series.value;
        const xi = result.fields.findIndex((f) => f.field_id === x.value), si = series.value ? result.fields.findIndex((f) => f.field_id === series.value) : -1;
        const keys = result.rows.map((row) => JSON.stringify([row[xi], si < 0 ? null : row[si]]));
        if (new Set(keys).size !== keys.length) throw Error('图形坐标重复，请选择系列字段或进一步过滤；不会隐式聚合。');
      }
      controller = renderBlock(output, { block_id: 'snapshot', kind: chart.value, title: '保存数据的计算结果', mapping, formats }, { ...result, evidence_kind: 'data', basis: { ...result.basis, scope: '已存证据的只读计算（未改写原报告）' } });
      status.textContent = `${result.total_rows} 行 · 输入证据 ${result.input_evidence_ids.join(', ')} · 输入摘要 ${result.content_sha256} · 原报告保持原范围`;
      output.dataset.inputEvidence = result.input_evidence_ids.join(',');
    } catch (error) { if (current === generation) status.textContent = '计算失败：' + error.message; }
    finally { if (current === generation) apply.disabled = false; }
  };
  controls.requestSubmit();
}
