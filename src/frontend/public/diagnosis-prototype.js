// Deterministic UI prototype. All observations below are illustrative, never live queries.
const $ = (id) => document.getElementById(id);
const icon = (name, extra = '') => `<svg class="icon ${extra}" aria-hidden="true"><use href="#i-${name}"/></svg>`;
const escape = (value) => String(value).replace(/[&<>"']/g, (char) => ({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'}[char]));

const sources = [
  {id:'dns',name:'DNS 事务',table:'npm_dns_transaction',rows:'12,480',role:'定位请求延迟、超时与受影响的解析器。',keys:'client_ip · resolver_ip · timestamp'},
  {id:'network',name:'链路观测',table:'network_link_metrics',rows:'360',role:'核对同一网络路径的丢包与往返时延。',keys:'client_ip · peer_ip · minute'},
  {id:'inventory',name:'应用与主机',table:'service_inventory',rows:'24',role:'将应用 A 映射到实际客户端，避免混入其他业务。',keys:'service_name · host_ip'},
];
const skills = {
  dns: {name:'DNS 异常诊断',desc:'从解析时延、响应码与超时分布定位异常。',reason:'问题涉及 DNS 变慢，需要先区分解析失败、响应缓慢和观测缺失。',steps:['确定受影响的应用、解析器与时间段','比较正常窗口与异常窗口的时延和失败率','区分事实、候选解释和缺少的证据']},
  correlation: {name:'跨源关联分析',desc:'核对实体、时间与数据粒度，关联多个来源。',reason:'DNS 事务只能说明发生了什么；还需结合应用归属和链路观测验证候选原因。',steps:['通过主机清单确定应用对应的 client_ip','按客户端、解析器和分钟窗口关联链路指标','检查关联覆盖率，保留无法匹配与无法证明的部分']},
  baseline: {name:'时段基线对比',desc:'比较两个可比时间窗口，识别偏离与影响范围。',reason:'需要确认异常是否偏离平常水平；使用前会核对窗口与业务负载是否可比。',steps:['选择相同口径的基线窗口','比较分位数、流量和异常比例','标注样本量与可比性限制']},
};
const query = `SELECT d.minute, p95(d.latency_ms) AS dns_p95_ms,
       avg(n.packet_loss_pct) AS packet_loss_pct
FROM npm_dns_transaction d
JOIN service_inventory s ON d.client_ip = s.host_ip
LEFT JOIN network_link_metrics n
  ON d.client_ip = n.client_ip
 AND d.resolver_ip = n.peer_ip
 AND d.minute = n.minute
WHERE s.service_name = '应用 A'
  AND d.timestamp BETWEEN '09:00' AND '10:00'
GROUP BY d.minute;
-- 示例查询：展示关联意图，不在此页面执行`;
const observations = [
  ['09:00',18,'0.2%'],['09:05',21,'0.3%'],['09:10',68,'1.4%'],
  ['09:15',126,'2.8%'],['09:20',248,'4.6%'],['09:25',221,'4.1%'],['09:30',201,'3.8%'],
];
const defaultScope = () => ({domain:'生产观测域',time:'今天 09:00–10:00',focus:'应用 A'});
const demoQuestion = '今天上午应用 A 的 DNS 为什么变慢？帮我找出原因。';
const makeSession = (id, title, question, step = 2) => ({id,title,question,step,phase:step === 4 ? 'completed':'running',scope:defaultScope(),followups:[],report:false,scopeChanges:[],usedSkills:['dns','correlation']});
const sessions = [
  makeSession('dns-demo','应用 A 的 DNS 延迟调查',demoQuestion),
  makeSession('baseline-demo','应用 A 的正常时段基线','对比应用 A 在异常前后的 DNS 延迟。',4),
  makeSession('resolver-demo','解析器影响范围核对','这次异常是否只影响解析器 10.24.8.53？',4),
];
let session = sessions[0];
let advanceTimer = null;
let toastTimer = null;
let reportForDownload = '';
let detailReturnFocus = null;

function setTheme(dark) {
  document.documentElement.classList.toggle('dark', dark);
  localStorage.setItem('theme', dark ? 'dark':'light');
  $('theme-toggle').innerHTML = icon(dark ? 'sun':'moon');
  $('theme-toggle').setAttribute('aria-label', dark ? '切换到浅色主题':'切换到深色主题');
}
setTheme(localStorage.getItem('theme') === 'dark');
$('theme-toggle').onclick = () => setTheme(!document.documentElement.classList.contains('dark'));

function chart() {
  return `<svg class="chart" viewBox="0 0 560 122" role="img" aria-label="示例：DNS P95 延迟从 09:00 的 18 毫秒升至 09:20 的 248 毫秒">
    <path class="chart-grid" d="M30 17H545M30 54H545M30 92H545"/>
    <text x="0" y="20">250</text><text x="0" y="57">125</text><text x="12" y="95">0</text>
    <path class="chart-fill" d="M34 86 115 85 197 71 279 54 361 17 443 25 525 31V92H34Z"/>
    <path class="chart-baseline" d="M30 86H545"/>
    <path class="chart-line" d="M34 86 115 85 197 71 279 54 361 17 443 25 525 31"/>
    <circle class="chart-point" cx="361" cy="17" r="3.5"/>
    <text x="28" y="114">09:00</text><text x="182" y="114">09:10</text><text x="345" y="114">09:20</text><text x="510" y="114">09:30</text>
  </svg>`;
}
function sourcesRow() {
  return `<div class="source-row">${sources.map((s) => `<button class="source-pill" data-action="sources" title="查看 ${escape(s.table)} 的关联方式">${icon('database')}${s.name}</button>`).join('')}<button class="source-more" data-action="sources">查看关联 ${icon('chevron','mini')}</button></div>`;
}
function finding() {
  return `<div class="finding-card"><div class="finding-heading"><div><h3>DNS 响应延迟明显偏离基线</h3><p>应用 A · 解析器 10.24.8.53 · P95</p></div><div><div class="metric">248<small>ms</small></div><div class="metric-trend">峰值为基线的 13.8 倍</div></div></div>
    ${chart()}<div class="finding-footer"><span class="legend">当前时段</span><span class="legend baseline">异常前基线</span><button class="evidence-link" data-action="evidence" data-id="latency">证据 E1 ${icon('chevron')}</button></div></div>`;
}
function step(number, title, content, duration) {
  const done = session.step >= number;
  const current = session.step + 1 === number;
  return `<section class="step ${done ? 'done': current ? 'current':'pending'}"><span class="step-marker">${done ? icon('check'): current && session.phase === 'running' ? '<span class="spinner"></span>':number}</span><h3 class="step-title">${title}<span class="step-duration">${done ? duration:current ? (session.phase === 'paused' ? '已暂停':'进行中'):'待验证'}</span></h3>${done || current ? content:''}</section>`;
}
function userMessage(text, caption = '你 · 09:42') {
  return `<div class="user-message"><div class="message-caption">${caption}</div><div class="user-bubble">${escape(text)}</div></div>`;
}
function agentHeading() {
  return `<div class="agent-heading"><span class="agent-avatar">${icon('spark')}</span>FlowSQL Agent<span class="message-caption">· 调查记录</span></div>`;
}
function renderHistory() {
  $('history-list').innerHTML = `<p class="history-label">今天</p>${sessions.map((s, i) => `${i === 2 ? '<p class="history-label">历史示例</p>':''}<button class="history-item ${session.id === s.id ? 'active':''}" data-action="history" data-id="${s.id}" ${session.id === s.id ? 'aria-current="true"':''}>${icon('chat')}<div><span class="history-title">${escape(s.title)}</span><span class="history-subtitle">${s.phase === 'completed' ? '调查完成 · 3 项证据':s.phase === 'idle' ? '等待问题':s.phase === 'paused' ? '已暂停 · 可继续':'调查中 · 跨源分析'}${s.report ? ' · 已生成报告':''}</span></div></button>`).join('')}`;
}
function renderEmpty() {
  $('conversation').innerHTML = `<section class="empty-state" id="empty-state"><div class="empty-icon">${icon('spark')}</div><h2>从一个问题开始。</h2><p>告诉我发生了什么，我来寻找相关数据、核对证据。</p><div class="starter-list">
    <button class="starter" data-action="starter" data-id="cause">${icon('target')}<div><strong>今天上午应用 A 的 DNS 为什么变慢？</strong><small>发现相关来源，逐步验证候选原因</small></div>${icon('chevron')}</button>
    <button class="starter" data-action="starter" data-id="compare">${icon('clock')}<div><strong>对比异常前后，看看变化从哪里开始。</strong><small>核对时间窗口与指标口径</small></div>${icon('chevron')}</button>
    <button class="starter" data-action="starter" data-id="scope">${icon('link')}<div><strong>这次异常影响了哪些客户端？</strong><small>关联 DNS 事务、链路观测与应用归属</small></div>${icon('chevron')}</button>
  </div><p class="field-hint" style="margin-top:20px;font-size:10px">本原型用同一组 DNS 示例数据演示调查交互。</p></section>`;
}
function renderConversation() {
  if (session.phase === 'idle') { renderEmpty(); return; }
  const intro = session.step >= 4
    ? '已完成三个来源的交叉核对。当前证据更支持网络路径劣化，但还不能确认最终根因。'
    : '我会先确认异常发生的时间和影响范围，再关联链路观测，核对是解析服务还是网络路径出现了变化。';
  const content1 = session.step >= 1 ? `<p>已从数据域中找到 3 个相关来源；应用 A 对应 24 台客户端。</p>${sourcesRow()}` : '<p>从应用归属、DNS 事务和链路观测中查找可关联的数据。</p>';
  const content2 = session.step >= 2 ? `<p>09:10 后延迟开始升高，主要集中在解析器 10.24.8.53。</p>${finding()}` : '<p>比较异常前的时延分布，核对解析器与客户端影响范围。</p>';
  const content3 = session.step >= 3
    ? `<p>同一路径丢包率峰值从 0.3% 升至 4.6%，时间变化与 DNS 延迟一致。</p><button class="skill-chip" data-action="evidence" data-id="correlation">${icon('link')}查看跨来源证据 E2 ${icon('chevron','mini')}</button>`
    : `<p>按客户端、解析器与分钟窗口关联，检查延迟升高是否伴随链路丢包。</p><div class="activity">${session.phase === 'running' ? '<span class="spinner"></span>':'⏸'}${session.phase === 'paused' ? '调查已暂停，等待继续':'正在核对网络路径与 DNS 异常时段'}</div><details class="query-details"><summary>查看关联条件与示例查询</summary><pre>${escape(query)}</pre></details>`;
  const content4 = `<p>异常集中在同一路径；其他解析器的延迟基本稳定。解析器处理日志仍然缺失。</p><button class="skill-chip" data-action="evidence" data-id="baseline">${icon('target')}查看对照证据 E3 ${icon('chevron','mini')}</button>`;
  const conclusion = session.step >= 4 ? `<section class="conclusion"><h3>候选原因：到解析器的网络路径劣化</h3><p>DNS 延迟与链路丢包同时升高，且其他解析器未出现同等变化。建议优先核查到 10.24.8.53 的路径和接口丢包。</p><small>尚未确认因果关系：需要解析器处理日志和路径设备计数器，才能进一步排除服务端负载问题。</small></section>`:'';
  $('conversation').innerHTML = `${userMessage(session.question)}${agentHeading()}<div class="agent-content"><p class="agent-intro">${intro}</p><div class="skill-row"><span class="skill-label">采用 Skills</span>${session.usedSkills.map((id) => `<button class="skill-chip" data-action="skill" data-id="${id}">${icon('book')}${skills[id].name}${icon('chevron','mini')}</button>`).join('')}</div><div class="timeline">
    ${step(1,'发现来源，确认调查范围',content1,'3 个来源')}
    ${step(2,'定位异常发生的时间与对象',content2,'证据 E1')}
    ${step(3,'关联 DNS 事务与网络路径',content3,'证据 E2')}
    ${step(4,'对比其他解析器，核对候选解释',content4,'证据 E3')}
    </div>${conclusion}${session.scopeChanges.map((text) => `<div class="context-update">${escape(text)}</div>`).join('')}
    <div class="demo-controls"><span>示例调查 · ${Math.min(session.step,4)}/4 个阶段已完成</span>${session.step < 4 ? `<button class="text-button" id="advance-button" ${session.phase === 'paused' ? 'disabled':''}>演示下一步 ${icon('chevron','mini')}</button>`:'<span>已保留 3 项示例证据</span>'}</div></div>
    ${session.followups.map((f) => `<div class="followup-block">${userMessage(f.text,'你 · 补充线索')}${agentHeading()}<div class="followup-answer">${escape(f.answer)}</div></div>`).join('')}`;
  if ($('advance-button')) $('advance-button').onclick = advance;
}
function render({scroll = false} = {}) {
  const position = $('conversation-scroll').scrollTop;
  renderHistory(); renderConversation();
  $('session-title').textContent = session.title;
  $('run-state').textContent = ({idle:'准备就绪',running:'调查中',paused:'已暂停',completed:'调查完成'})[session.phase];
  $('run-state').dataset.phase = session.phase;
  $('session-meta').textContent = session.scope.time;
  $('skill-count').textContent = session.phase === 'idle' ? '自动':session.usedSkills.length;
  $('scope-button').innerHTML = `${icon('database')}<span>${escape(session.scope.domain)}${session.scope.focus !== '应用 A' ? ' · '+escape(session.scope.focus):''}</span>${icon('chevron','mini')}`;
  $('scope-button').title = `${session.scope.domain} · ${session.scope.time} · ${session.scope.focus}`;
  $('report-button').disabled = session.step < 4;
  $('report-button').title = session.step < 4 ? '完成示例调查后生成报告':'按需生成调查报告';
  $('report-button').innerHTML = `${icon('file')}<span>${session.report ? '查看报告':'生成报告'}</span>`;
  $('pause-button').hidden = !['running','paused'].includes(session.phase);
  $('pause-button').style.display = $('pause-button').hidden ? 'none':'';
  $('pause-button').innerHTML = icon(session.phase === 'paused' ? 'play':'pause');
  $('pause-button').title = session.phase === 'paused' ? '继续调查':'暂停调查';
  $('pause-button').setAttribute('aria-label', $('pause-button').title);
  $('composer-hint').textContent = session.phase === 'idle' ? '从数据域开始，相关表由 Agent 发现': session.phase === 'paused' ? '调查已暂停，仍可补充线索':session.phase === 'completed' ? '可以继续追问，或将调查整理为报告':'调查过程中可以随时补充信息';
  $('prompt').placeholder = session.phase === 'idle' ? '描述你想调查的问题…':'补充线索，或告诉我接下来查什么…';
  $('followup-suggestions').innerHTML = session.phase === 'idle' ? '' : ['只看解析器 10.24.8.53','与异常前时段对比','还缺少哪些证据？'].map((text) => `<button class="suggestion" data-action="suggest">${text}</button>`).join('');
  $('conversation-scroll').scrollTop = scroll ? $('conversation-scroll').scrollHeight:position;
}

function schedule() {
  clearTimeout(advanceTimer);
  // Manual first view is stable for review. Starting/resuming plays remaining stages slowly.
  if (session.phase === 'running') advanceTimer = setTimeout(advance, 14000);
}
function advance() {
  if (session.phase !== 'running') return;
  session.step += 1;
  if (session.step >= 4) session.phase = 'completed';
  render(); schedule();
}
function newInvestigation() {
  clearTimeout(advanceTimer);
  session = makeSession('draft-'+crypto.randomUUID(),'新的调查','',0);
  session.phase = 'idle';
  document.body.classList.remove('sidebar-open');
  $('prompt').value = ''; render(); $('prompt').focus();
}
function submit(text) {
  if (!text.trim()) { $('prompt').focus(); return; }
  if (session.phase === 'idle') {
    session.question = text;
    session.title = text.length > 22 ? text.slice(0,22)+'…':text;
    session.phase = 'running';
    session.step = 0;
    sessions.unshift(session);
    render(); schedule();
  } else {
    let answer = '已记录这条调查线索。原型继续展示预设的跨来源核对过程；真实 Agent 将据此调整后续计划。';
    if (text.includes('解析器') || text.includes('10.24.8.53')) {
      session.scope.focus = '应用 A / 解析器 10.24.8.53';
      answer = '已将关注点收窄到解析器 10.24.8.53，保留 DNS 事务、链路观测和应用归属三个来源。接下来会核对同一路径的异常，并保留其他解析器作为对照。';
    } else if (text.includes('缺少') || text.includes('证据')) {
      answer = '还缺少解析器处理日志与路径设备的接口计数器。当前证据可以证明延迟与丢包在同一时段升高，但不足以证明因果关系，也不能完全排除解析器负载异常。';
    } else if (text.includes('对比') || text.includes('基线')) {
      if (!session.usedSkills.includes('baseline')) session.usedSkills.push('baseline');
      answer = '已加入“时段基线对比”Skill。示例将以 09:00–09:10 的异常前窗口为基线，保持应用、解析器和统计口径一致；跨来源核对继续保留。';
    }
    session.followups.push({text,answer});
    render({scroll:true});
  }
  $('prompt').value = ''; $('send').disabled = true;
}
$('composer').onsubmit = (event) => { event.preventDefault(); submit($('prompt').value.trim()); };
$('prompt').oninput = () => { $('send').disabled = !$('prompt').value.trim(); };
$('prompt').onkeydown = (event) => {
  if (event.key === 'Enter' && !event.shiftKey && !event.isComposing) { event.preventDefault(); submit($('prompt').value.trim()); }
};
$('send').disabled = true;
$('new-investigation').onclick = newInvestigation;
$('replay-button').onclick = () => {
  clearTimeout(advanceTimer);
  session.step = 0; session.phase = 'running'; session.report = false;
  if (!session.question) { session.question = demoQuestion; session.title = '应用 A 的 DNS 延迟调查'; sessions.unshift(session); }
  session.followups = []; session.scopeChanges = [];
  session.usedSkills = ['dns','correlation'];
  render(); $('conversation-scroll').scrollTop = 0; schedule();
};
$('pause-button').onclick = () => {
  session.phase = session.phase === 'paused' ? 'running':'paused';
  render(); schedule();
};
function sidebarToggle() {
  document.body.classList.toggle(innerWidth <= 760 ? 'sidebar-open':'sidebar-collapsed');
}
$('sidebar-toggle').onclick = sidebarToggle;
$('sidebar-backdrop').onclick = () => document.body.classList.remove('sidebar-open');
document.addEventListener('keydown', (event) => {
  if (event.key.toLowerCase() === 'n' && !event.ctrlKey && !event.metaKey && !event.altKey && !event.target.matches('input,textarea,select') && !document.querySelector('dialog[open]')) newInvestigation();
});

function showDetail(kicker, title, html) {
  const wasOpen = $('detail-dialog').open;
  if (!wasOpen) detailReturnFocus = document.activeElement;
  $('detail-kicker').textContent = kicker;
  $('detail-title').textContent = title;
  $('detail-body').innerHTML = html;
  $('detail-body').scrollTop = 0;
  if (!wasOpen) $('detail-dialog').showModal();
  $('detail-close').focus();
}
$('detail-close').onclick = () => $('detail-dialog').close();
$('detail-dialog').addEventListener('close', () => detailReturnFocus?.focus());
$('detail-dialog').addEventListener('click', (event) => { if (event.target === $('detail-dialog') && event.clientX < $('detail-dialog').getBoundingClientRect().left) $('detail-dialog').close(); });

function showSkill(id) {
  const skill = skills[id];
  showDetail('SKILL · 调查方法', skill.name, `<span class="badge">${session.usedSkills.includes(id) && session.phase !== 'idle' ? '本次调查已采用':'可用方法'}</span><h3>采用原因</h3><p>${skill.reason}</p><h3>执行步骤</h3><ol class="skill-steps">${skill.steps.map((s) => `<li>${s}</li>`).join('')}</ol><h3>需要的数据</h3><p>${id === 'dns' ? 'DNS 事务中的时间、客户端、解析器、延迟与响应状态。': id === 'correlation' ? '来源描述、关联键、时间口径与数据覆盖率。':'同口径指标、两个时间窗口和各自的样本量。'}</p><h3>结果会出现在哪里</h3><p>调查记录中的阶段性发现与证据引用。遇到缺少的数据时，会明确说明缺口。</p><div class="detail-callout">此处展示拟议 Skill 交互，使用预设示例，不代表后端已实现技能选择。</div>`);
}
function showSkills() {
  showDetail('SKILLS', '调查方法', `<p>Agent 根据问题采用合适的方法。点击查看适用原因、执行步骤与所需数据。</p>${Object.entries(skills).map(([id,s]) => `<button class="skill-library-card" data-action="skill" data-id="${id}"><div>${icon('book')}${s.name}</div><p>${s.desc}</p><span class="badge">${session.usedSkills.includes(id) && session.phase !== 'idle' ? '本次已采用':'可用'}</span></button>`).join('')}`);
}
$('skills-button').onclick = showSkills;
$('skills-library').onclick = showSkills;
function showSources() {
  showDetail('数据来源 · 3 个关联来源', 'Agent 如何找到这些数据', `<p>在「${escape(session.scope.domain)}」内，根据应用、解析器和时间定位来源。选择关注对象不会移除其他关联来源。</p>${sources.map((s,i) => `<section class="source-detail"><div>${icon('database')}${s.name}<span class="badge">${s.rows} 条示例记录</span></div><code>${s.table}</code><p>${s.role}</p><code>关联字段：${s.keys}</code></section>${i === 0 ? `<div class="relation">${icon('link')}客户端 + 解析器 + 分钟窗口</div>`:i === 1 ? `<div class="relation">${icon('link')}客户端 IP ↔ 应用归属</div>`:''}`).join('')}<div class="detail-callout">链路数据按分钟聚合；时间一致只支持相关性，不能直接证明单次 DNS 事务的因果关系。</div>`);
}
function showEvidence(id) {
  const titles = {latency:'DNS 延迟在 09:10 后升高',correlation:'同一路径的丢包同步升高',baseline:'其他解析器未出现同等异常'};
  const evidenceIds = {latency:'E1',correlation:'E2',baseline:'E3'};
  let body;
  if (id === 'baseline') {
    body = `<h3>对照观察</h3><p>同一应用、同一异常窗口内，另一解析器的延迟仍接近基线。示例排除了“所有解析器同时变慢”的解释。</p><div class="table-wrap"><table><thead><tr><th>解析器</th><th>基线 P95</th><th>异常窗口 P95</th></tr></thead><tbody><tr><td>10.24.8.53</td><td>18 ms</td><td>248 ms</td></tr><tr><td>10.24.8.54</td><td>20 ms</td><td>23 ms</td></tr></tbody></table></div><h3>来源与口径</h3><p>npm_dns_transaction · service_inventory<br>应用 A；基线 09:00–09:10；异常窗口 09:10–09:30。</p><h3>示例查询</h3><pre>${escape("SELECT resolver_ip, window, p95(latency_ms)\nFROM npm_dns_transaction\nWHERE client_ip IN (应用A对应的主机)\nGROUP BY resolver_ip, window;\n-- 仅展示查询意图")}</pre>`;
  } else if (id === 'latency') {
    const latencyQuery = `SELECT minute, p95(latency_ms) AS dns_p95_ms\nFROM npm_dns_transaction d\nJOIN service_inventory s ON d.client_ip = s.host_ip\nWHERE s.service_name = '应用 A'\n  AND d.resolver_ip = '10.24.8.53'\nGROUP BY minute;\n-- 示例查询，不在此页面执行`;
    body = `<div class="detail-metrics"><div><small>DNS 延迟峰值 · P95</small><strong>248 <span>ms</span></strong></div><div><small>异常前基线 · P95</small><strong>18 <span>ms</span></strong></div></div>${chart()}<h3>观察到的事实</h3><p>09:10 后，应用 A 到解析器 10.24.8.53 的 DNS 延迟持续升高。此证据尚不能解释延迟的原因，需要继续核对网络与解析服务。</p><div class="table-wrap"><table><thead><tr><th>时间</th><th>DNS P95</th></tr></thead><tbody>${observations.map((r) => `<tr><td>${r[0]}</td><td>${r[1]} ms</td></tr>`).join('')}</tbody></table></div><h3>来源与口径</h3><p>npm_dns_transaction + service_inventory；应用 A，解析器 10.24.8.53，按分钟统计。</p><h3>示例查询</h3><pre>${escape(latencyQuery)}</pre>`;
  } else {
    body = `<div class="detail-metrics"><div><small>DNS 延迟峰值 · P95</small><strong>248 <span>ms</span></strong></div><div><small>同路径丢包峰值</small><strong>4.6 <span>%</span></strong></div></div>${chart()}<h3>${id === 'latency' ? '观察到的事实':'关联观察'}</h3><p>09:10 后，应用 A 到解析器 10.24.8.53 的 DNS 延迟持续升高；同一路径的分钟丢包率也同步上升。</p><div class="table-wrap"><table><thead><tr><th>时间</th><th>DNS P95</th><th>链路丢包率</th></tr></thead><tbody>${observations.map((r) => `<tr><td>${r[0]}</td><td>${r[1]} ms</td><td>${r[2]}</td></tr>`).join('')}</tbody></table></div><h3>来源与关联条件</h3><p>npm_dns_transaction + network_link_metrics + service_inventory。通过应用对应的客户端、解析器 IP 和分钟窗口关联。</p><h3>示例查询</h3><pre>${escape(query)}</pre>`;
  }
  showDetail(`证据 ${evidenceIds[id]} · 示例数据`,titles[id],body+`<div class="detail-callout">证据限制：示例仅展示相关性。没有解析器处理日志和设备接口计数器，尚不能确认根因。</div><button class="outline-button" style="margin-top:18px" data-action="ask-evidence">${icon('chat')}围绕这项证据追问</button>`);
}

function reportMarkdown() {
  return `# ${session.title}\n\n> FlowSQL 页面原型 · 示例数据；不是实际诊断结果。\n\n## 调查问题\n${session.question}\n\n## 关注范围\n${session.scope.domain}；${session.scope.time}；${session.scope.focus}\n\n说明：范围控件用于演示交互；以下数据固定来自应用 A 在 09:00–09:30 的示例。\n\n## 事实与证据\n- E1：解析器 10.24.8.53 的 DNS P95 从基线 18 ms 升至峰值 248 ms。\n- E2：相同网络路径的丢包率从 0.3% 升至峰值 4.6%。\n- E3：对照解析器 10.24.8.54 的 P95 从 20 ms 变为 23 ms。\n\n## 候选解释\n网络路径劣化更符合当前观察，尚未确认因果关系。\n\n## 数据来源\n- npm_dns_transaction\n- network_link_metrics\n- service_inventory\n关联：client_ip、resolver_ip / peer_ip、分钟窗口。\n\n## 证据缺口与下一步\n需要解析器处理日志和路径设备接口计数器；核查网络丢包并排除解析器负载异常。\n\n## 用户补充\n${session.followups.map((f) => '- '+f.text).join('\n') || '无'}\n`;
}
function showReport() {
  session.report = true; render();
  reportForDownload = reportMarkdown();
  showDetail('调查成果 · 示例报告', '应用 A DNS 延迟调查报告', `<span class="badge">根据当前调查整理</span><p>示例数据 · 来源与证据可追溯</p><h3>调查问题</h3><p>${escape(session.question)}</p><h3>主要发现</h3><p>09:10 后，应用 A 到解析器 10.24.8.53 的 DNS 延迟与链路丢包同步升高，其他解析器基本稳定。</p><h3>证据</h3>${['latency','correlation','baseline'].map((id,i) => `<button class="skill-library-card" data-action="evidence" data-id="${id}"><div>证据 E${i+1} ${icon('chevron')}</div><p>${['延迟峰值 248 ms，基线 18 ms。','同路径丢包峰值 4.6%，基线 0.3%。','对照解析器 P95 仅从 20 ms 变为 23 ms。'][i]}</p></button>`).join('')}<h3>候选解释与限制</h3><p>网络路径劣化更符合当前观察。时间相关性尚不能证明因果关系，仍需排除解析器负载异常。</p><h3>建议下一步</h3><p>核查路径设备的接口丢包与解析器处理日志。将新证据加入本次调查后再确认根因。</p><button class="primary-button" id="download-report">${icon('download')}下载 Markdown 报告</button>`);
  $('download-report').onclick = () => {
    const url = URL.createObjectURL(new Blob([reportForDownload], {type:'text/markdown;charset=utf-8'}));
    const link = document.createElement('a'); link.href = url; link.download = 'FlowSQL-诊断原型-示例报告.md'; link.click();
    setTimeout(() => URL.revokeObjectURL(url),1000);
    toast('已下载示例报告');
  };
}
$('report-button').onclick = showReport;

function toast(text) {
  clearTimeout(toastTimer); $('toast').textContent = text; $('toast').hidden = false;
  toastTimer = setTimeout(() => { $('toast').hidden = true; },3000);
}
$('scope-button').onclick = () => {
  $('scope-domain').value = session.scope.domain;
  $('scope-time').value = session.scope.time;
  $('scope-focus').value = session.scope.focus;
  $('scope-dialog').showModal();
};
for (const id of ['scope-close','scope-cancel']) $(id).onclick = () => $('scope-dialog').close();
$('scope-form').onsubmit = (event) => {
  event.preventDefault();
  session.scope = {domain:$('scope-domain').value,time:$('scope-time').value,focus:$('scope-focus').value.trim() || '全部授权对象'};
  if (session.phase !== 'idle') session.scopeChanges.push(`关注范围已更新：${session.scope.time} · ${session.scope.focus}。保留全部关联来源。示例证据仍采用预设数据。`);
  $('scope-dialog').close(); render(); toast('已更新关注范围，关联来源保持可用');
};
document.addEventListener('click', (event) => {
  const button = event.target.closest('[data-action]');
  if (!button) return;
  const {action,id} = button.dataset;
  if (action === 'skill') showSkill(id);
  if (action === 'sources') showSources();
  if (action === 'evidence') showEvidence(id);
  if (action === 'suggest') submit(button.textContent);
  if (action === 'starter') submit(({cause:demoQuestion,compare:'对比应用 A 异常前后的 DNS 延迟。',scope:'这次 DNS 异常影响了哪些客户端？'})[id]);
  if (action === 'history') {
    clearTimeout(advanceTimer);
    session = sessions.find((s) => s.id === id);
    document.body.classList.remove('sidebar-open');
    $('prompt').value = ''; $('send').disabled = true;
    render(); $('conversation-scroll').scrollTop = 0;
  }
  if (action === 'ask-evidence') {
    const title = $('detail-title').textContent;
    $('detail-dialog').close();
    $('prompt').value = `关于“${title}”，还需要哪些证据才能确认原因？`;
    $('send').disabled = false; $('prompt').focus();
  }
});
render();
