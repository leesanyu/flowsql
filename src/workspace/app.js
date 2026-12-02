import { createArtifactClient, renderReport } from '../artifacts/src/component.js';
import { convertHandoff, sameLocator, SessionProjection } from './context.js';
import { selectedContext, EventPresentation } from './interaction.js';
import { mountReportEditor } from './report.js';
import { openEvidenceExplorer } from './explorer.js';
import { jsonRequest, loadSourceCatalog } from './client.js';
const $ = (id) => document.getElementById(id);
const element = (tag, text) => { const node = document.createElement(tag); if (text !== undefined) node.textContent = text; return node; };
const configuration = await (await fetch('./config.json', { cache: 'no-store' })).json();
let client, dataToken = '', agentToken = '', dataUrl = configuration.data_url, agentUrl = configuration.agent_url;
let sources = [], descriptor, context = null, incoming = null, selected = null, view, report;
let pending = JSON.parse(sessionStorage.getItem('diagnosis-pending') || 'null');
const projection = new SessionProjection();
const presentation = new EventPresentation();
let polling = false;
const active = (s) => ['queued', 'running', 'cancelling'].includes(s?.state);
const error = (value) => { $('error').textContent = value?.message || value || ''; };
const editor = mountReportEditor($('report-editor'), { client: () => client, onSaved: async (saved, generation = projection.generation) => { if(generation === projection.generation) await openReport(saved.report_id, saved.revision, generation); await lists(); }, onError: error, generation: () => projection.generation });
const agent = (path, body) => jsonRequest(agentUrl + path, agentToken, body);
const sourceCall = (path, body) => jsonRequest(dataUrl + '/workspace/' + path, dataToken, body);
let hostOrigin = location.origin;
const sendParent = (type, payload) => {
  const target = parent !== window ? parent : opener;
  if (!target) return;
  for(const origin of type === 'diagnosis-ready' ? [location.origin, ...configuration.trusted_origins] : [hostOrigin]) target.postMessage({type,payload},origin);
};
const connectionButtons = ['settings', 'source-connect'].map($);
for (const button of connectionButtons) {
  button.onclick = () => $('connect-dialog').showModal();
  button.disabled = false;
}
$('close-connect').onclick = () => $('connect-dialog').close();
$('connect').elements.data.value = dataUrl;
$('connect').elements.agent.value = agentUrl;
$('return').onclick = () => {
  sendParent('diagnosis-return', { session_id: projection.id || null });
  if (parent === window && opener) { opener.focus(); return; }
  if (parent === window) location.href = configuration.exploration_url;
};
window.addEventListener('message', async (event) => {
  const origins = [location.origin, ...configuration.trusted_origins];
  if (!origins.includes(event.origin) || ![parent !== window ? parent : null, opener].includes(event.source)) return;
  if (event.data?.type !== 'diagnosis-handoff') return;
  hostOrigin = event.origin; incoming = event.data.payload;
  if (client) await acceptHandoff().catch(error);
  else $('scope-description').textContent = '已接收探索上下文，请先连接服务以核对来源与权限。';
});
sendParent('diagnosis-ready');

let listGeneration = 0;
async function lists() {
  const generation = ++listGeneration;
  const [artifacts, sessions] = await Promise.allSettled([client.call('list_artifacts', { kind: 'report', limit: 100 }), agent('/sessions?limit=100')]);
  if (generation !== listGeneration) return;
  $('reports').replaceChildren(); $('sessions').replaceChildren();
  if (artifacts.status === 'fulfilled') {
    for (const item of artifacts.value.items) {
      const button = element('button', `报告 ${item.report_id.slice(0, 8)} · 修订 ${item.revision}`);
      button.onclick = () => openReport(item.report_id, item.revision).catch(error); $('reports').append(button);
      client.call('get_report', {report_id:item.report_id,revision:item.revision}).then((metadata) => {
        if (generation === listGeneration) button.textContent = metadata.title + ' · 修订 ' + metadata.revision;
      }).catch((e) => { if(generation === listGeneration) button.title=e.message; });
    }
    if (artifacts.value.has_more) $('reports').append(element('p','当前显示前100个修订；可通过已知报告引用打开更早版本。'));
  } else $('reports').append(element('p','报告服务不可用：'+artifacts.reason.message));
  if (sessions.status === 'fulfilled') {
    for (const session of sessions.value.items) {
      const button = element('button', (session.messages[0]?.text || '调查') + ' · ' + session.state);
      button.title = button.textContent;
      button.setAttribute('aria-current', String(session.session_id === projection.id));
      button.onclick = () => openSession(session.session_id).catch(error); $('sessions').append(button);
    }
  } else $('sessions').append(element('p','Agent 不可用；已保存报告仍可阅读'));
  $('connection').textContent = artifacts.status === 'fulfilled' && sessions.status === 'fulfilled' ? '数据 / 报告 / Agent 已连接' : sessions.status === 'rejected' ? 'Agent 不可用；已保存报告仍可阅读' : '报告服务不可用；Agent 会话仍可读取';
}
$('refresh').onclick = () => lists().catch(error);
$('connect').onsubmit = async (event) => {
  event.preventDefault();
  const form = event.target.elements;
  dataUrl = form.data.value.replace(/\/$/, ''); agentUrl = form.agent.value.replace(/\/$/, '');
  dataToken = form.dataToken.value; agentToken = form.agentToken.value;
  client = createArtifactClient({ endpoint: dataUrl, token: dataToken });
  const submit = $('connect').querySelector('button.primary');
  submit.disabled = true; submit.textContent = '正在连接…';
  for (const button of connectionButtons) button.disabled = true;
  $('connect-error').textContent = '';
  $('source').disabled = true;
  $('source-status').textContent = '正在加载数据来源，请稍候…';
  try {
    let sourceError;
    try { sources = await loadSourceCatalog((args) => sourceCall('sources', args)); }
    catch (e) { sources = []; sourceError = e; $('scope-description').textContent = '来源服务不可用：' + e.message + '；已保存报告仍可阅读和编辑。'; }
    $('source').replaceChildren(element('option', '请选择数据来源'));
    $('source').firstChild.value = '';
    for (const source of sources) {
      if (source.kind !== 'database_table' && source.kind !== 'dataframe') continue;
      const option = element('option', source.locator?.table ? `${source.locator.name} · ${source.locator.table}` : source.name);
      option.value = source.source_ref.source_id; $('source').append(option);
    }
    const count = $('source').options.length - 1;
    $('source').disabled = count === 0 || !!projection.id;
    $('source-status').textContent = sourceError ? '来源加载失败：' + sourceError.message + '。请重新连接。'
      : count ? `已连接，发现 ${count} 个可选来源。请选择数据来源。`
      : '当前凭证下没有可选的数据来源，请检查数据源配置与访问权限。';
    if (!count) $('source').firstChild.textContent = sourceError ? '来源加载失败，请重新连接' : '没有可选的数据来源';
    if (!sourceError && !projection.id && !incoming) $('scope-description').textContent = '请选择数据来源及运行批次后开始调查。';
    $('source-connect').textContent = '重新连接服务';
    await lists();
    form.dataToken.value = ''; form.agentToken.value = '';
    $('connect-dialog').close();
    if (incoming) await acceptHandoff();
    const sid = new URLSearchParams(location.search).get('session') || sessionStorage.getItem('diagnosis-session');
    if (sid && !incoming) await openSession(sid);
  } catch (e) { $('connect-error').textContent = e.message; }
  finally {
    submit.disabled = false; submit.textContent = '连接';
    for (const button of connectionButtons) button.disabled = false;
  }
};

async function sourceChanged() {
  context = null; selected = null; $('selected').hidden = true;
  const generation = ++sourceChanged.generation;
  $('run').replaceChildren(element('option', '请选择来源')); $('run').firstChild.value = '';
  $('run').disabled = true;
  const value = $('source').value;
  const choice = sources.find((s) => s.source_ref.source_id === value);
  if (!choice) return;
  const observed = await sourceCall('describe', { source_ref: choice.source_ref });
  if (generation !== sourceChanged.generation) return;
  descriptor = observed;
  $('run').replaceChildren(); context = null;
  const runField = descriptor.description.fields?.find((f) => f.name === '__npm_run_id');
  if (!runField) { $('scope-description').textContent = '当前 Agent 使用 DNS 诊断方法。此来源没有 DNS 运行批次，请选择公开 DNS 结果关系。'; return; }
  const data = await sourceCall('runs', { source_ref: choice.source_ref });
  if (generation !== sourceChanged.generation) return;
  for (const row of data.rows) {
    const option = element('option', row[0]?.value || 'NULL'); option.value = row[0]?.value || ''; $('run').append(option);
  }
  $('run').disabled = data.rows.length === 0;
  buildContext();
}
sourceChanged.generation = 0;
$('source').onchange = () => sourceChanged().catch(error);
$('run').onchange = () => buildContext();
function buildContext(filters = []) {
  if (!descriptor || !$('run').value) { context = null; return; }
  context = { scopes: { current: { source_ref: descriptor.source_ref, npm_run_id: $('run').value, filters } }, observation: 'new' };
  $('scope-details').textContent = JSON.stringify(context.scopes, null, 2);
  $('scope-description').textContent = `${descriptor.locator?.table || descriptor.name} · 运行 ${$('run').value} · ${filters.length} 个固定筛选；后续查询将生成新观测。`;
}
async function acceptHandoff() {
  if (active(projection.snapshot)) {
    $('handoff').replaceChildren(element('p', '当前调查仍在执行；请取消或等待完成，再核对探索范围。'));
    const retry = element('button', '重新核对探索上下文'); retry.onclick = () => acceptHandoff().catch(error); $('handoff').append(retry);
    return;
  }
  const match = sources.filter((s) => sameLocator(s.locator, incoming.source.access_locator));
  if (match.length !== 1) throw Error('探索来源不在当前授权内，或身份不唯一；原上下文已保留');
  $('source').value = match[0].source_ref.source_id;
  const verified = await sourceCall('handoff', { source_id: incoming.source.source_id,
    schema_revision: incoming.source.schema_revision, source_ref: match[0].source_ref });
  incoming = { ...incoming, source: verified.source };
  await sourceChanged();
  const conversion = convertHandoff(incoming, descriptor);
  const box = $('handoff'); box.replaceChildren();
  box.append(element('p', '探索图形与筛选已核对。此结果尚未作为可信证据保存，开始调查将生成新观测。'));
  const detail = element('details'); detail.append(element('summary', '核对交接范围'), element('pre', JSON.stringify(conversion.workflow, null, 2))); box.append(detail);
  const confirm = element('button', '确认范围并生成新观测');
  confirm.type = 'button';
  confirm.onclick = () => { buildContext(conversion.filters); context.handoff = { revision: conversion.handoff_revision, workflow: conversion.workflow, limit: conversion.limit, offset: conversion.offset, chart: conversion.chart }; confirm.disabled = true; confirm.textContent = '已确认；请输入诊断问题'; };
  box.append(confirm); context = null;
}

function drawSession(session) {
  $('source').disabled = true; $('run').disabled = true;
  $('messages').replaceChildren();
  for (const message of session.messages) {
    const user = element('article'); user.className = 'message user'; user.append(element('small', '你的问题'), element('div', message.text)); $('messages').append(user);
    if (message.answer) { const answer = element('article'); answer.className = 'message'; answer.append(element('small', '诊断 Agent'), element('div', message.answer)); $('messages').append(answer); }
  }
  $('run-status').textContent = `调查 ${session.state} · 上下文修订 ${session.context_revision} · 事件 ${session.last_sequence}${session.error ? ' · ' + session.error : ''}${session.pending_input ? ' · ' + session.pending_input : ''}`;
  $('cancel').disabled = !active(session);
  $('send').disabled = active(session);
  $('send').textContent = ['interrupted', 'authorization_required'].includes(session.state) ? '明确继续调查' : '继续提问';
  $('usage').textContent = `${session.usage.tool_calls || 0} 次工具调用 · 估算 ${session.usage.estimated_usd == null ? '费用待核对' : '$' + session.usage.estimated_usd.toFixed(4)}`;
}
async function openSession(id) {
  ++sourceChanged.generation;
  const generation = projection.select(id); presentation.reset(); selected = null; $('selected').hidden = true;
  sessionStorage.setItem('diagnosis-session', id);
  sendParent('diagnosis-session', { session_id: id });
  const snapshot = await agent('/sessions/' + id);
  if (!projection.apply({ snapshot }, generation)) return;
  context = snapshot.context; drawSession(snapshot);
  const current = Object.values(context.scopes || {})[0];
  $('source').value = current?.source_ref.source_id || '';
  $('run').replaceChildren();
  if (current) { const option = element('option', current.npm_run_id); option.value = current.npm_run_id; $('run').append(option); }
  const scopes = Object.values(context.scopes || {});
  $('scope-description').textContent = scopes.map((scope) => { const source = sources.find((s) => s.source_ref.source_id === scope.source_ref.source_id); return `${source?.locator?.table || '会话保存的来源'} · 运行 ${scope.npm_run_id} · ${(scope.filters || []).length} 个固定筛选${scope.dns_ids?.length ? ' · DNS对象 '+scope.dns_ids.join(', ') : ''}`; }).join('；');
  $('scope-details').textContent = JSON.stringify(context.scopes, null, 2);
  if (active(snapshot)) {
    activeReportBaseline = new Set(snapshot.artifacts.filter((a) => a.kind === 'report_id').map((a) => a.id + ':' + a.revision));
    ++reportGeneration; view?.dispose(); view = null; report = null; reportKey = ''; $('report-view').replaceChildren(); $('canvas-tools').replaceChildren();
    $('report-status').textContent = '本次调查正在执行；此前保存的报告可从历史列表阅读。';
  }
  await updateArtifacts(snapshot, generation);
  poll(generation);
}
let reportKey = '', reportGeneration = 0, activeReportBaseline = new Set();
async function updateArtifacts(session, generation) {
  const latest = session.artifacts.filter((a) => a.kind === 'report_id').at(-1);
  if (latest && active(session) && activeReportBaseline.has(latest.id + ':' + latest.revision)) return;
  if (latest && reportKey !== latest.id + ':' + latest.revision && generation === projection.generation) {
    await openReport(latest.id, latest.revision, generation);
  }
}
async function poll(generation) {
  if (polling === generation) return;
  polling = generation;
  while (generation === projection.generation && projection.id) {
    try {
      let page;
      try { page = await agent(`/sessions/${projection.id}/events?after=${projection.cursor}`); }
      catch (e) { if (e.code !== 'RESYNC_REQUIRED') throw e; presentation.reset(); page = { snapshot: e.snapshot, events: [] }; }
      if (!projection.apply(page, generation)) return;
      presentation.apply(page);
      $('streaming').textContent = presentation.partial;
      $('progress').replaceChildren(...presentation.tools.map((text) => element('li', text)));
      drawSession(page.snapshot); await updateArtifacts(page.snapshot, generation);
      if (!active(page.snapshot)) { await lists(); return; }
    } catch (e) { if (generation !== projection.generation) return; $('run-status').textContent = 'Agent 连接中断；将按事件游标重连。已保存报告仍可阅读。'; }
    await new Promise((r) => setTimeout(r, 700));
  }
}
$('new').onclick = () => {
  ++sourceChanged.generation;
  projection.select(null); presentation.reset(); $('streaming').textContent = ''; $('progress').replaceChildren();
  ++reportGeneration; view?.dispose(); view = null; report = null; reportKey = ''; $('report-view').replaceChildren(); $('canvas-tools').replaceChildren();
  sessionStorage.removeItem('diagnosis-session');
  $('messages').replaceChildren(); $('run-status').textContent = ''; $('send').disabled = false; $('send').textContent = '开始调查';
  $('source').disabled = $('source').options.length <= 1; selected = null; $('selected').hidden = true; sourceChanged().catch(error);
};
async function submitPending() {
  $('retry').hidden = true;
  try {
    const result = await agent(pending.path, pending.body);
    pending = null; sessionStorage.removeItem('diagnosis-pending'); error(''); $('prompt').value = '';
    await openSession(result.session.session_id);
  } catch (e) { error(e); $('retry').hidden = false; $('discard-request').hidden = !(e.status >= 400 && e.status < 500 && !['REQUEST_CONFLICT','SESSION_BUSY'].includes(e.code)); }
}
$('retry').onclick = submitPending;
$('discard-request').onclick = () => { pending = null; sessionStorage.removeItem('diagnosis-pending'); $('retry').hidden = true; $('discard-request').hidden = true; error('已明确放弃被拒绝的请求，请修正后重新发送。'); };
if (pending) { $('retry').hidden = false; error('上一次发送结果未知；连接后请按原请求重试。'); }
$('question').onsubmit = async (event) => {
  event.preventDefault();
  if (!client) { $('connect-dialog').showModal(); return; }
  if (pending) { error('存在发送结果未知的请求，请先按原请求重试。'); return; }
  if (!context?.scopes || !Object.keys(context.scopes).length) { error('请先选择准确来源与运行批次，并确认探索交接范围。'); return; }
  const state = projection.snapshot?.state;
  const action = ['interrupted', 'authorization_required'].includes(state) ? 'continue' : 'messages';
  let requestContext;
  try { requestContext = selected ? selectedContext(context, selected) : structuredClone(context); } catch (e) { error(e); return; }
  const body = { request_id: crypto.randomUUID(), text: $('prompt').value, context: requestContext };
  pending = { path: projection.id ? `/sessions/${projection.id}/${action}` : '/sessions', body };
  sessionStorage.setItem('diagnosis-pending', JSON.stringify(pending));
  await submitPending();
};
$('cancel').onclick = async () => { try { await agent('/sessions/' + projection.id + '/cancel', {}); poll(projection.generation); } catch (e) { error(e); } };
$('clear-selection').onclick = () => { selected = null; $('selected').hidden = true; };
async function openReport(id, revision, generation = projection.generation) {
  const request = ++reportGeneration;
  const loaded = await client.call('get_report', { report_id: id, ...(revision ? { revision } : {}) });
  if (generation !== projection.generation || request !== reportGeneration) return;
  const canvas = element('div');
  canvas.style.width = Math.max(320, $('report-view').clientWidth) + 'px';
  const rendered = await renderReport(canvas, loaded, client, { onSelection: async (selection, evidence) => {
    const binding = await sourceCall('selection', { selection_id: selection.selection_id });
    if (generation !== projection.generation || request !== reportGeneration) return;
    if (!context) throw Error('请先选择调查来源与批次，再从保存证据选择对象');
    selectedContext(context, binding); selected = binding;
    $('selected').hidden = false;
    $('selected').querySelector('p').textContent = `${selection.rows.length} 个对象 · 证据 ${evidence.evidence_id} · 选区 ${selection.selection_id}；后续追问限定为选区与原范围的交集。`;
    $('prompt').focus();
  } });
  if (generation !== projection.generation || request !== reportGeneration) { rendered.dispose(); return; }
  view?.dispose(); report = loaded; reportKey = id + ':' + loaded.revision;
  view = rendered; $('report-view').replaceChildren(canvas); canvas.style.width = '';
  $('canvas-tools').replaceChildren();
  const edit = element('button', '编排报告 / 编辑结论'); edit.dataset.editReport = ''; edit.onclick = () => editor.edit(loaded); $('canvas-tools').append(edit);
  for (const section of canvas.querySelectorAll('[data-block-id]')) {
    const block = loaded.blocks.find((b) => b.block_id === section.dataset.blockId);
    const pin = element('button', '固定此内容到报告草稿'); pin.dataset.pinBlock = block.block_id; pin.onclick = () => editor.pin(loaded, block); section.prepend(pin);
  }
  for (const id of loaded.evidence_ids) {
    const button = element('button', '探索证据 ' + id.slice(0, 8)); button.dataset.exploreEvidence = id;
    button.onclick = () => openEvidenceExplorer(id, client, (body) => sourceCall('evidence/compute', body), loaded.blocks.find((b) => b.evidence_id === id && b.formats)?.formats || {}).catch(error);
    $('canvas-tools').append(button);
  }
  $('report-status').textContent = `已保存报告 · 修订 ${report.revision} · Agent 离线时仍可阅读`;
}
