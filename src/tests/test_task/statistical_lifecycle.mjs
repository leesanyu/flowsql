import assert from 'node:assert/strict'
import { createHash } from 'node:crypto'
import { access, mkdir, readFile, writeFile } from 'node:fs/promises'
import { fileURLToPath } from 'node:url'

const pause = ms => new Promise(resolve=>setTimeout(resolve,ms))
async function until(check,label,seconds=25) {
  const deadline=Date.now()+seconds*1000
  while(Date.now()<deadline) {if(await check())return;await pause(20)}
  throw new Error('timeout: '+label)
}
function client(base) {
  const call=async(path,args,status=200)=>{
    const response=await fetch(base+'/api/'+path,{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(args)})
    const body=await response.json();assert.equal(response.status,status,JSON.stringify(body));return body
  }
  const artifact=async(name,args,status=200)=>{
    const response=await fetch(process.env.RESULT_ARTIFACT_BASE+'/data-access/call',{method:'POST',
      headers:{'Content-Type':'application/json',Authorization:'Bearer '+process.env.RESULT_ACCESS_ALICE},body:JSON.stringify({name,arguments:args})})
    const body=await response.json();assert.equal(response.status,status,JSON.stringify(body));return body
  }
  const execute=async sql=>{
    const start=await call('tasks/batch/execute',{sql_text:sql,mode:'async'})
    let detail
    await until(async()=>{detail=await call('tasks/result',{task_id:start.task_id});return ['completed','failed'].includes(detail.status)},sql,35)
    assert.equal(detail.status,'completed',JSON.stringify(detail));return detail
  }
  const result=async(detail,producer)=>{
    const item=detail.results.find(r=>r.producer===producer)
    assert(item,JSON.stringify(detail))
    const identity={task_id:detail.task_id,result_id:item.result_id}
    const manifest=await call('tasks/results/describe',identity)
    return {...identity,manifest}
  }
  const read=(identity,dataset_id='primary',extra={})=>call('tasks/results/read',
    {task_id:identity.task_id,result_id:identity.result_id,dataset_id,limit:1000,...extra})
  return {call,artifact,execute,result,read}
}
const numeric=(table,name)=>Number(table.rows[0][table.fields.findIndex(f=>f.name===name)].value)

export async function runLifecycle(base,evidence,reports) {
  const {call,artifact,execute,result,read}=client(base)
  const exported=[]
  await mkdir(evidence+'/exports',{recursive:true})
  for(const [i,report] of reports.entries())for(const format of ['markdown','pdf']) {
    const request_id='statistical-export-'+i+'-'+format
    let operation=await artifact('export_report',{request_id,report_id:report.report_id,revision:1,format})
    await until(async()=>{operation=await artifact('get_artifact_operation',{request_id});return !['queued','running'].includes(operation.status)},'export '+report.operator+' '+format,30)
    assert.equal(operation.status,'completed',JSON.stringify(operation))
    const chunks=[];let offset=0
    while(true){
      const part=await artifact('read_artifact_export',{operation_id:operation.operation_id,offset,limit:65536})
      const chunk=Buffer.from(part.data_base64,'base64');chunks.push(chunk);offset+=chunk.length
      if(!part.has_more)break
      assert(chunk.length>0)
    }
    const bytes=Buffer.concat(chunks)
    assert.equal(createHash('sha256').update(bytes).digest('hex'),operation.content_sha256)
    assert.equal(bytes.subarray(0,format==='pdf'?4:2).toString(),format==='pdf'?'%PDF':'PK')
    await writeFile(evidence+'/exports/'+i+(format==='pdf'?'.pdf':'.zip'),bytes)
    exported.push({operator:report.operator,format,bytes:bytes.length,sha256:operation.content_sha256})
  }
  await writeFile(evidence+'/exports.json',JSON.stringify(exported,null,2))
  console.log('PASS all',reports.length,'statistical reports Markdown/PDF exports')

  const pipeline=features=>`SELECT * FROM sqlite.stats.basic USING statistic.basic WITH features='["${features}"]' THEN statistic.hist WITH value_column='mean' INTO dataframe.stats_saved`
  const first=await result(await execute(pipeline('x')),'statistic.hist')
  const original=await read(first)
  assert.equal(numeric(original,'lower'),22)
  const second=await result(await execute(pipeline('y')),'statistic.hist')
  assert(Math.abs(numeric(await read(second),'lower')-232/6)<1e-12)
  assert.deepEqual((await read(first)).rows,original.rows)
  const named=await result(await execute('SELECT * FROM dataframe.stats_saved'),'sql.final')
  assert(Math.abs(numeric(await read(named),'lower')-232/6)<1e-12)
  console.log('PASS THEN primary and INTO same-name replacement preserves old snapshot')

  const before=await call('operators/detail',{name:'statistic.basic'})
  assert.equal(before.source,'builtin');assert.equal(before.editable,0)
  await call('operators/update',{name:'statistic.basic',content:before.content+'\n# overwrite\n',expected_component_revision:before.component_revision},400)
  const updated=await call('operators/detail',{name:'statistic.basic'})
  assert.equal(updated.component_revision,before.component_revision)
  const fresh=await result(await execute('SELECT * FROM sqlite.stats.basic USING statistic.basic WITH features=\'["x"]\''),'statistic.basic')
  assert.equal(numeric(await read(fresh),'mean'),22)
  assert.deepEqual((await read(reports[0])).rows,reports[0].primary)
  console.log('PASS package-owned component rejects editing; historical identity remains readable')

  const large=await result(await execute('SELECT * FROM sqlite.stats.large USING statistic.correlation WITH features=\'["x","y"]\''),'statistic.correlation')
  assert.equal(large.manifest.datasets.find(d=>d.dataset_id==='samples').row_count,65537)
  const refused=await artifact('save_task_report',{task_id:large.task_id,result_id:large.result_id,request_id:'statistical-limit',title:'must fail without truncation'},413)
  assert(JSON.stringify(refused).includes('ARTIFACT_LIMIT'))
  const last=await read(large,'samples',{offset:65536,limit:1})
  assert.equal(last.rows.length,1);assert.equal(numeric(last,'row_id'),65536)
  console.log('PASS 65537-row report rejected; complete SQL snapshot remains readable')

  const tree=await result(await execute('SELECT * FROM sqlite.stats.members USING explore.decisiontree WITH features=\'["x"]\', target=\'y\', task=\'regression\', evaluation=\'fit\', max_depth=1'),'explore.decisiontree')
  const selected=await call('tasks/results/select',{task_id:tree.task_id,result_id:tree.result_id,dataset_id:'primary',view_id:'tree',row_indices:[0],offset:5000,limit:1})
  assert.equal(selected.total_rows,5001);assert.equal(numeric(selected,'row_id'),5000)
  assert.equal(tree.manifest.datasets.find(d=>d.dataset_id==='primary').row_count,5001)
  assert.equal(tree.manifest.datasets.find(d=>d.dataset_id==='display_primary').row_count,5000)
  console.log('PASS 5001 full tree members survive display sampling')

  const cancelled=await call('tasks/batch/execute',{sql_text:'SELECT * FROM sqlite.stats.large USING statistic.basic WITH features=\'["x","y"]\'',mode:'async'})
  let child
  await until(async()=>{
    const children=(await readFile('/proc/'+process.env.RESULT_WORKER_PID+'/task/'+process.env.RESULT_WORKER_PID+'/children','utf8')).trim().split(/\s+/).filter(Boolean)
    for(const pid of children) {
      try {if((await readFile('/proc/'+pid+'/cmdline','utf8')).includes('flowsql.statistical_child')){child=pid;return true}}
      catch(error){if(error.code!=='ENOENT')throw error}
    }
    return false
  },'owned production child')
  const start=performance.now()
  const healthStart=performance.now()
  assert.equal((await fetch(process.env.RESULT_WORKER_URL+'/operators/python/health')).status,200)
  const health_ms=performance.now()-healthStart;assert(health_ms<500)
  await call('tasks/cancel',{task_id:cancelled.task_id})
  let cancelledDetail
  await until(async()=>{
    let exists=true;try{await access('/proc/'+child)}catch(error){if(error.code==='ENOENT')exists=false;else throw error}
    cancelledDetail=await call('tasks/result',{task_id:cancelled.task_id})
    return !exists&&cancelledDetail.status==='cancelled'
  },'SQL child cancelled and reaped',2)
  assert.equal(cancelledDetail.results?.length||0,0)
  await writeFile(evidence+'/sql-cancellation.json',JSON.stringify({child,seconds:(performance.now()-start)/1000,health_ms,status:cancelledDetail.status},null,2))
  console.log('PASS actual Scheduler/Bridge/Worker SQL cancellation and reaping')
  await call('operators/deactivate',{name:'explore.pca'})
  await writeFile(evidence+'/restart-state.json',JSON.stringify({first,original,reports:[reports[0]],large,tree},null,2))
}

async function restarted(base,evidence) {
  const {call,execute,result,read,artifact}=client(base)
  const state=JSON.parse(await readFile(evidence+'/restart-state.json','utf8'))
  assert.deepEqual((await read(state.first)).rows,state.original.rows)
  assert.deepEqual((await read(state.reports[0])).rows,state.reports[0].primary)
  const current=await result(await execute('SELECT * FROM sqlite.stats.basic USING statistic.basic WITH features=\'["x"]\''),'statistic.basic')
  assert.equal(numeric(await read(current),'mean'),7)
  const report=await artifact('get_report',{report_id:state.reports[0].report_id})
  let copied
  for(const id of report.evidence_ids){const data=await artifact('get_evidence',{evidence_id:id,limit:1000});if(data.basis.dataset_id==='primary')copied=data}
  assert.deepEqual(copied.rows,state.reports[0].primary)
  const last=await read(state.large,'samples',{offset:65536,limit:1})
  assert.equal(numeric(last,'row_id'),65536)
  const selected=await client(base).call('tasks/results/select',{task_id:state.tree.task_id,result_id:state.tree.result_id,dataset_id:'primary',view_id:'tree',row_indices:[0],offset:5000,limit:1})
  assert.equal(selected.total_rows,5001)
  const pca=await call('operators/detail',{name:'explore.pca'})
  assert.equal(pca.active,0);assert.equal(pca.editable,0)
  await call('operators/activate',{name:'explore.pca'})
  await result(await execute('SELECT * FROM sqlite.stats.pca USING explore.pca WITH features=\'["x","y","z"]\', n_components=2'),'explore.pca')
  await writeFile(evidence+'/restart-passed.json',JSON.stringify({old_histogram_lower:22,new_source_mean:7,full_members:5001,large_last_row:65536,disabled_builtin_preserved:true,status:'passed'},null,2))
  console.log('PASS actual host/Worker restart, replaced source and immutable historical snapshots/reports')
}
if(process.argv[1]===fileURLToPath(import.meta.url))await restarted(...process.argv.slice(2))
