import assert from 'node:assert/strict';
import { writeFile } from 'node:fs/promises';
import path from 'node:path';
import { Browser, wait, pause } from '../test_diagnosis_workspace/cdp.mjs';

const [base, evidence] = process.argv.slice(2), browser = await new Browser().start();
const checks = [], failures = [], screenshots = [], contrastChecks = [];
const check = text => { checks.push(text); console.log('PASS', text); };
const q = JSON.stringify;
let taskFailure = false, graphFailure = false, holdTasks = false, held = [];
let configMode = '', kafkaMode = '', heldLists = [];
const longError = 'UI_RESPONSE_FIXTURE: ' + '上游暂不可用；输入和上次快照必须保留。'.repeat(150);
const graph = { task_id:'ui-task', status:'completed', task_kind:'batch', runtime_kind:'batch',
  snapshot_time_ms: Date.now(), sql_text:'SELECT * FROM dataframe.sample', next_cursor:0, events:[],
  nodes:[{id:'source',kind:'channel',name:'dataframe.sample',sql_index:0,status:'completed',processed_rows:2,output_rows:2},
    {id:'worker',kind:'operator',name:'transfer',sql_index:0,status:'completed',processed_rows:2,output_rows:2}],
  edges:[{id:'transfer',from:'source',to:'worker',edge_kind:'data',trigger:'on_data'}] };
async function respond(id, body, code=200) {
  await browser.send('Fetch.fulfillRequest',{requestId:id,responseCode:code,responseHeaders:[{name:'Content-Type',value:'application/json'}],body:Buffer.from(JSON.stringify(body)).toString('base64')});
}
browser.onEvent = (name, event) => {
  if(name!=='Fetch.requestPaused') return;
  (async()=>{
    const url=new URL(event.request.url), id=event.requestId;
    if(url.pathname==='/api/tasks/list') {
      if(holdTasks) { held.push(id); return; }
      return respond(id,taskFailure?{error:longError}:[],taskFailure?503:200);
    }
    if(url.pathname==='/api/tasks/runtime/graph/query') return respond(id,graphFailure?{error:longError}:graph,graphFailure?503:200);
    if(url.pathname==='/api/operators/list') return respond(id,url.searchParams.get('type')==='builtin'?[{name:'transfer',description:'UI fixture built-in transfer',active:1}]:[]);
    if(url.pathname==='/api/channels/config/list' || url.pathname==='/api/channels/kafka/channels/query') {
      const mode=url.pathname.includes('/config/')?configMode:kafkaMode;
      if(mode==='hold') { heldLists.push(id); return; }
      if(mode==='failure') return respond(id,{error:'UI_RESPONSE_FIXTURE: 通道列表暂不可用'},503);
      if(mode==='page' || mode==='page-failure') {
        const payload=JSON.parse(event.request.postData), next=!!(payload.cursor || payload.after);
        if(next && mode==='page-failure') return respond(id,{error:'UI_RESPONSE_FIXTURE: 后续分页暂不可用'},503);
        return respond(id,{items:[{name:next?'ui-page-last':'ui-page-first',current_revision:1,format:'json',schema_id:'ui.schema',content_bytes:2,updated_at_unix_ms:1}],next_cursor:next?'':'page-next'});
      }
    }
    await browser.send('Fetch.continueRequest',{requestId:id});
  })().catch(error=>failures.push(error.message));
};
const visible = selector => browser.evaluate(`!![...document.querySelectorAll(${q(selector)})].find(e=>e.getBoundingClientRect().height)`);
const channelCount = label => browser.evaluate(`[...document.querySelectorAll('.channel-type-item')].find(e=>e.textContent.trim().startsWith(${q(label)})).querySelector('.el-tag').textContent.trim()`);
async function releaseLists() {
  for(const id of heldLists) await browser.send('Fetch.continueRequest',{requestId:id});
  heldLists=[];
}
async function click(selector) {
  await pause(350);
  await wait(()=>browser.evaluate(`(()=>{const e=document.querySelector(${q(selector)});if(!e)return false;e.scrollIntoView({block:'center'});const r=e.getBoundingClientRect(),hit=document.elementFromPoint(r.x+r.width/2,r.y+r.height/2);return r.height>0&&!!hit&&(hit===e||e.contains(hit))})()`),'uncovered control '+selector);
  await browser.click(selector);
}
async function clickText(text, scope='document', exact=true) {
  await wait(()=>browser.evaluate(`(()=>{const e=[...(${scope}).querySelectorAll('button,[role=tab],.el-dropdown-menu__item')].find(e=>e.getBoundingClientRect().height && ${exact?'e.textContent.trim()===':'e.textContent.includes('}${q(text)}${exact?'':')'});if(!e)return false;e.dataset.uiClick='target';return true})()`),'control '+text);
  // Wait for Element Plus entry/exit animation and the actual mouse hit target.
  await click('[data-ui-click="target"]');
  await browser.evaluate(`document.querySelector('[data-ui-click="target"]')?.removeAttribute('data-ui-click')`);
}
async function field(label, text) {
  const selector=await browser.evaluate(`(()=>{const item=[...document.querySelectorAll('.el-dialog .el-form-item')].find(e=>e.getBoundingClientRect().height&&e.querySelector('label')?.textContent.trim()===${q(label)});const e=item?.querySelector('input:not([type=hidden]),textarea');if(!e)throw Error('missing field ${label}');e.dataset.uiField='target';return '[data-ui-field="target"]'})()`);
  await browser.fill(selector,text);
  await browser.evaluate(`document.querySelector('[data-ui-field="target"]').removeAttribute('data-ui-field')`);
}
async function go(route) {
  await browser.navigate(base+route);
  await wait(()=>browser.evaluate(`location.pathname===${q(route)} && !!document.querySelector('.page-title')`),'route '+route);
  await pause(250);
}
function renderedContrast() {
  const rgba = value => { const c=value.match(/[\d.]+/g).map(Number); return [c[0],c[1],c[2],c[3]??1]; };
  const blend = (fg,bg) => fg.slice(0,3).map((v,i)=>v*fg[3]+bg[i]*(1-fg[3]));
  const background = element => {
    const layers=[];
    for(let e=element;e;e=e.parentElement) layers.push(rgba(getComputedStyle(e).backgroundColor));
    return layers.reverse().reduce((bg,fg)=>blend(fg,bg),[255,255,255]);
  };
  const luminance = rgb => rgb.map(v=>{v/=255;return v<=.04045?v/12.92:((v+.055)/1.055)**2.4;}).reduce((sum,v,i)=>sum+v*[.2126,.7152,.0722][i],0);
  const ratio = (fg,bg) => { const a=luminance(fg),b=luminance(bg);return (Math.max(a,b)+.05)/(Math.min(a,b)+.05); };
  const visible = e => { const r=e.getBoundingClientRect();return r.width>0&&r.height>0&&r.right>0&&r.left<innerWidth&&r.bottom>0&&r.top<innerHeight; };
  const samples=[];
  for(const e of document.querySelectorAll('.el-table th .cell,.el-table td .cell,.el-tag,.el-button,.el-radio-button__inner,.el-tabs__item,.operator-type-item,.channel-type-item,.ui-help-trigger,.stat-value,.stat-label')) {
    if(!visible(e)||!e.textContent.trim()||e.closest(':disabled,.is-disabled')) continue;
    const bg=background(e),fg=blend(rgba(getComputedStyle(e).color),bg);
    samples.push({text:e.textContent.trim().slice(0,50),kind:e.className,fg,bg,contrast:ratio(fg,bg),required:4.5});
  }
  for(const e of document.querySelectorAll('input[placeholder]')) {
    if(!visible(e)||e.disabled||!e.placeholder) continue;
    const bg=background(e),fg=blend(rgba(getComputedStyle(e,'::placeholder').color),bg);
    samples.push({text:e.placeholder,kind:'placeholder',fg,bg,contrast:ratio(fg,bg),required:4.5});
    const wrapper=e.closest('.el-input__wrapper'),shadow=wrapper&&getComputedStyle(wrapper).boxShadow.match(/rgba?\([^)]*\)/);
    if(shadow) samples.push({text:e.placeholder,kind:'input boundary',contrast:ratio(blend(rgba(shadow[0]),bg),bg),required:3});
  }
  return samples;
}
const settleColors = () => wait(()=>browser.evaluate(`!document.getAnimations().some(a=>a instanceof CSSTransition && a.playState==='running')`),'theme and hover transitions finished');
async function checkLightContrast(label,width) {
  const samples=await browser.evaluate(`(${renderedContrast.toString()})()`);
  assert(samples.length>0,label+' must exercise rendered text');
  for(const sample of samples) assert(sample.contrast>=sample.required,JSON.stringify({label,width,...sample}));
  const hover=await browser.evaluate(`(()=>{const e=[...document.querySelectorAll('.app-main .el-button:not(:disabled):not(.is-disabled)')].find(e=>{const r=e.getBoundingClientRect();return e.textContent.trim()&&r.width>0&&r.height>0&&r.top>=0&&r.bottom<innerHeight&&r.left>=0&&r.right<innerWidth});if(!e)return null;const r=e.getBoundingClientRect();return {x:r.x+r.width/2,y:r.y+r.height/2}})()`);
  if(hover) {
    await browser.send('Input.dispatchMouseEvent',{type:'mouseMoved',...hover}); await settleColors();
    for(const sample of await browser.evaluate(`(${renderedContrast.toString()})()`)) assert(sample.contrast>=sample.required,JSON.stringify({label,width,state:'hover',...sample}));
    await browser.send('Input.dispatchMouseEvent',{type:'mouseMoved',x:8,y:70}); await settleColors();
  }
  contrastChecks.push({label,width,samples});
}
async function matrix(route, label, after) {
  await go(route); if(after) await after();
  for(const [width,height] of [[1366,768],[1920,1080],[768,1024]]) for(const theme of ['light','dark']) {
    await browser.send('Emulation.setDeviceMetricsOverride',{width,height,deviceScaleFactor:1,mobile:false});
    await browser.evaluate(`document.documentElement.classList.toggle('dark',${theme==='dark'});localStorage.setItem('theme',${q(theme)})`);
    await browser.send('Input.dispatchMouseEvent',{type:'mouseMoved',x:8,y:70});
    await settleColors();
    if(theme==='light') await checkLightContrast(label,width);
    assert(await browser.evaluate('document.documentElement.scrollWidth<=innerWidth'),`${label} ${width} ${theme}: page overflow`);
    const metrics=await browser.evaluate(`(()=>{const title=document.querySelector('.page-title'), buttons=[...document.querySelectorAll('button.el-button')].filter(e=>e.getBoundingClientRect().height&&!e.closest('.el-dialog,.el-drawer'));return {title:getComputedStyle(title).fontSize,controls:buttons.map(e=>Math.round(e.getBoundingClientRect().height))}})()`);
    assert.equal(metrics.title,'24px',label); assert(metrics.controls.every(h=>h===32),JSON.stringify({label,metrics}));
    const file=`${label}-${width}-${theme}.png`; await browser.screenshot(path.join(evidence,file)); screenshots.push(file);
  }
  check(label+' three windows, both themes, aligned 32px controls and no page overflow');
}
async function post(operation,payload) {
  const response=await fetch(base+'/api/channels/config/'+operation,{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(payload)});
  const body=await response.json(); assert(response.ok,JSON.stringify(body)); return body;
}
try {
  await browser.send('Fetch.enable',{patterns:[{urlPattern:'*/api/tasks/*'},{urlPattern:'*/api/operators/list*'},{urlPattern:'*/api/channels/config/list'},{urlPattern:'*/api/channels/kafka/channels/query'}]});
  holdTasks=true; await go('/dashboard');
  assert(await visible('.el-loading-mask')); assert.match(await browser.evaluate(`document.querySelector('.stats-row').textContent`),/—/);
  holdTasks=false; for(const id of held) await respond(id,[]); held=[];
  await wait(()=>browser.evaluate(`!document.querySelector('.stats-row').textContent.includes('—')`),'actual zero task count');
  taskFailure=true; await go('/dashboard');
  await wait(()=>visible('.ui-status[data-tone="danger"]'),'dashboard failed');
  assert(await browser.evaluate(`[...document.querySelectorAll('.stat-value')].every(e=>e.textContent.includes('—'))`));
  taskFailure=false; await clickText('重试');
  await wait(()=>browser.evaluate(`!document.querySelector('.stats-row').textContent.includes('—')`),'dashboard retry');
  check('loading, unknown, failed and actual zero counts are distinct; retry recovers');
  await matrix('/dashboard','dashboard');
  configMode='hold'; kafkaMode='hold'; await go('/channels');
  await wait(()=>heldLists.length===2,'both category counts requested before opening either category');
  assert.equal(await channelCount('配置通道'),'—'); assert.equal(await channelCount('Kafka 通道'),'—');
  assert(!await visible('.config-channels')); assert(!await visible('.kafka-channels'));
  configMode=''; kafkaMode=''; await releaseLists();
  await wait(async()=>await channelCount('配置通道')==='0','actual empty config count');
  await wait(async()=>await channelCount('Kafka 通道')==='1','seeded Kafka count without opening category');
  assert.match(await browser.evaluate(`document.querySelector('.channel-type-item.active').textContent`),/DataFrame/);
  configMode='failure'; kafkaMode='failure'; await go('/channels');
  await wait(()=>visible('.channel-count-feedback[data-tone="danger"]'),'count failure is recoverable without opening categories');
  assert.equal(await channelCount('配置通道'),'—'); assert.equal(await channelCount('Kafka 通道'),'—');
  configMode=''; kafkaMode=''; await clickText('重试',`document.querySelector('.channel-count-feedback')`);
  await wait(async()=>await channelCount('配置通道')==='0' && await channelCount('Kafka 通道')==='1','count-only retry');
  assert(!await visible('.channel-count-feedback'));
  configMode='failure'; await go('/channels'); await clickText('配置通道','document',false);
  await wait(()=>visible('.config-channels .ui-status[data-tone="danger"]'),'config list failure');
  assert.equal(await channelCount('配置通道'),'—');
  configMode=''; await clickText('重试',`document.querySelector('.config-channels')`);
  await wait(async()=>await channelCount('配置通道')==='0','config count retry');
  configMode='page'; kafkaMode='page'; await go('/channels');
  await wait(async()=>await channelCount('配置通道')==='2' && await channelCount('Kafka 通道')==='2','both paginated totals before opening categories');
  await clickText('配置通道','document',false);
  await wait(()=>browser.evaluate(`document.querySelectorAll('.config-channels .el-table__body-wrapper tbody tr').length===1`),'first config page');
  assert.equal(await channelCount('配置通道'),'2','first page must not overwrite total');
  await clickText('加载更多');
  await wait(()=>browser.evaluate(`document.querySelectorAll('.config-channels .el-table__body-wrapper tbody tr').length===2`),'second config page');
  assert.equal(await channelCount('配置通道'),'2','loading more must not inflate total');
  configMode='page-failure'; kafkaMode=''; await go('/channels');
  await wait(()=>visible('.channel-count-feedback[data-tone="danger"]'),'later count page failure');
  assert.equal(await channelCount('配置通道'),'—','partial count must not appear as complete total');
  await wait(async()=>await channelCount('Kafka 通道')==='1','config failure does not mask Kafka count');
  configMode='page'; await clickText('重试',`document.querySelector('.channel-count-feedback')`);
  await wait(async()=>await channelCount('配置通道')==='2','complete total after later-page retry');
  configMode=''; kafkaMode='hold'; await go('/channels'); await clickText('Kafka 通道','document',false);
  assert.equal(await channelCount('Kafka 通道'),'—');
  kafkaMode=''; await releaseLists();
  await wait(async()=>await channelCount('Kafka 通道')==='1','actual seeded Kafka count');
  kafkaMode='failure'; await clickText('刷新列表');
  await wait(()=>visible('.kafka-channels .ui-status[data-tone="danger"]'),'Kafka list failure');
  assert.equal(await channelCount('Kafka 通道'),'—');
  kafkaMode=''; await clickText('重试',`document.querySelector('.kafka-channels')`);
  await wait(async()=>await channelCount('Kafka 通道')==='1','Kafka count retry');
  check('all category counts load on entry; full pagination, real zero, independent failure, refresh and retry stay accurate');
  await matrix('/channels','channels');
  await matrix('/channels','config',()=>clickText('配置通道', 'document',false));
  await clickText('新建配置通道'); await field('通道名称','ui-config'); await field('Schema ID','ui.schema');
  const content=JSON.stringify({label:'保留配置原文',items:Array.from({length:40},(_,i)=>i)},null,2);
  await field('配置内容',content); await clickText('发布',`document.querySelector('.el-dialog')`);
  await wait(()=>browser.evaluate(`document.querySelector('.config-channels .el-table').textContent.includes('ui-config')`),'real config publish');
  await wait(async()=>await channelCount('配置通道')==='1','actual published config count');
  await wait(()=>browser.evaluate(`![...document.querySelectorAll('.el-dialog')].some(e=>e.getBoundingClientRect().height)`),'published dialog closed');
  await pause(350);
  const saved=await post('resolve',{exact_reference:'config.ui-config@1'});
  assert.equal(Buffer.from(saved.content_base64,'base64').toString('utf8'),content);
  await clickText('编辑并发布');
  await wait(()=>browser.evaluate(`document.querySelector('.el-dialog textarea')?.value===${q(content)}`),'existing content');
  await field('配置内容','{"draft":"必须保留"}');
  await post('publish',{name:'ui-config',expected_current_revision:1,format:'json',schema_id:'ui.schema',content_base64:Buffer.from('{"external":true}').toString('base64')});
  await clickText('发布',`document.querySelector('.el-dialog')`);
  await wait(()=>visible('.el-dialog .ui-status[data-tone="danger"]'),'revision conflict');
  assert.equal(await browser.evaluate(`document.querySelector('.el-dialog textarea').value`),'{"draft":"必须保留"}');
  await click('.el-dialog .ui-status[data-tone="danger"] .ui-help-trigger');
  await wait(()=>visible('.ui-detail-dialog'),'conflict reason');
  assert.match(await browser.evaluate(`document.querySelector('.ui-detail-dialog').textContent`),/内容已更新/);
  await click('.ui-detail-dialog .el-dialog__headerbtn');
  await wait(async()=>!await visible('.ui-detail-dialog'),'conflict details closed');
  await pause(350);
  await wait(()=>browser.evaluate(`document.activeElement?.classList.contains('ui-help-trigger')`),'feedback focus return');
  await clickText('取消',`document.querySelector('.el-dialog')`);
  await wait(()=>browser.evaluate(`![...document.querySelectorAll('.el-dialog')].some(e=>e.getBoundingClientRect().height)`),'form close');
  await go('/channels'); await clickText('配置通道','document',false);
  await click('[aria-label="更多配置操作"]'); await clickText('版本历史');
  await wait(()=>browser.evaluate(`document.querySelector('.el-drawer')?.textContent.includes('r2')`),'real history');
  await browser.screenshot(path.join(evidence,'config-history-dark.png'));
  await click('.el-drawer__close-btn');
  await wait(async()=>!await visible('.el-drawer'),'history closed');
  check('actual config publish, exact original text, revision conflict draft and history survive');
  await matrix('/channels','kafka',()=>clickText('Kafka 通道','document',false));
  await clickText('连接配置'); await clickText('新建连接配置');
  await field('名称','ui-connection'); await field('Bootstrap servers','unused.invalid:9092');
  assert(!await visible('.el-dialog input[type=password]'));
  await clickText('保存连接',`document.querySelector('.el-dialog')`);
  await wait(()=>browser.evaluate(`document.querySelector('.kafka-list').textContent.includes('ui-connection')`),'real Kafka config save');
  await wait(async()=>await channelCount('Kafka 通道')==='1','connection configurations are not counted as Kafka channels');
  await click('.kafka-list .el-table__body tr:last-child button');
  await wait(()=>visible('.el-dialog'),'connection edit');
  assert(await browser.evaluate(`document.querySelector('.el-dialog input').disabled`));
  await clickText('取消',`document.querySelector('.el-dialog')`);
  check('Kafka connection saves against real backend; saved identity is read only');
  const added=await fetch(base+'/api/channels/kafka/channels/add',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({name:'ui-count-channel',connection_name:'ui-connection',role:'sink',topic:'ui-count-topic',payload_kind:'structured'})});
  assert(added.ok,await added.text());
  await clickText('通道',`document.querySelector('.kafka-channels')`); await clickText('刷新列表');
  await wait(async()=>await channelCount('Kafka 通道')==='2','Kafka total refresh after real backend addition');
  await browser.evaluate(`(()=>{const row=[...document.querySelectorAll('.kafka-list tbody tr')].find(e=>e.textContent.includes('ui-count-channel'));row.querySelector('[aria-label="更多 Kafka 操作"]').dataset.uiCountDelete='target'})()`);
  await click('[data-ui-count-delete="target"]'); await clickText('删除');
  await click('.el-message-box__btns .el-button--primary');
  await wait(async()=>await channelCount('Kafka 通道')==='1','Kafka total automatically updates after real UI deletion');
  await wait(()=>browser.evaluate(`!document.querySelector('.kafka-list').textContent.includes('ui-count-channel')`),'deleted Kafka channel disappears');
  check('Kafka counts exclude connections and update after refresh and real UI deletion');
  await matrix('/operators','operators',()=>clickText('内置算子','document',false));
  await matrix('/semantics','semantics');
  await matrix('/tasks','sql');
  await matrix('/tasks/runtime/ui-task','runtime');
  const canvas=await browser.evaluate(`document.querySelector('.canvas-wrap').getBoundingClientRect().height`);
  await click('[aria-label="运行实例信息"]');
  await wait(()=>visible('.ui-detail-dialog'),'runtime details');
  assert.equal(await browser.evaluate(`document.querySelector('.canvas-wrap').getBoundingClientRect().height`),canvas);
  await click('.ui-detail-dialog .el-dialog__headerbtn');
  await wait(async()=>!await visible('.ui-detail-dialog'),'runtime details closed');
  await browser.evaluate(`document.querySelector('.runtime-node').focus()`); await browser.key('Enter');
  await wait(()=>visible('dialog.semantic-json-window[open]'),'keyboard node');
  assert.match(await browser.evaluate(`document.querySelector('[data-testid=semantic-json-content]').textContent`),/processed_rows/);
  await browser.send('Input.dispatchKeyEvent',{type:'keyDown',key:'Escape',code:'Escape',windowsVirtualKeyCode:27});
  await browser.send('Input.dispatchKeyEvent',{type:'keyUp',key:'Escape',code:'Escape',windowsVirtualKeyCode:27});
  await wait(()=>browser.evaluate(`document.activeElement?.classList.contains('runtime-node')`),'node focus return');
  graphFailure=true; await clickText('刷新');
  await wait(()=>visible('.ui-status[data-tone="danger"]'),'runtime refresh failure');
  assert(await visible('.canvas-wrap'));
  await click('.ui-status[data-tone="danger"] .ui-help-trigger'); await wait(()=>visible('.ui-detail-dialog'),'long failure');
  const failureDialog='[role="dialog"][aria-label="刷新失败，显示上次快照"]';
  await pause(350);
  assert.match(await browser.evaluate(`document.querySelector(${q(failureDialog)}).textContent`),/UI_RESPONSE_FIXTURE/);
  assert(await browser.evaluate(`(()=>{const e=document.querySelector(${q(failureDialog+' .el-dialog')});const r=e.getBoundingClientRect();return r.x>=0&&r.y>=0&&r.right<=innerWidth&&r.bottom<=innerHeight+1})()`));
  await browser.screenshot(path.join(evidence,'runtime-long-error-dark.png'));
  await click(failureDialog+' .el-dialog__headerbtn');
  await wait(async()=>!await visible('.ui-detail-dialog'),'failure details closed');
  graphFailure=false; await clickText('重试');
  await wait(()=>browser.evaluate(`!document.querySelector('.ui-status[data-tone="danger"]')`),'runtime recovered');
  check('runtime node Enter/Escape/focus, auxiliary layout and failed-refresh snapshot/retry');
  assert.equal(contrastChecks.length,24);
  check('light theme rendered text, tags, enabled actions and placeholders reach 4.5; input boundaries reach 3; hover stays readable');
  assert.deepEqual(failures,[]); assert.deepEqual(browser.errors,[]);
  await writeFile(path.join(evidence,'acceptance.json'),JSON.stringify({status:'passed',checks,screenshots,contrastChecks,selected:checks.length,executed:checks.length,passed:checks.length,failed:0,skipped:0,responseFixtures:['scheduler task list/runtime graph/operators list','channel list loading/failure/config and Kafka pagination'],realBackend:['config publish/resolve/history/conflict/count','Kafka connection save/read/count and channel add/delete','channels/catalog/semantics']},null,2));
} catch(error) {
  await browser.screenshot(path.join(evidence,'failed.png'));
  await writeFile(path.join(evidence,'failed-dom.txt'),await browser.evaluate('document.body.innerText'));
  await writeFile(path.join(evidence,'failed-controls.json'),JSON.stringify({click:browser.lastClick,state:await browser.evaluate(`[...document.querySelectorAll('.el-dialog')].map(e=>({title:e.querySelector('.el-dialog__title')?.textContent,rect:e.getBoundingClientRect().toJSON(),fields:[...e.querySelectorAll('input,textarea')].map(x=>({value:x.value,disabled:x.disabled})),overlay:e.closest('.el-overlay')?.outerHTML.slice(0,250)}))`)},null,2));
  throw error;
} finally { browser.close(); }
