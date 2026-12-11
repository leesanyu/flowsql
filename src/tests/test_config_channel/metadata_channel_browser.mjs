import assert from 'node:assert/strict'
import { mkdir, readFile, writeFile } from 'node:fs/promises'
import { json, parseJson, blankDocument, semanticKeys } from '../../frontend/src/utils/dataSemantics.js'
import { downloads } from './semantics_browser_download.mjs'
import { openBrowser } from '../test_visualization/browser_support.mjs'
const [base, evidence, retryCsv] = process.argv.slice(2)
const sourceDiffEvidence = `${evidence}/source-diff-dialog`
await mkdir(sourceDiffEvidence, { recursive: true })
const dataframeLoadEvidence = `${evidence}/dataframe-pending`
await mkdir(dataframeLoadEvidence, { recursive: true })
const b = await openBrowser(base), { evaluate: ev, wait, send, pause } = b
const download = downloads(b, evidence)
const body = () => ev('document.body.innerText')
const text = async value => {
  let opened = false
  await wait(async () => {
    if ((await body()).includes(value)) return true
    if (!opened) opened = await ev(`(()=>{const e=[...document.querySelectorAll('.ui-status .ui-help-trigger')].find(e=>e.textContent.trim()==='详情'&&e.getBoundingClientRect().width>0);if(!e)return false;e.click();return true})()`)
    return false
  }, value)
  if (opened) { await ev(`[...document.querySelectorAll('.ui-detail-dialog .el-dialog__headerbtn')].reverse().find(e=>e.getBoundingClientRect().width>0)?.click()`); await wait(()=>ev(`[...document.querySelectorAll('.ui-detail-dialog')].every(e=>e.getBoundingClientRect().width===0)`),'error detail closed') }
}
const ready = () => wait(()=>ev('!!document.querySelector("[aria-label=对象说明]:enabled")'),'editable description')
await send('Page.addScriptToEvaluateOnNewDocument', { source: `window.__requests=[];const f=window.fetch;window.fetch=function(u,o){window.__requests.push({url:String(u),body:o?.body});return f.apply(this,arguments)};const x=XMLHttpRequest.prototype.open;XMLHttpRequest.prototype.open=function(m,u){this.__url=u;return x.apply(this,arguments)};const s=XMLHttpRequest.prototype.send;XMLHttpRequest.prototype.send=function(body){window.__requests.push({url:this.__url,body});if(String(this.__url).endsWith('/dataframe/preview')&&window.__dataframePreview)return window.__dataframePreview(payload=>s.call(this,payload),body);return s.apply(this,arguments)}` })
const find = (label, scope='document') => `[...${scope}.querySelectorAll('button,[role=menuitem],[role=tab],.el-pager li,.channel-type-item,.browser-table-item')].find(e=>(e.textContent.trim()===${JSON.stringify(label)} || e.textContent.trim()===${JSON.stringify(({确定:'OK',取消:'Cancel'})[label] || label)} || (e.classList.contains('channel-type-item') && e.textContent.trim().startsWith(${JSON.stringify(label)}))) && e.getBoundingClientRect().width>0)`
async function mouse(expression) {
  const p = await ev(`(()=>{const e=${expression};if(!e||e.disabled)throw Error('unavailable mouse target');e.scrollIntoView({block:'center',inline:'nearest'});return true})()`)
  assert.ok(p); await pause(160)
  let r
  await wait(async () => {
    r = await ev(`(()=>{const e=${expression};if(!e)return null;const r=e.getBoundingClientRect(),x=r.x+r.width/2,y=r.y+r.height/2,h=document.elementFromPoint(x,y);return {x,y,w:r.width,h:r.height,hit:e===h||e.contains(h),visible:x>0&&x<innerWidth&&y>0&&y<innerHeight}})()`)
    return r && r.w > 0 && r.h > 0 && r.hit && r.visible
  }, 'visible mouse target after layout update')
  assert.ok(r.hit && r.visible, JSON.stringify(r))
  await send('Input.dispatchMouseEvent',{type:'mouseMoved',x:r.x,y:r.y})
  await send('Input.dispatchMouseEvent',{type:'mousePressed',x:r.x,y:r.y,button:'left',clickCount:1})
  await send('Input.dispatchMouseEvent',{type:'mouseReleased',x:r.x,y:r.y,button:'left',clickCount:1})
  await pause(220)
}
const click = async (label,scope='document') => {if(label==='详情'&&!await ev(`!!(${find(label,scope)})`))await mouse(find('更多',scope));await wait(()=>ev(`!!(${find(label,scope)})`),label);await mouse(find(label,scope))}
const set = async (label,value) => ev(`(()=>{const e=document.querySelector(${JSON.stringify('[aria-label="'+label+'"]')});if(!e||e.disabled)throw Error('missing input '+${JSON.stringify(label)});e.value=${JSON.stringify(value)};e.dispatchEvent(new Event('input',{bubbles:true}));e.dispatchEvent(new Event('change',{bubbles:true}))})()`)
const api = async (path,payload,status=200) => {const r=await fetch(base+'/api/'+path,{method:'POST',headers:{'Content-Type':'application/json'},body:json(payload)});const d=parseJson(await r.text());assert.equal(r.status,status,json(d));return d.data||d}
async function seedCompleteDictionary(locator, before, edits, name, entity = {}) {
  const document = structuredClone(before.description.document)
  for (const field of document.fields) Object.assign(field, edits[field.name] || {})
  Object.assign(document.entity, entity)
  const saved = await api('semantics/v1/save', { kind: 'dictionary', name, expected_current_revision: 0, document })
  const observed = await api('semantics/v1/channels/describe', { locator })
  const reference = before.basis.binding_ref?.match(/^binding\.(.+)@(\d+)$/)
  const field_map = Object.fromEntries(document.fields.map(field => [field.field_id, field.name]))
  await api('semantics/v1/channels/apply', {
    locator, name: reference?.[1] || name, expected_current_revision: reference ? Number(reference[2]) : 0,
    dictionary_ref: saved.exact_reference, field_map,
    source_basis: Object.fromEntries(['object_key', 'source_revision', 'schema_fingerprint'].map(key => [key, observed.source_snapshot[key]])), confirmations: before.checks.required_confirmations
  })
}
const counts = () => ev(`(()=>{const a=window.__requests;return {describe:a.filter(x=>x.url.endsWith('/semantics/v1/describe')).length,rows:a.filter(x=>x.url.includes('/dataframe/preview')||x.url.includes('/database/preview')).length,consume:a.filter(x=>['consume','batch/execute','stream/execute'].some(p=>x.url.includes(p))).length}})()`)
async function navigate() { await send('Page.navigate',{url:base+'/channels'});await text('DataFrame 通道');await pause(400) }
async function layout() {
  const r=await ev(`(()=>{const t=[...document.querySelectorAll('.channel-main .el-table')].find(e=>e.getBoundingClientRect().width>0);if(!t)return null;const h=[...t.querySelectorAll('.el-table__header-wrapper th')],row=t.querySelector('.el-table__body-wrapper tr');if(!row)return null;const d=[...row.children];return {overflow:document.documentElement.scrollWidth>innerWidth+1,aligned:h.length===d.length&&h.every((e,i)=>Math.abs(e.getBoundingClientRect().width-d[i].getBoundingClientRect().width)<2),buttons:[...row.querySelectorAll('button')].map(e=>{const r=e.getBoundingClientRect();return {x:r.x,y:r.y,w:r.width,h:r.height,disabled:e.disabled}})}})()`)
  assert.ok(r && r.aligned && !r.overflow,JSON.stringify(r))
  const actions=r.buttons.filter(x=>x.w>0)
  for(let i=0;i<actions.length;i++)for(let j=i+1;j<actions.length;j++){const a=actions[i],c=actions[j];assert.ok(a.x+a.w<=c.x+1||c.x+c.w<=a.x+1||a.y+a.h<=c.y+1||c.y+c.h<=a.y+1,JSON.stringify({a,c}))}
  return r
}
const closeDialog=()=>mouse(`[...document.querySelectorAll('.el-dialog__headerbtn')].reverse().find(e=>e.getBoundingClientRect().width>0)`)
const closeAux = async () => {
  if (!await ev('[...document.querySelectorAll(".ui-detail-dialog")].some(e=>e.getBoundingClientRect().width>0)')) return
  await mouse('[...document.querySelectorAll(".ui-detail-dialog .el-dialog__headerbtn")].reverse().find(e=>e.getBoundingClientRect().width>0)')
  await wait(()=>ev('[...document.querySelectorAll(".ui-detail-dialog")].every(e=>e.getBoundingClientRect().width===0)'), 'auxiliary closed')
}
const closeDrawer=()=>mouse(`[...document.querySelectorAll('.el-drawer__close-btn')].find(e=>e.getBoundingClientRect().width>0)`)
async function relationList(count) {
  assert.deepEqual(await ev(`(()=>{const p=document.querySelector('.relation-modal-content');return {count:p.querySelectorAll('.relation').length,form:!!p.querySelector('.relation-form'),enabled:[...p.querySelectorAll('.relations button')].every(e=>!e.disabled)}})()`),{count,form:false,enabled:true},'已有字段关联应先展示可管理的列表')
}
const descriptionActions = "document.querySelector('[data-testid=channel-description] .heading-actions')"
const saveDescription = () => click('保存',descriptionActions)
const toggleFields = () => mouse("document.querySelector('[data-testid=channel-description] .field-header-actions button')")
async function collapseFields(width,theme) {
  const read = () => ev(`(()=>{const p=document.querySelector('[data-testid=channel-description]'),buttons=[...p.querySelectorAll('.heading-actions button')];return {draft:[...p.querySelectorAll('.fields input,.fields textarea,.fields select')].map(e=>[e.getAttribute('aria-label'),e.value]),filter:p.querySelector('[aria-label=搜索字段名]').value,visibleRows:[...p.querySelectorAll('.fields tbody tr')].filter(e=>e.getClientRects().length).length,searchVisible:!!p.querySelector('.field-toolbar').getClientRects().length,expanded:p.querySelector('.field-header-actions button').getAttribute('aria-expanded'),bottom:p.querySelector('[data-testid=description-technical]').getBoundingClientRect().top-p.getBoundingClientRect().top,actions:buttons.map(e=>({label:e.textContent,disabled:e.disabled,center:e.getBoundingClientRect().y+e.getBoundingClientRect().height/2})),saveCount:[...p.querySelectorAll('button')].filter(e=>e.textContent==='保存').length}})()`)
  const before=await read(), requests=await counts()
  assert.deepEqual(before.actions.map(e=>e.label),['下载 JSON','保存','刷新']);assert.equal(before.saveCount,1)
  assert.ok(before.actions.every(e=>!e.disabled));assert.ok(Math.abs(before.actions[0].center-before.actions[1].center)<1)
  assert.ok(before.visibleRows>0);assert.equal(before.expanded,'true')
  await toggleFields()
  const collapsed=await read()
  assert.equal(collapsed.visibleRows,0);assert.equal(collapsed.searchVisible,false);assert.equal(collapsed.expanded,'false')
  assert.ok(collapsed.bottom<before.bottom-100,'收起字段表应使底部内容上移')
  assert.deepEqual(collapsed.draft,before.draft);assert.equal(collapsed.filter,before.filter);assert.deepEqual(await counts(),requests)
  await writeFile(`${evidence}/description-collapsed-${width}-${theme}.png`,Buffer.from((await send('Page.captureScreenshot',{format:'png'})).data,'base64'))
  if(width===1280&&theme==='light'){
    const described=(await counts()).describe
    await saveDescription();await wait(async()=>(await counts()).describe>described,'save while fields collapsed');await ready()
    assert.equal((await read()).expanded,'false','保存后仍保持字段表收起')
  }
  await toggleFields()
  const expanded=await read()
  assert.equal(expanded.visibleRows,before.visibleRows);assert.equal(expanded.searchVisible,true);assert.equal(expanded.expanded,'true')
  assert.deepEqual(expanded.draft,before.draft);assert.equal(expanded.filter,before.filter)
}
async function saveMeaning(field,meaning){
  await closeAux()
  await set(field+' 字段说明',meaning)
  await saveDescription();await text('说明已保存');await wait(()=>ev('!!document.querySelector("[data-testid=channel-description] fieldset:not(:disabled)")'),'save and reread complete')
}
const descriptionWrites = () => ev("window.__requests.filter(x=>/semantics\\/v1\\/(save|channels\\/save-description)$/.test(x.url)).length")
async function sourceDifference(expected,screenshot){
  await text('来源结构已变化')
  const message=await ev('document.querySelector(".el-message-box").innerText')
  for(const value of expected)assert.ok(message.includes(value),message)
  assert.equal(await ev('!!document.querySelector(".el-message-box input[type=checkbox], [data-testid=channel-description] input[type=checkbox]")'),false)
  assert.ok(!message.includes('identity'),message)
  await pause(350)
  await writeFile(`${sourceDiffEvidence}/${screenshot}.png`,Buffer.from((await send('Page.captureScreenshot',{format:'png'})).data,'base64'))
  await click('知道了',"document.querySelector('.el-message-box')")
  await ready()
}
try {
  for(const [width,height] of [[1280,800],[1440,900],[1920,1080]]) {
    await send('Emulation.setDeviceMetricsOverride',{width,height,deviceScaleFactor:1,mobile:false})
    await navigate(); assert.deepEqual(await counts(),{describe:0,rows:0,consume:0});await layout()
    await writeFile(`${evidence}/dataframe-${width}.png`,Buffer.from((await send('Page.captureScreenshot',{format:'png'})).data,'base64'))
    const entryCounts=await counts()
    if(width===1280)await ev('window.__dataframePreview=(send,body)=>{window.__resumeDataframePreview=()=>send(body)}')
    await mouse(`[...document.querySelectorAll('.object-name')].find(e=>e.textContent.trim()==='sample')`)
    await text('数据说明')
    if(width===1280) {
      await text('正在加载 DataFrame')
      await wait(()=>ev('!!window.__resumeDataframePreview'),'dictionary triggers first DataFrame load')
      assert.equal((await counts()).rows,entryCounts.rows+1)
      assert.equal(await ev('!!document.querySelector("[aria-label=对象说明]")'),false)
      assert.equal(await ev('[...document.querySelectorAll("[data-testid=channel-description] .heading-actions button")].every(button=>button.disabled)'),true,'加载中禁止重复请求与保存')
      assert.deepEqual(await ev('JSON.parse(window.__requests.find(request=>request.url.endsWith("/dataframe/preview")).body)'),{category:'dataframe',name:'sample',page:1,page_size:1})
      assert.equal(await descriptionWrites(),0)
      await writeFile(`${dataframeLoadEvidence}/loading.png`,Buffer.from((await send('Page.captureScreenshot',{format:'png'})).data,'base64'))
      await ev('window.__resumeDataframePreview();delete window.__dataframePreview;delete window.__resumeDataframePreview')
    }
    await ready()
    assert.equal((await counts()).rows,entryCounts.rows+(width===1280?1:0));assert.equal((await counts()).consume,0)
    if(width===1280){
      assert.equal(await descriptionWrites(),0,'读取说明不保存说明')
      await writeFile(`${dataframeLoadEvidence}/ready.png`,Buffer.from((await send('Page.captureScreenshot',{format:'png'})).data,'base64'))
      const loaded=await counts()
      assert.equal(loaded.describe,entryCounts.describe+2,'首次加载前后各读取一次当前字典')
      assert.equal(await ev('!!document.querySelector(".el-drawer")?.getBoundingClientRect().width'),false,'字典加载不打开预览抽屉')
      await click('刷新',descriptionActions);await ready()
      assert.equal((await counts()).rows,loaded.rows,'已加载实例刷新不重复预览')
      await closeDialog()
      await mouse(`[...document.querySelectorAll('.object-name')].find(e=>e.textContent.trim()==='sample')`);await ready()
      assert.equal((await counts()).rows,loaded.rows,'已加载实例重新进入不重复预览')
      await saveMeaning('value','CSV object meaning')
      const panel=await ev('document.querySelector("[data-testid=channel-description]").innerText')
      for(const removed of ['时间、关联与使用限制','枚举、时间、聚合及其他说明','结构：known','unbound','筛选字段'])assert.ok(!panel.includes(removed),removed)
      assert.equal(await ev('!!document.querySelector("[aria-label=\\"value NULL 含义\\"]")'),false)
      assert.equal(await ev('document.querySelector("[aria-label=搜索字段名]").placeholder'),'搜索字段名…')
      assert.deepEqual(await ev('[...document.querySelectorAll("[data-testid=channel-description] .fields thead th")].map(e=>(e.querySelector("span")||e).textContent.trim())'),['字段 / 类型','单位','时间','关联'])
      assert.deepEqual(await ev(`(()=>{const row=document.querySelector('[data-description-field="value"]'),details=row?.nextElementSibling,description=details?.nextElementSibling;return {mainCells:row?.children.length,detailCells:details?.children.length,descriptionCells:description?.children.length,colspan:description?.firstElementChild?.getAttribute('colspan'),placeholder:description?.querySelector('textarea')?.placeholder}})()`),{mainCells:4,detailCells:4,descriptionCells:1,colspan:'4',placeholder:'字段说明'})
      assert.deepEqual(await ev('[...document.querySelector("[aria-label=\\"id 时间类型\\"]").options].map(e=>e.textContent)'),['非时间','unix时间戳','时长'])
      await set('value 字段说明','search draft')
      await set('搜索字段名','value')
      assert.deepEqual(await ev('[...document.querySelectorAll("[data-description-field]")].map(e=>e.dataset.descriptionField)'),['value','value_extra'])
      await set('搜索字段名','id');await set('id 字段说明','id draft');await toggleFields();await toggleFields()
      assert.equal(await ev('document.querySelector("[aria-label=搜索字段名]").value'),'id');await set('搜索字段名','')
      assert.equal(await ev('document.querySelector("[aria-label=\\"value 字段说明\\"]").value'),'search draft')
      await click('技术详情（最近读取结果）')
      assert.ok(!(await ev('document.querySelector("[data-testid=description-json]").textContent')).includes('search draft'));await closeAux()
      await saveMeaning('value','CSV object meaning')
      const locator={kind:'dataframe',name:'sample'}, before=await api('semantics/v1/describe',{target:{kind:'channel',locator}})
      const declaration = (value, origin = 'imported') => ({ state:'declared', value, origin })
      const standard = blankDocument('standard');standard.title='Reading fixture standard'
      const standardRef=(await api('semantics/v1/save',{kind:'standard',name:'fixture.reading',expected_current_revision:0,document:standard})).exact_reference
      const ids=Object.fromEntries(before.description.document.fields.map(f=>[f.name,f.field_id]))
      await seedCompleteDictionary(locator,before,{value:{
        title:'完整字段标题与长名称说明'.repeat(6), role:declaration('measure'),measure_kind:declaration('cumulative'),
        unit:{state:'not_applicable',origin:'producer',value:null}, null_meaning:declaration('not measured'),
        validity:declaration({mode:'descriptive',description:'positive values only',field_ids:[ids.id]},'manual'),
        aggregation:declaration([{operation:'sum',condition:{mode:'descriptive',description:'only within one identity',field_ids:[ids.id]}}]),
        value_domain:declaration({kind:'range',min:-9223372036854775808n,max:18446744073709551615n,min_inclusive:true,max_inclusive:true}),
        standard_refs:declaration([standardRef]),
        time_semantics:declaration({kind:'duration',unit:declaration({code:'ns',label:'纳秒'}),description:declaration('完整复杂时间含义')})
      }},'fixture.channel.advanced',{
        row_semantics:declaration('cumulative'),identity_fields:declaration([ids.id]),revision_field:declaration(ids.value_extra),
        time_fields:declaration([ids.id]),limitations:declaration(['限定同一身份及窗口阅读'.repeat(15)])
      })
      await click('刷新',descriptionActions);await text('not measured');await text('positive values only')
      assert.equal(await ev(`document.querySelector('[aria-label="value 字段说明"]').value`),'CSV object meaning')
      await mouse(`document.querySelector('[data-testid=object-semantics] > button')`)
      for(const [key,value] of [['identity_fields','id'],['revision_field','value_extra'],['time_fields','id'],['limitations','限定同一身份及窗口阅读']])
        assert.ok((await ev('document.querySelector('+JSON.stringify('[data-entity-semantic="'+key+'"]')+').innerText')).includes(value))
      await closeAux();await mouse(`document.querySelector('[data-field-semantics="value"] > button')`)
      assert.equal(await ev(`document.querySelectorAll('[data-field-semantics-content="value"] [data-field-semantic]').length`),semanticKeys.field.length)
      for(const [key,value] of [['role','measure'],['measure_kind','cumulative'],['standard_refs',standardRef],['unit','不适用'],['time_semantics','完整复杂时间含义'],['value_domain','18446744073709551615']])
        assert.ok((await ev('document.querySelector('+JSON.stringify('[data-field-semantics-content="value"] [data-field-semantic="'+key+'"]')+').innerText')).includes(value),key)
      await closeAux();await mouse(`document.querySelector('[data-field-semantics="id"] > button')`)
      assert.ok((await ev(`document.querySelector('[data-field-semantics-content="id"] [data-field-semantic="role"]').textContent`)).includes('未知'));await closeAux()
      const precise=await api('semantics/v1/describe',{target:{kind:'channel',locator}})
      const longDraft='未保存的很长说明，用于验证随内容增高且不会混入下载。'.repeat(30)
      await set('value 字段说明',longDraft)
      for(const [w,h] of [[1440,1000],[1024,768],[390,844]]) {
        await send('Emulation.setDeviceMetricsOverride',{width:w,height:h,deviceScaleFactor:1,mobile:false});await pause(200)
        const r=await ev(`(()=>{const p=document.querySelector('[data-testid=channel-description]'),d=p.closest('.el-dialog').getBoundingClientRect(),t=p.querySelector('.fields'),header=[...t.querySelector('thead tr').children],row=[...t.querySelector('tbody tr').children],editor=p.querySelector('[aria-label="value 字段说明"]');return {overflow:document.documentElement.scrollWidth>innerWidth+1,dialog:d.left>=0&&d.right<=innerWidth,aligned:header.every((x,i)=>Math.abs(x.getBoundingClientRect().width-row[i].getBoundingClientRect().width)<2),grown:editor.clientHeight>=editor.scrollHeight-1}})()`)
        assert.ok(!r.overflow&&r.dialog&&r.aligned&&r.grown,JSON.stringify({w,...r}))
        await mouse(`document.querySelector('[data-testid=object-semantics] > button')`);await closeAux()
        await writeFile(`${evidence}/complete-semantics-${w}.png`,Buffer.from((await send('Page.captureScreenshot',{format:'png'})).data,'base64'))
      }
      await send('Emulation.setDeviceMetricsOverride',{width:1280,height:800,deviceScaleFactor:1,mobile:false})
      const exported=await download(()=>click('下载 JSON',descriptionActions))
      assert.equal(exported.value.source_reference,precise.basis.dictionary_ref)
      assert.deepEqual(exported.value.document,precise.description.document)
      assert.ok(exported.content.includes('18446744073709551615')&&exported.content.includes('-9223372036854775808'))
      assert.ok(!exported.content.includes(longDraft),'download excludes current drafts')
      await ev('navigator.clipboard.writeText=async value=>{window.__copied=value}')
      await click('技术详情（最近读取结果）');await click('复制 JSON');assert.deepEqual(parseJson(await ev('window.__copied')).description.document,precise.description.document)
      assert.equal(await ev(`document.querySelector('[aria-label="value 字段说明"]').value`),longDraft,'download/copy preserve draft')
      await set('value 字段说明','CSV object meaning')
      const beforeSave=precise.description.document
      await saveMeaning('value','CSV object meaning')
      const afterSave=(await api('semantics/v1/describe',{target:{kind:'channel',locator}})).description.document
      assert.deepEqual(afterSave,beforeSave,'ordinary save preserves every declared field and object semantic')
      assert.deepEqual((await api('semantics/v1/resolve',{exact_reference:precise.basis.dictionary_ref})).document,beforeSave,'historical dictionary is unchanged')
      const current=await api('semantics/v1/describe',{target:{kind:'channel',locator}})
      await ev(`sessionStorage.setItem('flowsql.channel-description.'+JSON.stringify(${JSON.stringify(locator)}),JSON.stringify({basis:${JSON.stringify(current.basis)},editor_changes:{fields:{value:{definition:'restored draft'}}}}))`)
      await closeDialog();await mouse(`[...document.querySelectorAll('.object-name')].find(e=>e.textContent.trim()==='sample')`)
      await ready();assert.equal(await ev(`document.querySelector('[aria-label="value 字段说明"]').value`),'restored draft');await saveDescription();await text('说明已保存');await ready()
      assert.equal(await ev('document.querySelector("[aria-label=\\"value 字段说明\\"]").value'),'restored draft')
      await ev(`(()=>{const f=window.fetch;let once=true;window.fetch=function(u,o){if(once&&String(u).endsWith('/channels/save-description')){once=false;return Promise.resolve(new Response(JSON.stringify({data:{status:'definition_saved_not_applied',dictionary_ref:'dictionary.fixture@1',error:{code:'SOURCE_UNAVAILABLE',message:'fixture apply failure'}}}),{status:200}))}return f.apply(this,arguments)}})()`)
      await set('value 字段说明','partial draft');await saveDescription();await text('尚未应用')
      await closeDialog();await mouse(`[...document.querySelectorAll('.object-name')].find(e=>e.textContent.trim()==='sample')`);await ready()
      assert.equal(await ev('document.querySelector("[aria-label=\\"value 字段说明\\"]").value'),'partial draft')
      await saveMeaning('value','CSV object meaning')

      await set('id 时间类型','unix_timestamp');await set('id 时间单位','ms')
      await set('value 时间类型','duration');await set('value 时间单位','us')
      await saveMeaning('value','CSV object meaning')
      const timed=await api('semantics/v1/describe',{target:{kind:'channel',locator}})
      assert.equal(timed.description.document.fields.find(f=>f.name==='id').time_semantics.value.epoch.value,'1970-01-01T00:00:00Z')
      assert.equal(timed.description.document.fields.find(f=>f.name==='value').time_semantics.value.kind,'duration')
      assert.equal(timed.description.document.fields.find(f=>f.name==='value').unit.value.code,'us')
      const relationBefore=await counts()
      await mouse(`document.querySelector('[aria-label="id 关联"]')`);await text('新增关联');assert.equal(await ev('!!document.querySelector("[role=dialog][aria-label=新增关联]")'),true)
      assert.equal(await ev('!!document.querySelector(".relation-modal-content .relation-form")'),true,'没有关联时直接新增')
      assert.equal((await counts()).describe,relationBefore.describe)
      const chooseTarget=async name=>{const index=await ev(`[...document.querySelector('[aria-label="关联目标对象"]').options].find(e=>e.textContent===${JSON.stringify(name)}).value`);await set('关联目标对象',index)}
      await chooseTarget('disposable');await text('请先从目标对象入口加载结构');assert.equal((await api('semantics/v1/describe',{target:{kind:'channel',locator:{kind:'dataframe',name:'disposable'}}})).basis.dictionary_ref,null)
      await chooseTarget('sample');await wait(()=>ev('!!document.querySelector("[aria-label=\\"关联目标字段 1\\"] option:nth-child(2)")'),'target fields')
      const idTarget=await ev('document.querySelector("[aria-label=\\"关联目标字段 1\\"] option:nth-child(2)").value')
      const valueTarget=await ev('document.querySelector("[aria-label=\\"关联目标字段 1\\"] option:nth-child(3)").value')
      await set('关联目标字段 1',idTarget);await click('保留关联草稿')
      await click('新增关联');await chooseTarget('sample');await wait(()=>ev('!!document.querySelector("[aria-label=\\"关联目标字段 1\\"] option:nth-child(2)")'),'composite target fields')
      await set('关联目标字段 1',idTarget);await click('增加字段配对');await set('关联源字段 2','value');await set('关联目标字段 2',idTarget)
      await click('保留关联草稿');await text('不得重复')
      const relationDraftBefore=await ev('Object.fromEntries(Object.entries(sessionStorage).filter(([k])=>k.includes("channel-description")))')
      await writeFile(evidence+'/relation-draft-before.json',JSON.stringify(relationDraftBefore,null,2))
      assert.equal(JSON.parse(Object.entries(relationDraftBefore).find(([k])=>k.endsWith('.relation.id'))[1]).draft.baseRelations.length,1)
      await click('关闭关联');await closeDialog();await mouse(`[...document.querySelectorAll('.object-name')].find(e=>e.textContent.trim()==='sample')`);await ready();await mouse(`document.querySelector('[aria-label="id 关联"]')`)
      await wait(()=>ev(`document.querySelector('[aria-label="关联目标字段 2"]')?.value===${JSON.stringify(idTarget)}`),'incomplete relation draft restored')
      await writeFile(evidence+'/relation-draft-restored.json',JSON.stringify(await ev('Object.fromEntries(Object.entries(sessionStorage).filter(([k])=>k.includes("channel-description")))'),null,2))
      await set('关联目标字段 2',valueTarget);await click('保留关联草稿');await click('关闭关联')
      await writeFile(evidence+'/relation-applied.json',JSON.stringify(await ev('Object.fromEntries(Object.entries(sessionStorage).filter(([k])=>k.includes("channel-description")))'),null,2))
      await saveMeaning('value','CSV object meaning')
      const linked=await api('semantics/v1/describe',{target:{kind:'channel',locator}}), relationships=linked.description.document.entity.relations.value
      assert.equal(relationships.length,2);assert.equal(Object.keys(relationships[1].field_map).length,2)
      await mouse(`document.querySelector('[data-testid=object-semantics] > button')`)
      assert.equal(await ev('document.querySelectorAll("[data-joint-relation]").length'),2);await closeAux()
      for(const name of ['id','value'])assert.ok(await ev(`document.querySelector(${JSON.stringify('[data-description-field="'+name+'"]')}).nextElementSibling.querySelector('a[href="#object-relation-1"]') !== null`))
      await mouse(`document.querySelector('[data-description-field="value"]').nextElementSibling.querySelector('a[href="#object-relation-1"]')`)
      assert.equal(await ev(`document.querySelector('[data-testid=object-semantics] > button').getAttribute('aria-expanded')`),'true')
      await closeAux()
      const targetRevision=relationships[0].dictionary_ref
      await set('搜索字段名','value');await set('搜索字段名','');await saveMeaning('value','CSV object meaning')
      assert.equal((await api('semantics/v1/describe',{target:{kind:'channel',locator}})).description.document.entity.relations.value[0].dictionary_ref,targetRevision)
      await ev(`(()=>{const f=window.fetch;let once=true;window.fetch=function(u,o){if(once&&String(u).endsWith('/semantics/v1/resolve')){once=false;return Promise.resolve(new Response(JSON.stringify({error:{code:'NOT_FOUND',message:'fixture unavailable',field_path:''}}),{status:404}))}return f.apply(this,arguments)}})()`)
      await closeDialog();await mouse(`[...document.querySelectorAll('.object-name')].find(e=>e.textContent.trim()==='sample')`);await ready();await mouse(`document.querySelector('[data-testid=object-semantics] > button')`);await text('目标暂不可读，原关系已保留')
      await saveMeaning('value','CSV object meaning')
      assert.deepEqual((await api('semantics/v1/describe',{target:{kind:'channel',locator}})).description.document.entity.relations.value,relationships)
      const listRequests=await ev('window.__requests.length')
      await mouse(`document.querySelector('[aria-label="id 关联"]')`);await relationList(2)
      assert.equal(await ev('window.__requests.length'),listRequests,'打开已有关系列表不读取目标目录')
      assert.equal(await ev(`Object.keys(sessionStorage).some(k=>k.endsWith('.relation.id'))`),false,'打开列表不创建新增草稿')
      await writeFile(evidence+'/existing-relation-list.png',Buffer.from((await send('Page.captureScreenshot',{format:'png'})).data,'base64'))
      await click('关闭关联');await mouse(`document.querySelector('[aria-label="id 关联"]')`);await relationList(2)
      await click('新增关联');assert.equal(await ev('!!document.querySelector(".relation-modal-content .relation-form")'),true)
      await click('取消关联编辑');await relationList(2)
      await click('编辑关联 2');await wait(()=>ev('!!document.querySelector("[aria-label=\\"关联目标字段 2\\"]:enabled")'),'edit composite relation')
      await click('取消关联编辑');await relationList(2)
      await click('删除关联 1');await relationList(1);await click('关闭关联');await saveMeaning('value','CSV object meaning')
      assert.equal((await api('semantics/v1/describe',{target:{kind:'channel',locator}})).description.document.entity.relations.value.length,1)
      await mouse(`document.querySelector('[aria-label="value_extra 关联"]')`)
      assert.equal(await ev('document.querySelector("[aria-label=\\"关联源字段 1\\"]")?.value'),'value_extra','其他字段已有关联不影响本字段首次新增')
      await click('取消关联编辑');await click('关闭关联')
      const lookupLocator={kind:'database_table',type:'sqlite',name:'sample',table:'populated'}, lookup=await api('semantics/v1/describe',{target:{kind:'channel',locator:lookupLocator}})
      assert.equal(lookup.basis.dictionary_ref,null)
      await mouse(`document.querySelector('[aria-label="id 关联"]')`);await relationList(1);await click('新增关联');await set('关联目标类型','database_table')
      await wait(()=>ev(`[...document.querySelector('[aria-label="关联目标对象"]').options].some(e=>e.textContent==='sqlite.sample')`),'database catalog')
      await chooseTarget('sqlite.sample');await wait(()=>ev(`[...document.querySelector('[aria-label="关联目标表"]').options].some(e=>e.value==='populated')`),'table catalog')
      await set('关联目标表','populated');await wait(()=>ev('!!document.querySelector("[aria-label=\\"关联目标字段 1\\"] option:nth-child(2)")'),'database target fields')
      assert.ok((await api('semantics/v1/describe',{target:{kind:'channel',locator:lookupLocator}})).basis.dictionary_ref)
      await set('关联目标字段 1',await ev('document.querySelector("[aria-label=\\"关联目标字段 1\\"] option:nth-child(2)").value'));await click('保留关联草稿');await click('关闭关联');await saveMeaning('value','CSV object meaning')
      assert.equal((await api('semantics/v1/describe',{target:{kind:'channel',locator}})).description.document.entity.relations.value.length,2)
      assert.equal((await counts()).rows,relationBefore.rows);assert.equal((await counts()).consume,0)
      // Read-only supplements remain separate from text; refreshing retained drafts does not rebase silently.
    }
    else await wait(()=>ev('document.querySelector("[aria-label=\\"value 字段说明\\"]")?.value==="CSV object meaning"'),'saved CSV meaning')
    assert.equal(await ev('!!document.querySelector("[aria-label=通道字典名称]")'),false)
    for(const theme of ['light','dark']){
      if(theme==='dark'){await closeDialog();await mouse(`document.querySelector('[title="切换主题"]')`);await mouse(`[...document.querySelectorAll('.object-name')].find(e=>e.textContent.trim()==='sample')`);await ready()}
      await mouse(`document.querySelector('[aria-label="搜索字段名"]')`)
      assert.ok(await ev('(()=>{const p=document.querySelector("[data-testid=channel-description]"),r=p.getBoundingClientRect();return p.scrollWidth<=r.width+1&&document.documentElement.scrollWidth<=innerWidth+1})()'))
      await writeFile(`${evidence}/description-${width}-${theme}.png`,Buffer.from((await send('Page.captureScreenshot',{format:'png'})).data,'base64'))
      await collapseFields(width,theme)
    }
    await closeDialog();await mouse(`document.querySelector('[title="切换主题"]')`);await layout()
    await click('预览',`[...document.querySelectorAll('.el-table__body tr')].find(r=>r.querySelector('.object-name')?.textContent.trim()==='sample')`);await wait(()=>ev('document.querySelector(".el-pagination__total")?.textContent.includes("45")'),'45 preview rows');assert.ok((await counts()).rows>entryCounts.rows)
    if(width===1280){await click('2');await text('21');assert.equal(await ev('document.querySelector(".browser-content .el-table__body tr td").textContent.trim()'),'21')}
    await closeDrawer();await click('数据库通道');await layout();await writeFile(`${evidence}/database-${width}.png`,Buffer.from((await send('Page.captureScreenshot',{format:'png'})).data,'base64'))
    const initial=await counts();await click('浏览');await text('empty_table');await click('empty_table');await text('数据说明');await ready()
    assert.equal((await counts()).rows,initial.rows)
    assert.equal(await ev('!!document.querySelector("[data-testid=channel-description] input[type=checkbox]")'),false,'无实际差异的数据库表不应显示 identity 等人工勾选项')
    assert.equal(await ev('!!document.querySelector(".el-message-box")'),false,'只有身份观察限制时不应弹出差异提示')
    if(width===1280)await saveMeaning('amount','SQLite empty table meaning')
    await click('表结构');await text('DECIMAL(21,7)');assert.equal((await counts()).rows,initial.rows)
    await click('数据预览');await pause(250);assert.equal((await counts()).rows,initial.rows+1)
    await click('populated');await text('数据说明');assert.equal((await counts()).rows,initial.rows+1)
    await ready()
    assert.equal(await ev(`document.querySelector('[aria-label="created_at 时间类型"]').value`),'datetime')
    assert.equal(await ev(`document.querySelector('[aria-label="created_at 时区"]').value`),'')

    await click('数据预览');await text('2.5');assert.equal((await counts()).rows,initial.rows+2)
    await closeDrawer();await click('Kafka 通道');await text('新建 Kafka 通道');await layout()
    const kafkaBefore=await counts();await click('更多');await click('详情');await text('数据说明');await ready()
    assert.equal((await counts()).rows,kafkaBefore.rows);assert.equal((await counts()).consume,0)
    if(width===1280){
      await saveMeaning('value','Kafka object meaning')
      const locator={kind:'kafka_source',name:'events'}
      const changeSource=async edit=>{
        const row=(await api('channels/kafka/channels/query',{name:'events'})).items[0]
        edit(row.payload_options.source.fields)
        await api('channels/kafka/channels/modify',{name:row.name,connection_name:row.connection_name,role:row.role,topic:row.topic,consumer_group:row.consumer_group,payload_kind:row.payload_kind,payload_options:row.payload_options,expected_revision:row.revision})
      }
      // Reopening discovers real type/addition differences before any save, with zero implicit writes.
      await closeDrawer()
      await changeSource(fields=>{fields.find(f=>f.name==='value').type='int64';fields.push({name:'new_metric',path:'/new_metric',type:'float64',nullable:true})})
      await mouse(`document.querySelector('[title="切换主题"]')`)
      const writes=await descriptionWrites(), described=(await counts()).describe
      await click('详情')
      await sourceDifference(['value','double','int64','new_metric'],'entry-difference')
      assert.ok((await counts()).describe>described,'进入页面应自动读取并核对当前来源')
      assert.equal(await descriptionWrites(),writes,'打开/查看差异提示不能隐式保存说明')
      assert.equal((await counts()).rows,kafkaBefore.rows);assert.equal((await counts()).consume,0)
      assert.equal(await ev('document.querySelector("[aria-label=\\"value 字段说明\\"]").value'),'Kafka object meaning')
      assert.equal(await ev('[...document.querySelectorAll("[data-testid=channel-description] button")].some(e=>e.textContent==="核对后使用当前版本继续编辑")'),false,'没有未保存编辑时应自动使用本次检测依据')
      await saveMeaning('value','Kafka object meaning')
      const adapted=await api('semantics/v1/describe',{target:{kind:'channel',locator}})
      assert.equal(adapted.description.document.fields.find(f=>f.name==='value').type.name,'int64')
      assert.ok(adapted.description.document.fields.some(f=>f.name==='new_metric'))
      assert.equal(await ev('!!document.querySelector(".el-message-box")'),false,'保存后差异消失，不应再次弹框')
      await closeDrawer();await mouse(`document.querySelector('[title="切换主题"]')`);await click('详情');await ready()
      assert.equal(await ev('!!document.querySelector(".el-message-box")'),false,'重新进入一致的来源不应弹框')
      // Source order changes still notify; the dictionary retaining stable field order must not repeat the notice.
      await closeDrawer();await changeSource(fields=>fields.reverse())
      const reorderWrites=await descriptionWrites()
      await click('详情');await sourceDifference(['字段顺序','new_metric','value'],'order-difference')
      assert.equal(await descriptionWrites(),reorderWrites)
      await saveMeaning('value','Kafka object meaning')
      assert.equal(await ev('!!document.querySelector(".el-message-box")'),false,'已记录的来源顺序不应被说明文档排列反复误报')
      const reordered=await api('semantics/v1/describe',{target:{kind:'channel',locator}})
      // A source change after entry still fails the stale save, refreshes the notice, and keeps the draft/basis.
      await set('value 字段说明','Kafka drift draft')
      const beforeDraft=await ev('Object.fromEntries(Object.entries(sessionStorage).filter(([k])=>k.includes("channel-description")&&!k.includes(".relation.")))')
      await changeSource(fields=>{fields.find(f=>f.name==='value').type='float64';fields.splice(fields.findIndex(f=>f.name==='new_metric'),1)})
      await saveDescription()
      await sourceDifference(['value','int64','double','new_metric','删除'],'save-difference')
      await text('SOURCE_CHANGED')
      assert.equal(await ev('document.querySelector("[aria-label=\\"value 字段说明\\"]").value'),'Kafka drift draft')
      assert.deepEqual(await ev('Object.fromEntries(Object.entries(sessionStorage).filter(([k])=>k.includes("channel-description")&&!k.includes(".relation.")))'),beforeDraft,'失败后不得自动重置原稿依据或清空草稿')
      assert.equal((await api('semantics/v1/describe',{target:{kind:'channel',locator}})).basis.dictionary_ref,reordered.basis.dictionary_ref,'失败保存及提示不得发布新版本')
      await ev('window.confirm=()=>true');await click('核对后使用当前版本继续编辑')
      await saveMeaning('value','Kafka object meaning')
      const restored=await api('semantics/v1/describe',{target:{kind:'channel',locator}})
      assert.equal(restored.description.document.fields.find(f=>f.name==='value').type.name,'double')
      assert.ok(!restored.description.document.fields.some(f=>f.name==='new_metric'))
    }
    await closeDrawer();await click('连接配置');await layout();await click('更多');await click('详情');await text('unsupported');await closeDrawer()
    await mouse(`document.querySelector('[title="切换主题"]')`);await layout()
    await writeFile(`${evidence}/channels-${width}.png`,Buffer.from((await send('Page.captureScreenshot',{format:'png'})).data,'base64'))
    await mouse(`document.querySelector('[title="切换主题"]')`)
    // Route round trip and a browser zoom preserve scoped table layout.
    await send('Page.navigate',{url:base+'/semantics'});await text('新建绑定');await navigate();await layout()
    await send('Emulation.setPageScaleFactor',{pageScaleFactor:1.1});await layout();await send('Emulation.setPageScaleFactor',{pageScaleFactor:1})
  }
  // Conflicting writes retain the user's draft; switching objects isolates it.
  await mouse(`[...document.querySelectorAll('.object-name')].find(e=>e.textContent.trim()==='sample')`);await ready()
  await set('value 字段说明','retained conflict draft')
  const locator={kind:'dataframe',name:'sample'}, d=await api('semantics/v1/describe',{target:{kind:'channel',locator}})
  await api('semantics/v1/channels/save-description',{locator,basis:d.basis,editor_changes:{description:'external edit'}})
  await saveDescription();await text('REVISION_CONFLICT');assert.equal(await ev('document.querySelector("[aria-label=\\"value 字段说明\\"]").value'),'retained conflict draft')
  await closeDialog();await click('预览',`[...document.querySelectorAll('.el-table__body tr')].find(r=>r.querySelector('.object-name')?.textContent.trim().startsWith('long_channel_name'))`);await wait(()=>ev('document.querySelector(".el-pagination__total")?.textContent.includes("45")'),'load isolated object');await closeDrawer();await mouse(`[...document.querySelectorAll('.object-name')].find(e=>e.textContent.trim().startsWith('long_channel_name'))`)
  await ready();assert.equal(await ev('document.querySelector("[aria-label=对象说明]").value'),'');await closeDialog()
  // Retained management actions use the same actual mouse/hit checks as the new entry.
  const dfRow=name=>`[...document.querySelectorAll('.el-table__body tr')].find(r=>r.querySelector('.object-name')?.textContent.trim()===${JSON.stringify(name)})`
  const emptyBefore=await counts(), emptyWrites=await descriptionWrites()
  await mouse(`[...document.querySelectorAll('.object-name')].find(e=>e.textContent.trim()==='empty')`);await ready()
  assert.deepEqual(await ev('[...document.querySelectorAll("[data-description-field]")].map(e=>e.dataset.descriptionField)'),['id','value'],'空 CSV 加载后仍展示真实字段')
  assert.equal((await counts()).rows,emptyBefore.rows+1)
  assert.equal(await descriptionWrites(),emptyWrites,'查看空 CSV 不保存字典')
  await closeDialog()
  const emptyResponse=await fetch(base+'/api/channels/dataframe')
  assert.equal(emptyResponse.status,200)
  const emptyChannels=parseJson(await emptyResponse.text())
  assert.equal(emptyChannels.channels.find(channel=>channel.name==='empty').rows,0,'空 CSV 不能按缺少业务行判定加载失败')
  await mouse(`[...document.querySelectorAll('.object-name')].find(e=>e.textContent.trim()==='empty')`);await ready()
  assert.equal((await counts()).rows,emptyBefore.rows+1,'空 CSV 再次打开复用已加载结构');await closeDialog()
  const retryLocator={kind:'dataframe',name:'disposable'}, retryBefore=await api('semantics/v1/describe',{target:{kind:'channel',locator:retryLocator}})
  const retryDraft={basis:retryBefore.basis,editor_changes:{description:'retained loading draft',fields:{value:{definition:'retained loading field draft'}}}}
  await ev(`sessionStorage.setItem('flowsql.channel-description.'+${JSON.stringify(json(retryLocator))},${JSON.stringify(json(retryDraft))})`)
  // Fail the real CSV loader, then repair this isolated fixture before explicit retry.
  const originalCsv=await readFile(retryCsv)
  await writeFile(retryCsv,'')
  const failureBefore=await counts(), failureWrites=await descriptionWrites()
  await mouse(`[...document.querySelectorAll('.object-name')].find(e=>e.textContent.trim()==='disposable')`)
  await text('加载 DataFrame 失败');await text('CSV_LOAD_FAILED')
  assert.equal(await ev('document.querySelector("[data-testid=channel-description] .heading-actions button:nth-child(2)").disabled'),true)
  assert.deepEqual(await ev(`JSON.parse(sessionStorage.getItem('flowsql.channel-description.'+${JSON.stringify(json(retryLocator))}))`),retryDraft)
  await pause(400);assert.equal((await counts()).rows,failureBefore.rows+1,'加载失败不自动循环重试')
  await writeFile(`${dataframeLoadEvidence}/load-error.png`,Buffer.from((await send('Page.captureScreenshot',{format:'png'})).data,'base64'))
  await writeFile(retryCsv,originalCsv)
  await click('刷新',descriptionActions);await ready()
  assert.equal((await counts()).rows,failureBefore.rows+2,'用户显式刷新可重试一次加载')
  assert.equal(await ev('document.querySelector("[aria-label=对象说明]").value'),'retained loading draft')
  assert.equal(await ev('document.querySelector("[aria-label=\\"value 字段说明\\"]").value'),'retained loading field draft')
  assert.equal(await descriptionWrites(),failureWrites,'失败及重试均不保存字典');await closeDialog()
  const promptValue=async value=>ev(`(()=>{const e=document.querySelector('.el-message-box input');e.value=${JSON.stringify(value)};e.dispatchEvent(new Event('input',{bubbles:true}))})()`)
  await click('重命名',dfRow('disposable'));await promptValue('renamed_disposable');await click('确定',"document.querySelector('.el-message-box')");await text('renamed_disposable')
  await click('删除',dfRow('renamed_disposable'));await click('取消',"document.querySelector('.el-message-box')");assert.ok((await body()).includes('renamed_disposable'))
  await click('删除',dfRow('renamed_disposable'));await click('确定',"document.querySelector('.el-message-box')");await wait(async()=>!(await body()).includes('renamed_disposable'),'deleted disposable CSV')
  await api('channels/database/add',{config:'type=sqlite;name=disposable;path=:memory:'});await click('数据库通道');await text('disposable')
  const dbRow=`[...document.querySelectorAll('.el-table__body tr')].find(r=>r.textContent.includes('disposable'))`
  await click('删除',dbRow);await click('取消',"document.querySelector('.el-message-box')");await click('删除',dbRow);await click('确定',"document.querySelector('.el-message-box')");await wait(async()=>!(await body()).includes('disposable'),'deleted disposable DB configuration')
  for(const row of [{name:'packetview',role:'source',consumer_group:'test',payload_kind:'packet'}, {name:'sinkview',role:'sink',payload_kind:'structured'}, {name:'bothview',role:'both',consumer_group:'test',payload_kind:'structured',payload_options:{source:{encoding:'json',entity:'events',fields:[{name:'value',path:'/v',type:'float64',nullable:true}]}}}])await api('channels/kafka/channels/add',{connection_name:'cluster',topic:'fixture',...row})
  await click('Kafka 通道');await text('packetview')
  const kafkaRow=name=>`[...document.querySelectorAll('.kafka-list .el-table__body tr')].find(r=>r.textContent.includes(${JSON.stringify(name)}))`
  for(const name of ['packetview','sinkview']){await click('更多',kafkaRow(name));await click('详情');await text('unsupported');assert.equal(await ev('!!document.querySelector("[data-testid=channel-description]")'),false);await closeDrawer()}
  await click('更多',kafkaRow('bothview'));await click('详情');await ready();await closeDrawer()
  await click('编辑',kafkaRow('events'));await text('编辑 Kafka 通道');await click('取消',"document.querySelector('.el-dialog:not([style*=display])')")
  await click('更多',kafkaRow('events'));await click('复制引用');await wait(async()=>/已复制通道引用|请手动复制 kafka.events/.test(await body()),'copy reference feedback')
  await click('连接验证设置');await ev("(()=>{const e=document.querySelector('.ui-detail-dialog .el-input-number input');e.value='1';e.dispatchEvent(new Event('input',{bubbles:true}));e.dispatchEvent(new Event('change',{bubbles:true}))})()");await closeAux()
  await click('验证',kafkaRow('events'));await wait(async()=>/验证失败|连接验证进行中/.test(await body()),'explicit verification')
  if((await body()).includes('取消验证'))await click('取消验证')
  await click('更多',kafkaRow('sinkview'));await click('删除');await click('取消',"document.querySelector('.el-message-box')");await click('更多',kafkaRow('sinkview'));await click('删除');await click('确定',"document.querySelector('.el-message-box')");await wait(async()=>!(await body()).includes('sinkview'),'deleted disposable sink')
  await click('连接配置');await click('更多');assert.equal(await ev(`[...document.querySelectorAll('[role=menuitem]')].find(e=>e.textContent.trim()==='删除').getAttribute('aria-disabled')`),'true');await send('Input.dispatchKeyEvent',{type:'keyDown',key:'Escape',code:'Escape',windowsVirtualKeyCode:27});await send('Input.dispatchKeyEvent',{type:'keyUp',key:'Escape',code:'Escape',windowsVirtualKeyCode:27})
  await click('编辑');await text('编辑连接配置');await click('取消',"document.querySelector('.el-dialog:not([style*=display])')")
  assert.deepEqual(b.exceptions,[])
  await writeFile(evidence+'/layout.json',JSON.stringify({viewports:[1280,1440,1920],realMouse:true,requests:await counts()},null,2))
  console.log('PASS: first dictionary load, loaded/empty reuse, failure/manual retry with drafts, three viewport layouts, grouped save, metadata-only DB selection, previews/paging and conflict isolation')
} catch(e){await writeFile(evidence+'/failure.txt',e.stack+'\n'+JSON.stringify(b.exceptions,null,2)+'\n'+await body());await writeFile(evidence+'/failure.png',Buffer.from((await send('Page.captureScreenshot',{format:'png'})).data,'base64'));throw e} finally {await b.close()}
