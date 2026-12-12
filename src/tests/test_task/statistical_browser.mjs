import assert from 'node:assert/strict'
import { writeFile } from 'node:fs/promises'
import { openBrowser } from '../test_visualization/browser_support.mjs'
import { runLifecycle } from './statistical_lifecycle.mjs'

const [base, evidence] = process.argv.slice(2)
const browser = await openBrowser(base)
const { evaluate: ev, send, wait } = browser
const scope = '.result-section'
const host = `${scope} .task-chart-host`
const q = JSON.stringify
const click = async (label, parent = scope) => {
  await wait(() => ev(`[...document.querySelectorAll(${q(parent+' button, '+parent+' [role=tab]')})].some(e=>e.textContent.trim()===${q(label)}&&!e.disabled)`), label)
  await ev(`[...document.querySelectorAll(${q(parent+' button, '+parent+' [role=tab]')})].find(e=>e.textContent.trim()===${q(label)}).click()`)
}
const choose = async (label, value, parent = scope) => {
  const visible = `e=>e.getClientRects().length&&!e.closest('[aria-hidden="true"]')`
  await wait(()=>ev(`[...document.querySelectorAll(${q(parent+' [aria-label="'+label+'"]')})].some(${visible})`),'select '+label)
  await ev(`[...document.querySelectorAll(${q(parent+' [aria-label="'+label+'"]')})].filter(${visible})[0].click()`)
  await wait(() => ev(`[...document.querySelectorAll('.el-select-dropdown__item')].filter(${visible}).some(e=>e.textContent.trim()===${q(value)})`), value)
  await ev(`[...document.querySelectorAll('.el-select-dropdown__item')].filter(${visible}).find(e=>e.textContent.trim()===${q(value)}).click()`)
}
const api = async (path, args, status=200) => {
  const response = await fetch(base+'/api/tasks/'+path, { method:'POST', headers:{'Content-Type':'application/json'}, body:JSON.stringify(args) })
  const data = await response.json(); assert.equal(response.status,status,JSON.stringify(data)); return data
}
const artifact = async (name, args) => {
  const response = await fetch(process.env.RESULT_ARTIFACT_BASE+'/data-access/call', { method:'POST',
    headers:{'Content-Type':'application/json',Authorization:'Bearer '+process.env.RESULT_ACCESS_ALICE}, body:JSON.stringify({name,arguments:args}) })
  const data=await response.json(); assert.equal(response.status,200,JSON.stringify(data)); return data
}
const chart = async (view, parent=scope) => {
  const area=parent+' .task-chart-host'
  if (view.kind==='table') await wait(()=>ev(`!!document.querySelector(${q(area+' table')})`),view.title)
  else await wait(()=>ev(`(()=>{const c=document.querySelector(${q(area)})?.artifactView;return c?.model?.option.title.text===${q(view.title)}&&!c.chart.isDisposed()&&c.chart.getDom().isConnected})()`),view.title)
  assert(!(await ev(`document.querySelector(${q(parent)}).innerText`)).includes('图表暂不可用'))
}
const scalar = cell => cell===null ? null : ['float64','int64','decimal'].includes(cell.type) ? Number(cell.value) : cell.value
const rows = table => table.rows.map(row=>Object.fromEntries(table.fields.map((f,i)=>[f.name,scalar(row[i])])))
const values = () => ev(`document.querySelector(${q(host)}).artifactView.model.option.series.map(s=>s.data.map(p=>p.value))`)
const screenshot = async name => {
  const clip = await ev(`(()=>{const r=document.querySelector(${q(scope)}).getBoundingClientRect();return{x:r.x+scrollX,y:r.y+scrollY,width:r.width,height:r.height,scale:1}})()`)
  const image=await send('Page.captureScreenshot',{format:'png',clip,captureBeyondViewport:true})
  await writeFile(evidence+'/'+name+'.png',Buffer.from(image.data,'base64'))
}
const cases = [
  {operator:'statistic.basic',source:'basic',parameters:`features='["x","y"]', id_columns='["id"]'`},
  {operator:'statistic.hist',source:'hist',parameters:`value_column='x', edges='[0,1,3]'`},
  {operator:'statistic.correlation',source:'basic',parameters:`features='["x","y"]', null_policy='drop'`},
  {operator:'explore.anova',source:'anova',parameters:`value_column='x', group='g'`},
  {operator:'explore.chisquare',source:'chi',parameters:`col1='a', col2='b'`},
  {operator:'explore.pca',source:'pca',parameters:`features='["x","y","z"]', n_components=2`},
  {operator:'explore.kmeans',source:'clusters',parameters:`features='["x","y","z"]', k=2`},
  {operator:'explore.isolation_forest',source:'forest',prefix:'fixture.clock THEN ',parameters:`features='["x"]', time_column='clock'`},
  {operator:'explore.regression',source:'regression',parameters:`features='["x"]', target='y'`},
  {operator:'explore.logit',source:'classification',parameters:`features='["x"]', target='y', positive_class='"b"'`},
  {operator:'explore.decisiontree',source:'classification',parameters:`features='["x"]', target='y', task='classification'`},
  {operator:'explore.decisiontree',source:'regression',parameters:`features='["x"]', target='y', task='regression'`},
  {operator:'statistic.hist',source:'constant',parameters:`value_column='x'`},
  {operator:'statistic.correlation',source:'constant',parameters:`features='["x","y"]'`},
  {operator:'statistic.basic',source:'basic',prefix:'fixture.empty THEN ',empty:true,parameters:`features='["x","y"]'`},
]
const observations=[]
const reports=[]
try {
  const operators = await fetch(base+'/api/operators/list?type=python').then(response=>response.json())
  const internal = operators.operators.filter(item=>item.source==='builtin')
  assert.equal(internal.length,11)
  assert(internal.every(item=>item.active===1&&item.editable===0))
  await writeFile(evidence+'/automatic-startup.json',JSON.stringify(internal,null,2))
  await send('Emulation.setDeviceMetricsOverride',{width:1366,height:1000,deviceScaleFactor:1,mobile:false})
  await send('Page.navigate',{url:base+'/operators'})
  await wait(()=>ev(`[...document.querySelectorAll('.operator-type-item')].some(e=>e.textContent.includes('Python 算子'))`),'operator management')
  await ev(`[...document.querySelectorAll('.operator-type-item')].find(e=>e.textContent.includes('Python 算子')).click()`)
  const row = `(()=>{const name=[...document.querySelectorAll('.el-table__body-wrapper tr')].find(e=>e.textContent.includes('basic')&&e.textContent.includes('statistic'));return name})()`
  await wait(()=>ev(`!!${row}`),'built-in row')
  const labels = () => ev(`[...${row}.querySelectorAll('button')].map(e=>e.textContent.trim())`)
  assert.deepEqual(await labels(),['去激活','查看'])
  await ev(`${row}.querySelector('button').click()`)
  await wait(()=>ev(`${row}.textContent.includes('未激活')`),'disable built-in')
  assert.deepEqual(await labels(),['激活','查看'])
  for(const width of [1366,1024,768])for(const theme of ['light','dark']) {
    await send('Emulation.setDeviceMetricsOverride',{width,height:1000,deviceScaleFactor:1,mobile:false})
    await ev(`document.documentElement.classList.toggle('dark',${theme==='dark'})`)
    assert.equal(await ev('document.documentElement.scrollWidth<=innerWidth'),true,'operator page horizontal overflow')
    assert.deepEqual(await labels(),['激活','查看'])
    const screen=await send('Page.captureScreenshot',{format:'png',captureBeyondViewport:true})
    await writeFile(evidence+'/operators-'+width+'-'+theme+'.png',Buffer.from(screen.data,'base64'))
  }
  await ev(`${row}.querySelectorAll('button')[1].focus()`)
  await send('Input.dispatchKeyEvent',{type:'keyDown',key:'Enter',code:'Enter',windowsVirtualKeyCode:13,nativeVirtualKeyCode:13,text:'\r',unmodifiedText:'\r'})
  await send('Input.dispatchKeyEvent',{type:'keyUp',key:'Enter',code:'Enter',windowsVirtualKeyCode:13})
  await wait(()=>ev('!!document.querySelector(".code-editor-container-readonly")'),'built-in readonly detail')
  assert.equal(await ev('!!document.querySelector(".code-editor-container-editable")'),false)
  await ev(`[...document.querySelectorAll('.el-dialog__headerbtn')].find(e=>e.getClientRects().length).click()`)
  await wait(()=>ev('!document.querySelector(".el-dialog[aria-modal=true]")?.getClientRects().length'),'detail closed')
  await ev(`${row}.querySelector('button').focus()`)
  await send('Input.dispatchKeyEvent',{type:'keyDown',key:'Enter',code:'Enter',windowsVirtualKeyCode:13,nativeVirtualKeyCode:13,text:'\r',unmodifiedText:'\r'})
  await send('Input.dispatchKeyEvent',{type:'keyUp',key:'Enter',code:'Enter',windowsVirtualKeyCode:13})
  await wait(()=>ev(`${row}.textContent.includes('去激活')`),'enable built-in')
  await send('Emulation.setDeviceMetricsOverride',{width:1366,height:1000,deviceScaleFactor:1,mobile:false})
  await ev('document.documentElement.classList.remove("dark")')
  await send('Page.navigate',{url:base+'/tasks'})
  await wait(()=>ev('!!document.querySelector("textarea")'),'SQL editor')
  const login=JSON.parse(process.env.RESULT_BROWSER_LOGINS).alice
  assert.equal(await ev(`(async()=>{const r=await fetch('/workspace/login',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(${q({principal:'alice',secret:login})})});return r.status})()`),200)
  for (const entry of cases) {
    const sql=`SELECT * FROM sqlite.stats.${entry.source} USING ${entry.prefix||''}${entry.operator} WITH ${entry.parameters}`
    const previous=await ev(`document.querySelector('${scope} .task-result-view')?.dataset.resultId`)
    await ev(`(()=>{const e=document.querySelector('textarea');e.value=${q(sql)};e.dispatchEvent(new Event('input',{bubbles:true}))})()`)
    await click('执行','')
    if(entry.prefix) {
      await wait(()=>ev(`document.querySelector('${scope} .task-result-view')?.dataset.producer===${q(entry.prefix.split(' ')[0])}&&document.querySelector('${scope} .task-result-view').dataset.resultId!==${q(previous)}`),'typed input stage')
      await choose('语句与阶段','语句 1 · 阶段 2 · '+entry.operator)
    }
    await wait(()=>ev(`document.querySelector('${scope} .task-result-view')?.dataset.producer===${q(entry.operator)}&&document.querySelector('${scope} .task-result-view').dataset.resultId!==${q(previous)}`),entry.operator)
    const listing=await api('list',{})
    const task=(listing.items||listing)[0]
    let detail
    await wait(async()=>{detail=await api('result',{task_id:task.task_id||task.id});return ['completed','failed'].includes(detail.status)},'SQL completion')
    assert.equal(detail.status,'completed',JSON.stringify(detail))
    const result=detail.results.find(r=>r.producer===entry.operator)
    assert(result,JSON.stringify(detail))
    const identity={task_id:detail.task_id,result_id:result.result_id}
    const manifest=await api('results/describe',identity)
    assert.equal(manifest.basis.parameters.features?.[0]||manifest.basis.parameters.value_column||manifest.basis.parameters.col1,entry.operator==='explore.chisquare'?'a':'x')
    const tables={}
    for(const dataset of manifest.datasets) tables[dataset.dataset_id]=await api('results/read',{...identity,dataset_id:dataset.dataset_id,limit:1000})
    const primary=rows(tables.primary)
    if(entry.operator==='statistic.basic'&&!entry.empty) {
      assert.equal(primary[0].mean,22);assert.equal(primary[0].n_null,1)
      assert.deepEqual(rows(tables.outliers).filter(r=>r.feature==='x').map(r=>[r.row_id,r.value]),[[4,100]])
    }
    if(entry.empty) {assert(primary.every(r=>r.n_valid===0&&r.mean===null));assert.equal(rows(tables.outliers).length,0)}
    if(entry.operator==='statistic.hist'&&entry.source==='hist') {
      assert.deepEqual(primary.map(r=>r.count),[2,3]);assert.deepEqual(primary.map(r=>r.density),[.4,.3])
    }
    if(entry.operator==='statistic.hist'&&entry.source==='constant') {assert.equal(primary[0].density,null);assert.equal(primary[0].count,3)}
    if(entry.operator==='statistic.correlation'&&entry.source==='basic') {
      assert(primary.every(r=>Math.abs(r.coefficient-1)<1e-12));assert.equal(rows(tables.samples).length,5)
    }
    if(entry.operator==='statistic.correlation'&&entry.source==='constant') {assert.equal(primary.filter(r=>r.coefficient===null).length,3);assert(primary.filter(r=>r.coefficient===null).every(r=>r.undefined_reason))}
    if(entry.operator==='explore.anova') {assert(Math.abs(primary[0].f_statistic-13.5)<1e-12);assert(Math.abs(primary[0].eta_squared-27/35)<1e-12)}
    if(entry.operator==='explore.chisquare') {assert(Math.abs(primary[0].chi2-20/3)<1e-12);assert(Math.abs(primary[0].cramers_v-1/3)<1e-12)}
    if(entry.operator==='explore.pca') {assert.equal(rows(tables.loadings).length,6);assert(Math.abs(rows(tables.explained).at(-1).cumulative_ratio-1)<1e-12)}
    if(entry.operator==='explore.kmeans') {
      assert.deepEqual(rows(tables.clusters).map(r=>r.count),[3,3]);assert.equal(rows(tables.projection).length,6)
      assert(Math.abs(rows(tables.metrics)[0].value-18/7)<1e-12)
    }
    if(entry.operator==='explore.isolation_forest') {
      const expected=[.4317145667870241,.35784758758336327,.3589150937785485,.43300242785019105,.7314236268742241]
      primary.forEach((r,i)=>assert(Math.abs(r.score-expected[i])<1e-12));assert.equal(rows(tables.thresholds)[0].threshold,.5)
    }
    if(entry.operator==='explore.regression') {
      const coefficients=rows(tables.coefficients)
      assert(Math.abs(coefficients[0].coefficient-1)<1e-12);assert(Math.abs(coefficients[1].coefficient-2)<1e-12)
      assert(primary.every(r=>Math.abs(r.residual)<1e-12));assert.equal(primary.filter(r=>r.partition==='validation').length,4)
    }
    if(entry.operator==='explore.logit') {
      assert.equal(rows(tables.confusion).length,8)
      for(const partition of ['train','validation'])assert.equal(rows(tables.metrics).find(r=>r.metric==='ROC_AUC'&&r.partition===partition).value,1)
    }
    if(entry.operator==='explore.decisiontree') {
      assert.equal(rows(tables.nodes)[0].train_count,16)
      assert.equal(rows(tables.members).filter(r=>r.node_id===0).length,20)
    }
    for (const view of manifest.views) {
      if(manifest.views.length>1) await choose('选择图表',view.title)
      await chart(view)
      if(view.kind!=='table') {
        const geometry=await values();observations.push({operator:entry.operator,view:view.view_id,geometry})
        if(entry.operator==='statistic.hist'&&entry.source==='hist')assert.deepEqual(geometry[0],[[0,1,.4],[1,3,.3]])
        if(entry.operator==='explore.isolation_forest'&&view.view_id==='time') {
          assert.equal(await ev(`document.querySelector(${q(host)}).artifactView.model.option.xAxis.type`),'time')
          assert.equal(geometry.flat().length,5)
          assert.equal(geometry.flat()[0][0],geometry.flat()[1][0])
        }
        if(entry.operator==='explore.regression'&&view.view_id==='predictions')assert.equal(geometry.flat().length,4)
        if(entry.operator==='explore.logit'&&['roc','pr'].includes(view.view_id)) {
          const expected=rows(tables[view.view_id]).filter(r=>r.partition==='validation').map(r=>[r.x,r.y])
          assert.deepEqual(geometry[0],expected)
          assert.equal(await ev(`document.querySelector(${q(host)}).artifactView.model.option.xAxis.max`),1)
          if(view.view_id==='pr')assert.equal(await ev(`document.querySelector(${q(host)}).artifactView.model.option.series[0].step`),'start')
        }
        if(entry.operator==='statistic.basic'&&!entry.empty&&view.view_id==='box') {
          assert.deepEqual(geometry[0],[[1,2,3,4,4]]);assert.deepEqual(geometry[1],[[0,100]])
          await ev(`document.querySelector(${q(host)}).artifactView.chart.trigger('click',{data:{rowIndex:1}});true`)
          await wait(()=>ev(`document.querySelector('${scope} .selection-label')?.textContent.includes('1')`),'outlier selection')
          await wait(()=>ev(`document.querySelectorAll('${scope} .el-table__body tbody tr').length===1`),'one original outlier')
          assert((await ev(`document.querySelector('${scope} .el-table__body tbody').textContent`)).includes('100'))
          await click('清除选区')
        }
      }
    }
    if(entry.operator==='statistic.basic') {
      await choose('选择图表','字段分布');await choose('字段','y')
      await wait(()=>ev(`document.querySelector(${q(host)}).artifactView.model.option.xAxis.name==='y'`),'source field label')
    }
    if(entry.operator==='statistic.correlation'&&entry.source==='basic') {
      await choose('选择图表','相关系数');await chart(manifest.views[0])
      await ev(`document.querySelector(${q(host)}).artifactView.chart.trigger('click',{data:{rowIndex:1}});true`)
      await wait(()=>ev(`document.querySelector(${q(host)}).artifactView?.model?.option.xAxis?.name==='x'&&document.querySelector(${q(host)}).artifactView?.model?.option.yAxis?.name==='y'`),'declared pair drilldown')
      assert.deepEqual((await values())[0],[[1,2],[2,4],[3,6],[4,8],[100,200]])
    }
    if(entry.operator==='explore.chisquare') {
      await choose('选择图表','列联表');await choose('度量','Pearson残差')
      await wait(()=>ev(`document.querySelector(${q(host)}).artifactView.model.option.visualMap.min<0`),'signed residual heatmap')
      const bounds=await ev(`(()=>{const m=document.querySelector(${q(host)}).artifactView.model.option.visualMap;return[m.min,m.max]})()`)
      assert.equal(bounds[0],-bounds[1])
      await ev(`document.querySelector(${q(host)}).artifactView.chart.trigger('click',{data:{rowIndex:0}});true`)
      await wait(()=>ev(`document.querySelectorAll('${scope} .el-table__body tbody tr').length===10`),'complete two-category cell members')
      await click('清除选区')
    }
    if(entry.operator==='explore.kmeans') {
      const sizes=manifest.views.find(view=>view.view_id==='cluster_sizes')
      await choose('选择图表',sizes.title);await chart(sizes)
      await ev(`document.querySelector(${q(host)}).artifactView.chart.trigger('click',{data:{rowIndex:0}});true`)
      await wait(()=>ev(`document.querySelectorAll('${scope} .el-table__body tbody tr').length===3`),'all cluster members')
      await click('清除选区')
    }
    if(entry.operator==='explore.regression') {
      await choose('选择图表',manifest.views[0].title);await choose('评价分区','train')
      await wait(()=>ev(`document.querySelector(${q(host)}).artifactView?.model?.option.series[0].data.length===16`),'training partition view')
      assert.equal(rows(tables.metrics).find(r=>r.partition==='validation').n,4)
    }
    if(entry.operator==='explore.decisiontree') {
      await choose('选择图表',manifest.views.find(v=>v.view_id==='tree').title)
      await chart(manifest.views.find(v=>v.view_id==='tree'))
      await ev(`document.querySelector(${q(host)}).artifactView.chart.trigger('click',{data:{rowIndex:0}});true`)
      assert.equal(await ev(`!!document.querySelector('${scope} .selection-label')`),false)
      await click('查看成员')
      await wait(()=>ev(`!!document.querySelector(${q(host+' [data-row-index="0"]')})`),'tree member entry')
      await ev(`(()=>{const b=document.querySelector(${q(host+' [data-row-index="0"]')});b.focus()})()`)
      await send('Input.dispatchKeyEvent',{type:'keyDown',key:'Enter',code:'Enter',windowsVirtualKeyCode:13,nativeVirtualKeyCode:13,text:'\r'})
      await send('Input.dispatchKeyEvent',{type:'keyUp',key:'Enter',code:'Enter',windowsVirtualKeyCode:13,nativeVirtualKeyCode:13})
      await wait(()=>ev(`document.querySelectorAll('${scope} .el-table__body tbody tr').length===20`),'all root members from both partitions')
      await ev(`document.querySelector(${q(host+' dialog[open]')})?.close()`)
      await click('清除选区')
    }
    for(const width of [1366,1024,768])for(const theme of ['light','dark']) {
      await send('Emulation.setDeviceMetricsOverride',{width,height:1000,deviceScaleFactor:1,mobile:false})
      await ev(`document.documentElement.classList.toggle('dark',${theme==='dark'})`)
      assert(await ev(`(()=>{const e=document.querySelector('${scope} .task-result-view');return e.scrollWidth<=e.clientWidth+1})()`))
      await screenshot(entry.operator+'-'+width+'-'+theme)
    }
    await send('Emulation.setDeviceMetricsOverride',{width:1366,height:1000,deviceScaleFactor:1,mobile:false})
    await ev(`document.documentElement.classList.remove('dark')`)
    const saved=await artifact('save_task_report',{...identity,request_id:'statistics-'+entry.operator.replaceAll('.','-')+'-'+entry.source+(entry.empty?'-empty':''),title:entry.operator+'实际报告'})
    reports.push({...identity,report_id:saved.report_id,operator:entry.operator,primary:tables.primary.rows})
    const report=await artifact('get_report',{report_id:saved.report_id})
    assert.equal(report.blocks.length,manifest.views.length)
    for(const evidenceId of report.evidence_ids) {
      const copied=await artifact('get_evidence',{evidence_id:evidenceId,limit:1000})
      assert.deepEqual(copied.rows,tables[copied.basis.dataset_id].rows)
    }
    for(const view of manifest.views.filter(v=>!['table','text'].includes(v.kind))) {
      const image=await artifact('get_artifact_image',{report_id:saved.report_id,revision:1,block_id:view.view_id})
      assert(image.svg.includes('<svg'));assert(image.svg.includes(view.title))
    }
    await click('查看结果','.tasks-history')
    if(entry.prefix) {
      await wait(()=>ev(`document.querySelector('[role=dialog] .task-result-view')?.dataset.producer===${q(entry.prefix.split(' ')[0])}`),'historical typed input')
      await choose('语句与阶段','语句 1 · 阶段 2 · '+entry.operator,'[role=dialog]')
    }
    await wait(()=>ev(`document.querySelector('[role=dialog] .task-result-view')?.dataset.producer===${q(entry.operator)}`),'historical '+entry.operator)
    const last=manifest.views.at(-1)
    if(manifest.views.length>1)await choose('选择图表',last.title,'[role=dialog]')
    await chart(last,'[role=dialog]')
    await ev(`document.querySelector('[role=dialog] .el-dialog__headerbtn').click()`)
    console.log('PASS actual SQL, views, history and complete report',entry.operator)
  }
  const asyncTask=await api('batch/execute',{sql_text:'SELECT * FROM sqlite.stats.basic USING statistic.basic WITH features=\'["x"]\'',mode:'async'})
  let detail
  await wait(async()=>{detail=await api('result',{task_id:asyncTask.task_id});return ['completed','failed'].includes(detail.status)},'asynchronous statistical SQL')
  assert.equal(detail.status,'completed',JSON.stringify(detail))
  assert(detail.results.some(r=>r.producer==='statistic.basic'))
  await runLifecycle(base,evidence,reports)
  assert.deepEqual(browser.exceptions,[])
  await writeFile(evidence+'/geometry.json',JSON.stringify(observations,null,2))
} catch(error) {
  const state={body:await ev('document.body.innerText'),exceptions:browser.exceptions,tasks:await api('list',{})}
  await writeFile(evidence+'/failure.json',JSON.stringify(state,null,2))
  console.error(state.body)
  throw error
} finally {await browser.close()}
