import assert from 'node:assert/strict'
import { readFile, writeFile } from 'node:fs/promises'
import { createHash } from 'node:crypto'
import { unzipSync, strFromU8 } from '../../artifacts/node_modules/fflate/esm/index.mjs'
import { openBrowser } from '../test_visualization/browser_support.mjs'
const [base, evidence] = process.argv.slice(2)
const browser = await openBrowser(base)
const { evaluate: ev, send, wait } = browser
const body = () => ev('document.body.innerText')
const text = async value => {
  let opened = false
  await wait(async () => {
    if ((await body()).includes(value)) return true
    if (!opened) opened = await ev(`(()=>{const e=[...document.querySelectorAll('.ui-status .ui-help-trigger')].find(e=>e.textContent.trim()==='详情'&&e.getBoundingClientRect().width>0);if(!e)return false;e.click();return true})()`)
    return false
  }, value)
  if (opened) { await ev(`[...document.querySelectorAll('.ui-detail-dialog .el-dialog__headerbtn')].reverse().find(e=>e.getBoundingClientRect().width>0)?.click()`);await wait(()=>ev(`[...document.querySelectorAll('.ui-detail-dialog')].every(e=>e.getBoundingClientRect().width===0)`),'detail closed') }
}
const click = async (value, scope = '') => {
  await wait(() => ev(`[...document.querySelectorAll(${JSON.stringify(scope+' button, '+scope+' [role=tab]')})].some(e=>e.textContent.trim()===${JSON.stringify(value)}&&!e.disabled)`), value)
  await ev(`[...document.querySelectorAll(${JSON.stringify(scope+' button, '+scope+' [role=tab]')})].find(e=>e.textContent.trim()===${JSON.stringify(value)}).click()`)
}
const api = async (path, payload, expected=200) => {
  const response=await fetch(base+'/api/tasks/'+path,{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(payload)})
  const data=await response.json(); assert.equal(response.status,expected,JSON.stringify(data)); return data
}
const choose = async (label, value, scope = '.result-section') => {
  const visible = `e=>e.getClientRects().length&&!e.closest('[aria-hidden="true"]')`
  const selector = JSON.stringify(`${scope} [aria-label="${label}"]`)
  await wait(() => ev(`[...document.querySelectorAll(${selector})].some(${visible})`),'select '+label)
  await ev(`[...document.querySelectorAll(${selector})].filter(${visible})[0].click()`)
  await wait(() => ev(`[...document.querySelectorAll('.el-select-dropdown__item')].filter(${visible}).some(e=>e.textContent.trim()===${JSON.stringify(value)})`),value)
  await ev(`[...document.querySelectorAll('.el-select-dropdown__item')].filter(${visible}).find(e=>e.textContent.trim()===${JSON.stringify(value)}).click()`)
}
const producer = name => wait(() => ev(`document.querySelector('.result-section .task-result-view')?.dataset.producer===${JSON.stringify(name)}`),name)
const execute = async sql => {
  await ev(`(()=>{const e=document.querySelector('textarea');e.value=${JSON.stringify(sql)};e.dispatchEvent(new Event('input',{bubbles:true}))})()`)
  await click('执行')
}
const screenshot = async (name, selector = '.result-section') => {
  const clip=await ev(`(()=>{const r=document.querySelector(${JSON.stringify(selector)}).getBoundingClientRect();return {x:r.x+scrollX,y:r.y+scrollY,width:r.width,height:r.height,scale:1}})()`)
  const picture=await send('Page.captureScreenshot',{format:'png',clip,captureBeyondViewport:true})
  await writeFile(evidence+'/'+name+'.png',Buffer.from(picture.data,'base64'))
}
try {
  await send('Emulation.setDeviceMetricsOverride',{width:1440,height:1000,deviceScaleFactor:1,mobile:false})
  await send('Page.navigate',{url:base+'/tasks'}); await wait(()=>ev('!!document.querySelector("textarea")'),'SQL editor')
  const draft = async sql => ev(`(()=>{const e=document.querySelector('textarea');e.value=${JSON.stringify(sql)};e.dispatchEvent(new Event('input',{bubbles:true}))})()`)
  const closePreview = async () => {
    await send('Input.dispatchKeyEvent',{type:'keyDown',key:'Escape',code:'Escape',windowsVirtualKeyCode:27})
    await send('Input.dispatchKeyEvent',{type:'keyUp',key:'Escape',code:'Escape',windowsVirtualKeyCode:27})
    await wait(()=>ev("!document.querySelector('.execution-preview')?.offsetWidth"),'preview closed')
  }
  await ev(`(() => {
    window.requests=[]
    const open=XMLHttpRequest.prototype.open, send=XMLHttpRequest.prototype.send
    window.restoreTracking=()=>{XMLHttpRequest.prototype.open=open; XMLHttpRequest.prototype.send=send}
    XMLHttpRequest.prototype.open=function(method,url,...args){this.trackPath=url;return open.call(this,method,url,...args)}
    XMLHttpRequest.prototype.send=function(body){
      if(this.trackPath.endsWith('/sql/analyze')){
        const request=JSON.parse(body)
        requests.push(request)
        if(request.include_plan && window.hold){
          window.releasePreview=()=>send.call(this,body)
          return
        }
        if(request.include_plan && window.failOnce){
          window.failOnce=false
          return send.call(this,JSON.stringify({...request,sql_text:'SELECT * FROM dataframe.missing_fixture'}))
        }
      }else if(this.trackPath.endsWith('/execute')) requests.push({submitted:true})
      return send.call(this,body)
    }
  })()`)
  assert(await ev("document.querySelector('[aria-label=执行预览]').disabled"))
  const probe='SELECT * FROM dataframe.input USING fixture.analysis'
  const invalid='EXPLAIN SELECT * FROM dataframe.missing_fixture'
  await draft(invalid)
  await click('执行')
  await wait(()=>ev("!!document.querySelector('.sql-editor-card .ui-status .ui-help-trigger')"),'analysis failure details')
  assert.equal(await ev('document.querySelector("textarea").value'),invalid)
  await draft('EXPLAIN '+probe)
  await wait(()=>ev('requests.some(r=>r.include_plan===false && r.sql_text.includes("fixture.analysis"))'),'typing recognizes command only')
  assert(!await ev("!!document.querySelector('.execution-preview')?.offsetWidth"))
  await click('执行')
  await text('Python Worker')
  await text('整表加载')
  const keywordPreview=await ev("document.querySelector('.execution-preview').innerText")
  await closePreview()
  await draft(probe)
  await click('执行预览')
  await text('Python Worker')
  assert.equal(await ev("document.querySelector('.execution-preview').innerText"),keywordPreview)
  await closePreview()
  await ev('window.hold=true')
  await click('执行预览')
  await wait(()=>ev("!!window.releasePreview && document.querySelector('[aria-label=执行预览]').disabled"),'pending preview')
  const longName='long_'+ 'field'.repeat(24)
  const script='SELECT * FROM dataframe.input; SELECT SUM(x) AS '+longName+' FROM dataframe.input'
  await draft(script)
  await ev('window.hold=false;window.releasePreview()')
  await browser.pause(500)
  assert(!await ev("!!document.querySelector('.execution-preview')?.offsetWidth"))
  await ev('window.failOnce=true')
  await click('执行预览')
  await text('预览失败')
  assert.equal(await ev('document.querySelector("textarea").value'),script)
  await click('重试','.sql-editor-card')
  await text('语句 2')
  assert(!(await body()).includes('聚合 · 聚合'))
  await click('1 个字段','.execution-preview')
  await text(longName)
  await send('Input.dispatchKeyEvent',{type:'keyDown',key:'Escape',code:'Escape',windowsVirtualKeyCode:27})
  await send('Input.dispatchKeyEvent',{type:'keyUp',key:'Escape',code:'Escape',windowsVirtualKeyCode:27})
  await wait(()=>ev("![...document.querySelectorAll('.ui-detail-dialog')].some(e=>e.offsetWidth)"),'fields closed')
  for (const [width,height] of [[1440,1000],[390,844]]) for (const theme of ['light','dark']) {
    await send('Emulation.setDeviceMetricsOverride',{width,height,deviceScaleFactor:1,mobile:false})
    await ev(`document.documentElement.classList.toggle('dark',${theme==='dark'})`)
    await browser.pause(300)
    assert(await ev(`[...document.querySelectorAll('.execution-preview, .execution-preview .el-dialog__body, .sql-editor-card .header-actions')].every(e=>e.scrollWidth<=e.clientWidth+1 && e.getBoundingClientRect().right<=innerWidth+1)`))
    await screenshot('preview-'+width+'-'+theme,'.execution-preview')
  }
  await closePreview()
  assert(!await ev('requests.some(r=>r.submitted)'))
  await send('Emulation.setDeviceMetricsOverride',{width:1440,height:1000,deviceScaleFactor:1,mobile:false})
  await ev("document.documentElement.classList.remove('dark')")
  await execute('SELECT * FROM dataframe.research_agg_stat')
  await wait(()=>ev(`document.querySelector('.result-section .el-table__body tbody')?.rows.length===16`),'ordinary 16 row result')
  await text('16 行 · 7 列')
  assert(await ev('requests.some(r=>r.submitted) && requests.some(r=>r.sql_text?.includes("research_agg_stat") && !("include_plan" in r))'))
  await ev('window.restoreTracking()')
  assert.equal(await ev(`document.querySelectorAll('.result-section .result-picker, .result-section [aria-label="选择数据集"]').length`),0)
  assert(!(await body()).includes('final_output'));assert(!(await body()).includes('到期'))
  assert(!(await body()).includes('sql.final'))
  assert.deepEqual(await ev(`[...document.querySelectorAll('.result-section [role=tab]')].map(e=>e.textContent.trim())`),['数据','图表'])
  await screenshot('ordinary-data-light')
  await ev(`document.querySelector('.result-section [aria-label="结果详情"]').click()`)
  await text('到期时间');await text('final_output')
  await ev(`document.querySelector('.result-section [aria-label="结果详情"]').click()`)
  await wait(async()=>!(await body()).includes('到期时间'),'collapsed result details')
  await click('图表','.result-section')
  await wait(()=>ev(`document.querySelector('.result-section .task-chart-host')?.artifactView?.model?.option.series[0].type==='bar'`),'ordinary query bar')
  assert.equal(await ev(`document.querySelector('.task-chart-host').artifactView.model.option.series[0].data.length`),16)
  assert.equal(await ev(`document.querySelectorAll('.result-section .task-chart-host [data-action="reset-zoom"]').length`),0)
  assert(!(await ev(`document.querySelector('.result-section .task-chart-host').textContent`)).includes('对应完整数据'))
  await choose('纵轴字段','mean')
  await wait(()=>ev(`document.querySelector('.task-chart-host')?.artifactView?.model?.option.yAxis.name.startsWith('mean')`),'chosen mean field')
  assert.equal(await ev(`document.querySelector('.task-chart-host').artifactView.model.option.series[0].data[0].value[1]`),0.5)
  await screenshot('ordinary-chart-light')
  for (const [width,height] of [[1366,768],[1920,1080],[768,1024]]) for (const theme of ['light','dark']) {
    await send('Emulation.setDeviceMetricsOverride',{width,height,deviceScaleFactor:1,mobile:false})
    await ev(`document.documentElement.classList.toggle('dark',${theme==='dark'})`)
    assert(await ev(`(()=>{const t=document.querySelector('.result-section .result-toolbar');return t.scrollWidth<=t.clientWidth+1})()`))
    await screenshot(`result-toolbar-${width}-${theme}`)
  }
  await send('Emulation.setDeviceMetricsOverride',{width:1440,height:1000,deviceScaleFactor:1,mobile:false})
  await ev(`document.documentElement.classList.remove('dark')`)
  await choose('图表类型','折线图')
  await wait(()=>ev(`document.querySelector('.task-chart-host')?.artifactView?.model?.option.series[0].type==='line'`),'ordinary query line')
  await choose('图表类型','散点图');await choose('横轴字段','min')
  await wait(()=>ev(`document.querySelector('.task-chart-host')?.artifactView?.model?.option.series[0].type==='scatter'&&document.querySelector('.task-chart-host').artifactView.model.option.xAxis.name.startsWith('min')`),'ordinary query scatter')
  await ev(`document.documentElement.classList.add('dark')`)
  await wait(()=>ev(`document.querySelector('.task-chart-host').artifactView.chart.getOption().textStyle.color==='#e6edf3'`),'ordinary dark chart')
  await screenshot('ordinary-chart-dark')
  await click('数据','.result-section');await screenshot('ordinary-data-dark')
  await send('Emulation.setDeviceMetricsOverride',{width:390,height:844,deviceScaleFactor:1,mobile:false})
  await screenshot('ordinary-data-narrow')
  assert(await ev(`(()=>{const t=document.querySelector('.result-section .result-toolbar');return t.scrollWidth<=t.clientWidth+1})()`))
  await click('图表','.result-section')
  await wait(()=>ev(`!!document.querySelector('.result-section .task-chart-host')?.artifactView?.chart`),'narrow query chart')
  assert(await ev(`(()=>{const t=document.querySelector('.result-section .chart-config');return t.scrollWidth<=t.clientWidth+1})()`))
  await screenshot('ordinary-chart-narrow')
  await send('Emulation.setDeviceMetricsOverride',{width:1440,height:1000,deviceScaleFactor:1,mobile:false})
  await ev(`document.documentElement.classList.remove('dark')`)
  await click('查看结果','.tasks-history')
  await wait(()=>ev(`document.querySelector('[role=dialog] .el-table__body tbody')?.rows.length===16`),'ordinary history data')
  await click('图表','[role=dialog]')
  await wait(()=>ev(`document.querySelector('[role=dialog] .task-chart-host')?.artifactView?.model?.option.series[0].type==='bar'`),'ordinary history chart')
  await choose('纵轴字段','mean','[role=dialog]');await screenshot('ordinary-history','[role=dialog]')
  await ev(`document.querySelector('[role=dialog] .el-dialog__headerbtn').click()`)
  await execute('SELECT column_name FROM dataframe.research_agg_stat')
  await wait(()=>ev(`document.querySelector('.result-section .row-count')?.textContent.includes('16 行 · 1 列')`),'text-only result')
  await click('图表','.result-section');await text('此结果没有数值字段，可在数据页查看。')
  await execute('SELECT * FROM dataframe.large')
  await wait(()=>ev(`document.querySelector('.result-section .row-count')?.textContent.includes('5001 行')`),'large query page')
  await click('图表','.result-section');await text('此图表超过 5,000 行展示预算')
  assert.equal(await ev(`!!document.querySelector('.result-section .task-chart-host')?.artifactView?.chart`),false)
  await ev(`(()=>{const original=window.fetch;window.restorePageBudgetFetch=()=>window.fetch=original;window.resultPageReads=[];
    window.fetch=async(...args)=>{const response=await original(...args);
      if(['/api/tasks/results/read','/api/tasks/results/select'].includes(args[0])){
        const {offset,limit}=JSON.parse(args[1].body);window.resultPageReads.push({operation:args[0].split('/').at(-1),offset,limit,status:response.status});
      }return response};})()`)
  await execute('SELECT * FROM dataframe.wide')
  await wait(()=>ev(`document.querySelector('.result-section .row-count')?.textContent.includes('1905 行 · 110 列')`),'wide query data')
  await click('图表','.result-section')
  await wait(()=>ev(`document.querySelector('.result-section .task-chart-host')?.artifactView?.model?.option.series[0].data.length===1905`),'all wide query rows drawn')
  assert.deepEqual(await ev(`document.querySelector('.task-chart-host').artifactView.model.option.series[0].data.map(d=>d.value[1])`),Array.from({length:1905},(_,i)=>i))
  assert(await ev(`window.resultPageReads.some(r=>r.status===413&&r.limit===1000)&&window.resultPageReads.some(r=>r.status===200&&r.limit<1000)`))
  assert(!(await body()).includes('图表暂不可用'))
  await screenshot('wide-chart-light')
  await ev(`document.querySelector('.task-chart-host').artifactView.chart.trigger('click',{data:{rowIndex:1904}});true`)
  await text('已选择 1 个图形记录');await text('9007199254742897')
  assert.equal(await ev(`document.querySelectorAll('.result-section .el-table__body tbody tr').length`),1)
  await click('清除选区')
  await ev(`document.documentElement.classList.add('dark')`)
  await wait(()=>ev(`document.querySelector('.task-chart-host').artifactView.chart.getOption().textStyle.color==='#e6edf3'`),'wide dark chart')
  await screenshot('wide-chart-dark')
  await click('查看结果','.tasks-history')
  await wait(()=>ev(`document.querySelector('[role=dialog] .row-count')?.textContent.includes('1905 行')`),'wide history data')
  await click('图表','[role=dialog]')
  await wait(()=>ev(`document.querySelector('[role=dialog] .task-chart-host')?.artifactView?.model?.option.series[0].data.length===1905`),'wide history complete chart')
  await ev(`document.querySelector('[role=dialog] .el-dialog__headerbtn').click()`)
  await ev(`document.documentElement.classList.remove('dark')`)
  await execute('SELECT * FROM dataframe.wide_rows')
  await wait(()=>ev(`document.querySelector('.result-section .row-count')?.textContent.includes('120 行 · 3 列')&&document.querySelectorAll('.result-section .el-table__body tbody tr').length===100`),'oversized transport fills 100-row logical page')
  const wideRowFirst=await ev(`document.querySelector('.result-section .el-table__body tbody tr td')?.textContent.trim()`)
  assert.equal(wideRowFirst,'9007199254740993')
  await ev(`document.querySelector('.result-section .btn-next').click()`)
  await wait(()=>ev(`document.querySelectorAll('.result-section .el-table__body tbody tr').length===20`),'wide row final page')
  assert.equal(await ev(`document.querySelector('.result-section .el-table__body tbody tr td')?.textContent.trim()`),'9007199254741093')
  const budgetReads=await ev('window.resultPageReads')
  assert(budgetReads.some(r=>r.status===413&&r.limit===100));assert(budgetReads.some(r=>r.status===200&&r.limit===50))
  assert(!(await body()).includes('结果操作未完成'))
  await writeFile(evidence+'/page-budget-reads.json',JSON.stringify(budgetReads,null,2))
  await ev('window.restorePageBudgetFetch()')
  await ev(`(()=>{const e=document.querySelector('textarea');e.value='SELECT * FROM dataframe.input USING fixture.analysis INTO dataframe.saved';e.dispatchEvent(new Event('input',{bubbles:true}))})()`)
  await click('执行')
  await producer('fixture.analysis')
  await choose('语句与阶段','语句 1 · 查询结果')
  await producer('sql.final'); await text('250 行')
  await wait(()=>ev(`document.querySelector('.result-section .el-table__body tbody')?.rows.length===100`),'final stage page')
  await ev(`(()=>{const original=window.fetch;window.restoreResultFetch=()=>window.fetch=original;window.delayNextLease=true;
    window.fetch=async(...args)=>{const response=await original(...args);
      if(args[0]==='/api/tasks/results/lease'&&JSON.parse(args[1].body).action==='acquire'&&window.delayNextLease){
        window.delayNextLease=false;window.leaseResponsePending=true;await new Promise(r=>setTimeout(r,500));window.leaseResponsePending=false;
      }return response};})()`)
  await choose('语句与阶段','语句 1 · 阶段 1 · fixture.analysis')
  await wait(()=>ev('window.leaseResponsePending===true'),'delayed lease response')
  await choose('语句与阶段','语句 1 · 查询结果')
  await wait(()=>ev('window.leaseResponsePending===false'),'late lease response')
  assert.equal(await ev(`document.querySelector('.result-section .task-result-view').dataset.producer`),'sql.final')
  await ev('window.restoreResultFetch()')
  await choose('语句与阶段','语句 1 · 阶段 1 · fixture.analysis')
  await producer('fixture.analysis')
  await choose('选择图表','scatter 图形 Chart')
  await wait(()=>ev(`document.querySelector('.task-chart-host')?.artifactView?.model?.option.series[0].type==='scatter'`),'scatter render')
  assert.equal(await ev(`document.querySelector('.task-chart-host').artifactView.model.option.series[0].data.length`),250)
  await ev(`document.querySelector('.task-chart-host').artifactView.chart.trigger('click',{data:{rowIndex:0}});true`)
  await text('已选择 1 个图形记录'); await text('9007199254740993')
  await click('清除选区'); await click('数据','.result-section')
  await text('250 行')
  await wait(()=>ev(`document.querySelector('.result-section .el-table__body tbody')?.rows.length===100`),'server page size')
  await ev(`document.querySelector('.result-section .btn-next').click()`)
  await text('9007199254741093')
  await click('图表','.result-section')
  for(const kind of ['bar','line','heatmap','histogram','box','tree','text','table']) {
    await choose('选择图表',kind+' 图形 Chart')
    if(!['text','table'].includes(kind)) {
      await wait(()=>ev(`document.querySelector('.task-chart-host')?.artifactView?.chart.getOption().series[0].type===${JSON.stringify({box:'boxplot',histogram:'custom'}[kind]||kind)}`),kind)
      if(kind==='line') assert.equal(await ev(`document.querySelector('.task-chart-host').artifactView.model.option.series[0].markLine.data[0].yAxis`),5)
      if(kind==='tree') assert.deepEqual(await ev(`(()=>{const n=document.querySelector('.task-chart-host').artifactView.model.option.series[0].data[0];return[n.value,n.children[0].value,n.children[0].name]})()`),[250,7,'叶 Leaf · 7 · mean=2'])
    }
  }
  await choose('选择图表','scatter 图形 Chart')
  await wait(()=>ev(`document.querySelector('.task-chart-host')?.artifactView?.chart.getOption().series[0].type==='scatter'`),'theme chart')
  await ev(`document.documentElement.classList.add('dark')`)
  await wait(()=>ev(`document.querySelector('.task-chart-host').artifactView.chart.getOption().textStyle.color==='#e6edf3'`),'dark theme')
  await ev(`document.documentElement.classList.remove('dark')`)
  await click('计算与执行依据','.result-section'); await text('stage_output_before_filter')
  await ev(`[...document.querySelectorAll('.ui-detail-dialog .el-dialog__headerbtn')].find(e=>e.getBoundingClientRect().width>0).click()`)
  await wait(()=>ev(`[...document.querySelectorAll('.ui-detail-dialog')].every(e=>!e.getBoundingClientRect().height)`),'execution basis closed')
  assert.equal(await ev(`document.querySelector('.result-section [data-testid="result-semantics"]')`),null)
  await send('Page.captureScreenshot',{format:'png'}).then(r=>writeFile(evidence+'/current.png',Buffer.from(r.data,'base64')))
  await click('查看结果','.tasks-history'); await text('任务结果')
  await wait(()=>ev(`document.querySelector('[role=dialog] .task-result-view')?.dataset.producer==='fixture.analysis'`),'history same component')
  const completed=await api('list',{})
  const task=(completed.items||completed)[0]
  const detail=await api('result',{task_id:task.task_id||task.id})
  assert.equal(detail.results.length,2); assert(!('data' in detail))
  const asynchronous=await api('batch/execute',{sql_text:'SELECT * FROM dataframe.input USING fixture.analysis',mode:'async'})
  let asyncDetail
  await wait(async()=>{asyncDetail=await api('result',{task_id:asynchronous.task_id});return asyncDetail.status==='completed'},'async publication')
  assert.equal(asyncDetail.results.length,2)
  await api('results/read',{task_id:asynchronous.task_id,result_id:detail.results[0].result_id,dataset_id:'primary'},404)
  await api('results/read',{task_id:asynchronous.task_id,result_id:asyncDetail.results[0].result_id,dataset_id:'missing'},404)
  const logins=JSON.parse(process.env.RESULT_BROWSER_LOGINS)
  const taskArgs={task_id:detail.task_id,result_id:detail.results[0].result_id,request_id:'task-report-browser',title:'SQL分析保存 Report'}
  const taskSave=async(args,expected=200)=>{
    const reply=await ev(`(async()=>{const r=await fetch('/api/tasks/results/save-report',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(${JSON.stringify(args)})});return {status:r.status,body:await r.json()}})()`)
    assert.equal(reply.status,expected,JSON.stringify(reply.body));return reply.body
  }
  const login=async(name)=>{
    const reply=await ev(`(async()=>{const r=await fetch('/workspace/login',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(${JSON.stringify({principal:name,secret:logins[name]})})});return r.status})()`)
    assert.equal(reply,200)
  }
  await taskSave(taskArgs,401)
  await login('reader');assert.equal((await taskSave(taskArgs,422)).error.code,'UNSUPPORTED_OPERATION')
  await login('alice')
  await ev(`document.querySelector('[role=dialog] .el-dialog__headerbtn').click()`)
  await click('保存为报告','.result-section')
  await wait(()=>ev('!!document.querySelector(".el-message-box input")'),'report title')
  await ev(`(()=>{const e=document.querySelector('.el-message-box input');e.value='页面保存 SQL Report';e.dispatchEvent(new Event('input',{bubbles:true}))})()`)
  await click('保存','.el-message-box');await text('报告已保存')
  const saved=await taskSave(taskArgs)
  assert.equal(saved.status,'completed');assert.equal(saved.kind,'report')
  assert.deepEqual(await taskSave(taskArgs),saved)
  await taskSave({...taskArgs,title:'changed'},409)
  await taskSave({...taskArgs,principal:'bob'},400)
  const artifact=async(name,args,owner='alice',expected=200)=>{
    const token=process.env['RESULT_ACCESS_'+owner.toUpperCase()]
    const response=await fetch(process.env.RESULT_ARTIFACT_BASE+'/data-access/call',{method:'POST',headers:{'Content-Type':'application/json',Authorization:'Bearer '+token},body:JSON.stringify({name,arguments:args})})
    const result=await response.json();assert.equal(response.status,expected,JSON.stringify(result));return result
  }
  const report=await artifact('get_report',{report_id:saved.report_id})
  assert.equal(report.blocks.length,9);assert.equal(report.evidence_ids.length,3)
  await artifact('get_report',{report_id:saved.report_id},'bob',404)
  for(const kind of ['line','tree','histogram','box']){
    const image=await artifact('get_artifact_image',{report_id:saved.report_id,revision:1,block_id:kind})
    assert(image.svg.includes('<svg'))
    if(kind==='line')assert(image.svg.includes('阈值 Threshold'))
    if(kind==='tree')assert(image.svg.includes('mean=2'))
  }
  const copied=await artifact('get_evidence',{evidence_id:report.evidence_ids.find(id=>id),limit:1000})
  assert(copied.basis.operator_execution.result_id===taskArgs.result_id)
  const corruptPath=process.env.RESULT_PRIVATE_FILES+'/'+asyncDetail.results[0].result_id+'_primary.arrow'
  const original=await readFile(corruptPath)
  try {
    await writeFile(corruptPath,'controlled corrupt fixture')
    await artifact('save_task_report',{...taskArgs,task_id:asynchronous.task_id,result_id:asyncDetail.results[0].result_id,request_id:'corrupt-snapshot'},'alice',503)
  } finally {await writeFile(corruptPath,original)}
  for(const format of ['markdown','pdf']){
    const operation=await artifact('export_report',{request_id:'task-export-'+format,report_id:saved.report_id,revision:1,format})
    let state=operation
    await wait(async()=>{state=await artifact('get_artifact_operation',{request_id:operation.request_id});return !['queued','running'].includes(state.status)},'task report '+format)
    assert.equal(state.status,'completed',JSON.stringify(state))
    const chunks=[];let offset=0
    while(true){
      const chunk=await artifact('read_artifact_export',{operation_id:state.operation_id,offset,limit:65536})
      const data=Buffer.from(chunk.data_base64,'base64');chunks.push(data);offset+=data.length
      if(!chunk.has_more)break
      assert(data.length>0)
    }
    const bytes=Buffer.concat(chunks)
    assert.equal(createHash('sha256').update(bytes).digest('hex'),state.content_sha256)
    if(format==='pdf')assert.equal(bytes.subarray(0,4).toString(),'%PDF')
    else {
      const files=unzipSync(bytes)
      assert(strFromU8(files['report.md']).includes('SQL分析保存 Report'))
      assert(Object.values(files).some(data=>strFromU8(data).includes('mean=2')))
    }
  }
  const expires=(await api('results/describe',{task_id:detail.task_id,result_id:taskArgs.result_id})).expires_at_ms
  while(Date.now()<=expires+50)await new Promise(r=>setTimeout(r,Math.min(1000,expires-Date.now()+60)))
  await api('results/read',{task_id:detail.task_id,result_id:taskArgs.result_id,dataset_id:'primary'},410)
  assert.equal((await artifact('get_report',{report_id:saved.report_id})).report_id,saved.report_id)
  assert.deepEqual(await taskSave(taskArgs),saved)
  await ev(`(()=>{const e=document.querySelector('textarea');e.value='SELECT * FROM dataframe.input; SELECT * FROM dataframe.input USING fixture.analysis';e.dispatchEvent(new Event('input',{bubbles:true}))})()`)
  await click('执行')
  await producer('sql.final')
  await choose('语句与阶段','语句 2 · 阶段 1 · fixture.analysis')
  await producer('fixture.analysis')
  await choose('选择图表','scatter 图形 Chart')
  await wait(()=>ev(`document.querySelector('.result-section .task-chart-host')?.artifactView?.model?.option.series[0].data.length===250`),'second statement chart')
  await choose('语句与阶段','语句 1 · 查询结果')
  await wait(()=>ev(`document.querySelector('.result-section .el-table__body tbody')?.rows.length===100`),'first statement saved page')
  const latest=await api('list',{})
  const latestTask=(latest.items||latest)[0]
  const multiple=await api('result',{task_id:latestTask.task_id||latestTask.id})
  const first=multiple.results.find(result=>result.statement_index===0)
  const firstManifest=await api('results/describe',{task_id:multiple.task_id,result_id:first.result_id})
  await ev(`document.querySelector('.result-section [data-testid="result-semantics"]').click()`)
  await wait(()=>ev(`!!document.querySelector('[data-testid="semantic-json-content"]')`),'selected result explanation')
  const reading=await ev(`JSON.parse(document.querySelector('[data-testid="semantic-json-content"]').textContent)`)
  assert.equal(reading.semantic_context.subject.execution_id,firstManifest.context.subject.execution_id)
  await click('关闭','dialog.semantic-json-window')
  await click('计算与执行依据','.result-section')
  await wait(()=>ev(`!!document.querySelector('.ui-detail-dialog pre')`),'execution basis opened')
  assert.deepEqual(await ev(`JSON.parse([...document.querySelectorAll('.ui-detail-dialog')].find(e=>e.getBoundingClientRect().width>0).querySelectorAll('pre')[1].textContent)`),firstManifest.context)
  assert.deepEqual(await ev(`JSON.parse([...document.querySelectorAll('.ui-detail-dialog')].find(e=>e.getBoundingClientRect().width>0).querySelectorAll('pre')[0].textContent)`),firstManifest.basis)
  await ev(`[...document.querySelectorAll('.ui-detail-dialog .el-dialog__headerbtn')].find(e=>e.getBoundingClientRect().width>0).click()`)
  assert.deepEqual(browser.exceptions,[])
  await writeFile(evidence+'/summary.json',JSON.stringify({kinds:9,rows:250,page:100,current:true,history:true,async:true,selection:true,themes:2,precise_integer:true,ordinary_query:true,ordinary_chart_kinds:3,compact_layout:true,metadata_popover:true,narrow_layout:true,chart_budget:true,wide_rows:1905,wide_columns:110,wide_current_history:true,wide_selection:true,wide_logical_page:true,response_budget_recovery:true,text_only:true,multiple_statements:true,stage_switch:true,late_lease:true,report:true,exports:['svg','markdown','pdf'],report_survives_expiry:true},null,2))
  console.log('PASS: real SQL/Worker/Task/Web, 9 views, paging, selection, current/history, async, theme and HTTP boundaries')
} catch (error) {
  await writeFile(evidence+'/failure.txt',await body())
  await writeFile(evidence+'/exceptions.json',JSON.stringify(browser.exceptions,null,2))
  throw error
} finally {await browser.close()}
