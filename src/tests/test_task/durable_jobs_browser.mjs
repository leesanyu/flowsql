import assert from 'node:assert/strict'
import { writeFile } from 'node:fs/promises'
import path from 'node:path'
import { DatabaseSync } from 'node:sqlite'
import { openBrowser } from '../test_visualization/browser_support.mjs'

const [base, evidence, taskStorePath, phase] = process.argv.slice(2)
const browser = await openBrowser(base)
const { send, evaluate, wait, pause } = browser
const sql15 = 'SELECT * FROM ring.durable_input USING builtin.count_window_stream WITH flush_interval_ms=15000 INTO dataframe.durable_output'
const sql60 = sql15.replace('15000', '60000')
const api = async (operation, body = {}) => {
  const response = await fetch(base + '/api/tasks/jobs/' + operation, { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(body) })
  const data = await response.json()
  assert.equal(response.status, 200, JSON.stringify(data))
  return data
}
const click = async (label, scope = 'document') => {
  const expression = `(()=>{const root=${scope};if(!root)return false;return [...root.querySelectorAll('button')].some(e=>e.textContent.trim()===${JSON.stringify(label)} && e.getBoundingClientRect().width && !e.disabled)})()`
  await wait(() => evaluate(expression), 'button ' + label)
  return evaluate(`(()=>{const e=[...${scope}.querySelectorAll('button')].find(e=>e.textContent.trim()===${JSON.stringify(label)} && e.getBoundingClientRect().width && !e.disabled);e.click();return true})()`)
}
const input = (selector, value) => evaluate(`(()=>{const e=document.querySelector(${JSON.stringify(selector)});if(!e)throw Error(${JSON.stringify(selector)});e.value=${JSON.stringify(value)};e.dispatchEvent(new Event('input',{bubbles:true}));return true})()`)
const dialog = `document.querySelector('.el-dialog:not([style*="display: none"])')`
const screenshot = async name => {
  await pause(250)
  const { data } = await send('Page.captureScreenshot', { format: 'png', captureBeyondViewport: false })
  await writeFile(path.join(evidence, name + '.png'), Buffer.from(data, 'base64'))
}
const navigate = async page => {
  await send('Page.navigate', { url: base + page })
  await wait(() => evaluate(`document.querySelector('h1')?.textContent==='SQL 工作台'`), page)
}
const sheet = async name => {
  await evaluate(`document.getElementById('tab-${name}').click()`)
  await wait(() => evaluate(`document.getElementById('tab-${name}').getAttribute('aria-selected')==='true'`), 'sheet ' + name)
}
const clearSearch = async label => {
  await evaluate(`document.querySelector('input[aria-label="${label}"]').focus()`)
  await wait(() => evaluate(`!!document.querySelector('input[aria-label="${label}"]').closest('.el-input').querySelector('.el-input__clear')`), 'clear ' + label)
  await evaluate(`document.querySelector('input[aria-label="${label}"]').closest('.el-input').querySelector('.el-input__clear').click()`)
}
try {
  await send('Emulation.setDeviceMetricsOverride', { width: 1440, height: 1000, deviceScaleFactor: 1, mobile: false })
  await navigate('/tasks?tab=jobs')
  if (phase) {
    const drawer = `document.querySelector('.el-drawer')`
    const find = async name => {
      await input('input[aria-label="搜索长期任务"]', name)
      await click('搜索', `document.querySelector('.jobs-toolbar')`)
      await wait(() => evaluate(`document.querySelectorAll('.jobs-table .el-table__row').length===1 && document.querySelector('.jobs-table').innerText.includes(${JSON.stringify(name)})`), name)
      await click(name)
      await wait(() => evaluate(`!!document.querySelector('.el-drawer .jobs-toolbar')`), 'opened job')
    }
    const enter = async () => {
      for (const type of ['keyDown','keyUp']) await send('Input.dispatchKeyEvent', { type, key: 'Enter', code: 'Enter', text: type === 'keyDown' ? '\r' : '', windowsVirtualKeyCode: 13 })
    }
    if (phase === 'restart') {
      await find('撤销测试')
      await wait(() => evaluate(`${drawer}.innerText.includes('等待重试')`), 'scheduled retry')
      await screenshot('retry-pending')
      await click('撤销等待', drawer)
      await wait(async () => (await api('list', { search: '撤销测试' })).items[0].desired_state === 'stopped', 'revoked')
      await evaluate(`document.querySelector('.el-drawer__close-btn').click()`)
      await pause(500)
      // Seed only this browser fixture's idle definition. Real Kafka evidence is
      // produced and verified by test_sql_stream_windows_native.
      const positions = [{ partition: 0, next_offset: 2 }, { partition: 1, next_offset: 1 }]
      const windowEvidence = {
        method: 'window_checkpoint', restored_generation: 3, actual_starts: positions, checkpoint_state: 'candidate',
        manifest: { generation: 4, source_batch: 1, output: 'confirmed', publication_id: 'a'.repeat(32),
          confirmed_rows: 1, positions: [{ partition: 0, next_offset: 3 }, positions[1]] }
      }
      const store = new DatabaseSync(taskStorePath)
      try {
        const updated = store.prepare("UPDATE durable_jobs SET evidence=? WHERE name='撤销测试' AND desired_state='stopped'").run(JSON.stringify(windowEvidence))
        assert.equal(updated.changes, 1)
      } finally { store.close() }
      await navigate('/tasks?tab=jobs')
      await find('撤销测试')
      await evaluate(`${drawer}.querySelector('[aria-label="恢复详情"]').focus()`)
      await enter()
      const windowDialog = "document.querySelector('.ui-detail-dialog')"
      await wait(() => evaluate(`${windowDialog}?.innerText.includes('窗口检查点续算')`), 'window details')
      const body = await evaluate(`${windowDialog}.innerText`)
      for (const expected of ['实际恢复代次', '分区 0 从 2 开始', '第 4 代', '提交待核实', '已确认 1 行', 'a'.repeat(32)]) assert.ok(body.includes(expected), expected)
      assert.ok(!body.includes('已发布检查点'))
      for (const theme of ['light','dark']) {
        await evaluate(`document.documentElement.classList.toggle('dark',${theme==='dark'})`)
        for (const width of [1440,390]) {
          await send('Emulation.setDeviceMetricsOverride', { width, height: width===390?844:1000, deviceScaleFactor:1, mobile:false })
          await screenshot(`window-${theme}-${width}`)
          assert.ok(await evaluate(`${windowDialog}.scrollWidth <= innerWidth && document.querySelector('.job-recovery').scrollWidth <= innerWidth`))
        }
      }
      await evaluate(`${windowDialog}.querySelector('.el-dialog__headerbtn').click()`)
      await wait(() => evaluate(`!${windowDialog}?.offsetWidth`), 'window dialog closed')
      await evaluate(`document.querySelector('.el-drawer__close-btn').click()`)
      await send('Emulation.setDeviceMetricsOverride', { width:1440,height:1000,deviceScaleFactor:1,mobile:false })
      await evaluate("document.documentElement.classList.remove('dark')")
      await pause(500)
      await find('重启验证')
      await click('重新运行', drawer)
      await wait(() => evaluate(`document.querySelector('.el-message-box')?.innerText.includes('已经核对')`), 'risk prompt')
      await screenshot('risk-confirmation')
      await click('返回', `document.querySelector('.el-message-box')`)
      await pause(350)
      const original = (await api('list', { search: '重启验证' })).items[0]
      assert.equal((await api('runs', { job_id: original.job_id })).total, 1)
      await click('重新运行', drawer)
      await click('确认重新运行', `document.querySelector('.el-message-box')`)
      await wait(async () => (await api('runs', { job_id: original.job_id })).total === 2, 'acknowledged rerun')
      const resumed = (await api('runs', { job_id: original.job_id })).items[0]
      assert.equal(resumed.previous_task_id, original.recovery.task_id)
      assert.equal(resumed.trigger, 'manual')
      await click('停止', drawer)
    } else {
      await find('采集')
      await wait(() => evaluate(`${drawer}.innerText.includes('重启自启') && ${drawer}.querySelectorAll('.el-table__row').length===2`), 'headless recovery')
      await pause(400)
      await evaluate(`${drawer}.querySelector('[aria-label="恢复详情"]').focus()`)
      assert.equal(await evaluate(`document.activeElement.getAttribute('aria-label')`), '恢复详情')
      await enter()
      await wait(() => evaluate(`document.querySelector('.ui-detail-dialog')?.innerText.includes('可能缺口')`), 'keyboard recovery details')
      const job = (await api('list', { search: '采集' })).items[0]
      assert.equal(job.state, 'running')
      const details = await evaluate(`document.querySelector('.ui-detail-dialog').innerText`)
      assert.ok(details.includes(job.recovery.evidence.run_id) && details.includes(job.recovery.evidence.previous_run_id))
      for (const [theme,width,height] of [['light',1440,1000],['dark',390,844]]) {
        await evaluate(`document.documentElement.classList.toggle('dark',${theme==='dark'})`)
        await send('Emulation.setDeviceMetricsOverride', { width,height,deviceScaleFactor:1,mobile:false })
        await screenshot(`recovery-${theme}-${width}`)
        assert.ok(await evaluate(`document.querySelector('.ui-detail-dialog').scrollWidth<=innerWidth`))
      }
    }
    assert.deepEqual(browser.exceptions, [])
    console.log('PASS recovery browser',phase)
  } else {
  assert.equal(await evaluate(`[...document.querySelectorAll('.app-nav .el-menu-item')].some(e=>e.textContent.trim()==='长期任务')`), false)
  assert.equal(await evaluate(`document.getElementById('tab-jobs').getAttribute('aria-selected')`), 'true')
  assert.equal(await evaluate(`[...document.querySelectorAll('button')].find(e=>e.textContent.trim()==='保存为长期任务').disabled`), true)
  await wait(() => evaluate(`document.body.textContent.includes('暂无长期任务')`), 'empty list')
  await screenshot('empty-light-desktop')
  await navigate('/tasks')
  await input('.sql-textarea textarea', sql15)
  await click('保存为长期任务')
  await wait(() => evaluate(`!!document.querySelector('input[aria-label="长期任务名称"]')`), 'save dialog')
  await input('input[aria-label="长期任务名称"]', '出口流量监控')
  await evaluate(`document.querySelector('[aria-label="服务重启后自动启动"]').click()`)
  await evaluate(`document.querySelector('[aria-label="启用故障重试"]').click()`)
  await wait(() => evaluate(`!!document.querySelector('[aria-label="重试间隔秒数"]')`), 'retry controls')
  await screenshot('policy-editor')
  const lockedStore = new DatabaseSync(taskStorePath)
  lockedStore.exec('BEGIN IMMEDIATE')
  try {
    await click('保存', dialog)
    await wait(() => evaluate(`document.body.textContent.includes('任务未保存')`), 'real SQLite write failure')
  } finally {
    lockedStore.exec('ROLLBACK')
    lockedStore.close()
  }
  assert.equal(await evaluate(`document.querySelector('input[aria-label="长期任务名称"]').value`), '出口流量监控')
  assert.equal(await evaluate(`document.querySelector('textarea[aria-label="长期任务 SQL"]').value`), sql15)
  await screenshot('save-failure-preserved')
  await click('保存', dialog)
  await wait(() => evaluate(`document.getElementById('tab-jobs').getAttribute('aria-selected')==='true' && !!document.querySelector('.el-drawer')`), 'saved definition')
  assert.equal(await evaluate(`document.querySelector('.sql-textarea textarea').value`), sql15)
  const saved = (await api('list')).items[0]
  assert.equal(saved.state, 'never_started')
  assert.ok(saved.auto_start && saved.max_retries > 0 && saved.retry_interval_s > 0)
  assert.equal((await api('runs', { job_id: saved.job_id })).total, 0)
  await click('启动', `document.querySelector('.el-drawer')`)
  await wait(async () => (await api('detail', { job_id: saved.job_id })).state === 'running', 'real Stream running')
  await click('停止', `document.querySelector('.el-drawer')`)
  await wait(async () => (await api('detail', { job_id: saved.job_id })).state === 'stopped', 'real Stream stopped')
  // Ring cancellation leaves its EOF marker; reset this isolated input through the existing channel contract.
  const reset = await fetch(base + '/api/channels/stream/reset', { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify({ type: 'ring', name: 'durable_input' }) })
  assert.equal(reset.status, 200, await reset.text())
  await click('编辑', `document.querySelector('.el-drawer')`)
  await wait(() => evaluate(`!!document.querySelector('textarea[aria-label="长期任务 SQL"]')`), 'edit dialog')
  await input('textarea[aria-label="长期任务 SQL"]', sql60)
  // A concurrent API edit produces a real optimistic revision conflict.
  await api('update', { job_id: saved.job_id, revision: 1, name: '出口流量监控', sql_text: sql15, timeout_s: 0 })
  await click('保存', dialog)
  await wait(() => evaluate(`document.body.textContent.includes('任务未保存')`), 'revision conflict shown')
  assert.equal(await evaluate(`document.querySelector('textarea[aria-label="长期任务 SQL"]').value`), sql60)
  await screenshot('revision-conflict-preserved')
  await click('取消', dialog)
  await click('编辑', `document.querySelector('.el-drawer')`)
  await wait(() => evaluate(`!!document.querySelector('textarea[aria-label="长期任务 SQL"]')`), 'reopen editor')
  await input('textarea[aria-label="长期任务 SQL"]', sql60)
  await click('保存', dialog)
  await wait(async () => (await api('detail', { job_id: saved.job_id })).revision === 3, '60-second definition saved')
  await wait(() => evaluate(`document.querySelector('.el-drawer')?.innerText.includes('修订 3') && !document.querySelector('textarea[aria-label="长期任务 SQL"]')?.getBoundingClientRect().width`), 'saved editor closed and current revision visible')
  await click('启动', `document.querySelector('.el-drawer')`)
  await wait(async () => (await api('detail', { job_id: saved.job_id })).state === 'running', 'second real Stream running')
  await click('停止', `document.querySelector('.el-drawer')`)
  await wait(async () => (await api('detail', { job_id: saved.job_id })).state === 'stopped', 'second real Stream stopped')
  await click('刷新', `document.querySelector('.el-drawer')`)
  await wait(() => evaluate(`document.querySelectorAll('.el-drawer .el-table__row').length===2`), 'two historical runs')
  const runs = await api('runs', { job_id: saved.job_id })
  assert.equal(runs.total, 2)
  assert.equal(runs.items[0].sql_text, sql60)
  assert.equal(runs.items[1].sql_text, sql15)
  assert.notEqual(runs.items[0].task_id, runs.items[1].task_id)
  await click('查看本次运行', `document.querySelector('.el-drawer')`)
  await wait(() => evaluate(`document.querySelector('.run-sql')?.textContent.includes('60000') && document.querySelector('.run-sql')?.parentElement.textContent.includes('已停止')`), 'run snapshot and current terminal state')
  await screenshot('run-snapshot-light-desktop')
  await send('Emulation.setDeviceMetricsOverride', { width: 390, height: 844, deviceScaleFactor: 1, mobile: false })
  assert.equal(await evaluate(`(()=>{const r=document.querySelector('.run-sql').closest('.el-dialog').getBoundingClientRect();return r.left>=0 && r.right<=innerWidth})()`), true)
  await screenshot('run-snapshot-light-390')
  await evaluate(`document.documentElement.classList.add('dark')`)
  const runContrast = () => evaluate(`(()=>{
    const element=document.querySelector('.run-sql'), dialog=element.closest('.el-dialog');
    const foreground=getComputedStyle(element).color, background=getComputedStyle(dialog).backgroundColor;
    const luminance=color=>color.match(/[\\d.]+/g).slice(0,3).map(Number).map(v=>{v/=255;return v<=0.04045?v/12.92:((v+0.055)/1.055)**2.4}).reduce((sum,v,i)=>sum+v*[0.2126,0.7152,0.0722][i],0);
    const a=luminance(foreground), b=luminance(background);
    return {foreground,background,darkBackground:b<0.05,ratio:(Math.max(a,b)+0.05)/(Math.min(a,b)+0.05)};
  })()`)
  const transitionColor = await runContrast()
  await wait(async () => { const color = await runContrast(); return color.darkBackground && color.ratio >= 4.5 }, 'readable dark run SQL')
  const stableColor = await runContrast()
  assert.ok(stableColor.darkBackground && stableColor.ratio >= 4.5)
  await writeFile(path.join(evidence, 'dark-run-contrast.json'), JSON.stringify({ transitionColor, stableColor }, null, 2))
  await screenshot('run-snapshot-dark-390')
  await evaluate(`document.documentElement.classList.remove('dark')`)
  await send('Emulation.setDeviceMetricsOverride', { width: 1440, height: 1000, deviceScaleFactor: 1, mobile: false })
  await send('Input.dispatchKeyEvent', { type: 'keyDown', key: 'Escape', code: 'Escape', windowsVirtualKeyCode: 27 })
  await send('Input.dispatchKeyEvent', { type: 'keyUp', key: 'Escape', code: 'Escape', windowsVirtualKeyCode: 27 })
  await pause(300)
  // Closing the run and drawer uses the component's accessible close control.
  await evaluate(`[...document.querySelectorAll('.el-dialog__headerbtn')].filter(e=>e.getBoundingClientRect().width).forEach(e=>e.click())`)
  await evaluate(`document.querySelector('.el-drawer__close-btn').click()`)
  await pause(350)
  await api('create', { name: '持续监控名称'.repeat(18), sql_text: sql15 })
  for (let i = 0; i < 21; i++) await api('create', { name: `分页长期任务 ${i}`, sql_text: sql15 })
  await click('刷新')
  const taskApi = async (operation, body) => {
    const response = await fetch(base + '/api/tasks/' + operation, { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(body) })
    assert.equal(response.status, 200, await response.clone().text())
    return response.json()
  }
  let lastHistory
  for (let i = 0; i < 25; i++) lastHistory = await taskApi('batch/execute', { sql_text: `SELECT x FROM dataframe.input WHERE x >= ${i}`, mode: 'sync' })
  await sheet('history')
  await input('input[aria-label="搜索任务历史"]', 'where x >= 0')
  await evaluate(`document.querySelector('input[aria-label="搜索任务历史"]').focus()`)
  await send('Input.dispatchKeyEvent', { type: 'keyDown', key: 'Enter', code: 'Enter', windowsVirtualKeyCode: 13 })
  await send('Input.dispatchKeyEvent', { type: 'keyUp', key: 'Enter', code: 'Enter', windowsVirtualKeyCode: 13 })
  await wait(() => evaluate(`document.querySelectorAll('.tasks-history .el-table__row').length===1 && document.querySelector('.tasks-history').textContent.includes('WHERE x >= 0')`), 'history search beyond first page')
  await input('input[aria-label="搜索任务历史"]', lastHistory.task_id)
  await click('搜索', `document.querySelector('.tasks-history')`)
  await wait(() => evaluate(`document.querySelectorAll('.tasks-history .el-table__row').length===1 && document.querySelector('.tasks-history').textContent.includes(${JSON.stringify(lastHistory.task_id)})`), 'history ID search')
  await input('input[aria-label="搜索任务历史"]', '不存在的历史记录')
  await click('搜索', `document.querySelector('.tasks-history')`)
  await wait(() => evaluate(`document.querySelector('.tasks-history').textContent.includes('未找到匹配任务')`), 'empty history search')
  await clearSearch('搜索任务历史')
  await wait(() => evaluate(`document.querySelectorAll('.tasks-history .el-table__row').length===20`), 'clear history search')
  await input('input[aria-label="搜索任务历史"]', 'where x >=')
  await click('搜索', `document.querySelector('.tasks-history')`)
  await wait(() => evaluate(`document.querySelector('.tasks-history .el-pagination').textContent.includes('25')`), 'history filtered total')
  await evaluate(`document.querySelector('.tasks-history .el-pager li:nth-child(2)').click()`)
  await wait(() => evaluate(`document.querySelectorAll('.tasks-history .el-table__row').length===5`), 'history page two')
  await evaluate(`document.getElementById('tab-history').focus()`)
  await send('Input.dispatchKeyEvent', { type: 'keyDown', key: 'ArrowRight', code: 'ArrowRight', windowsVirtualKeyCode: 39 })
  await send('Input.dispatchKeyEvent', { type: 'keyUp', key: 'ArrowRight', code: 'ArrowRight', windowsVirtualKeyCode: 39 })
  await wait(() => evaluate(`document.getElementById('tab-jobs').getAttribute('aria-selected')==='true'`), 'keyboard sheet switch')
  await input('input[aria-label="搜索长期任务"]', '分页长期任务')
  await click('搜索')
  await wait(() => evaluate(`document.querySelector('.jobs-page .el-pagination').textContent.includes('21') && document.querySelectorAll('.jobs-table .el-table__row').length===20`), 'jobs filtered total')
  await evaluate(`document.querySelector('.jobs-page .el-pager li:nth-child(2)').click()`)
  await wait(() => evaluate(`document.querySelectorAll('.jobs-table .el-table__row').length===1`), 'jobs page two')
  await sheet('history')
  assert.equal(await evaluate(`document.querySelector('input[aria-label="搜索任务历史"]').value`), 'where x >=')
  assert.equal(await evaluate(`document.querySelector('.tasks-history .el-pager .is-active').textContent.trim()`), '2')
  assert.equal(await evaluate(`document.querySelector('.sql-textarea textarea').value`), sql15)
  await sheet('jobs')
  assert.equal(await evaluate(`document.querySelector('input[aria-label="搜索长期任务"]').value`), '分页长期任务')
  assert.equal(await evaluate(`document.querySelector('.jobs-page .el-pager .is-active').textContent.trim()`), '2')
  await input('input[aria-label="搜索长期任务"]', '不存在的长期任务')
  await click('搜索')
  await wait(() => evaluate(`document.querySelector('.jobs-page').textContent.includes('未找到匹配长期任务')`), 'empty jobs search')
  await clearSearch('搜索长期任务')
  await wait(() => evaluate(`document.querySelectorAll('.jobs-table .el-table__row').length===20`), 'clear jobs search')
  await input('input[aria-label="搜索长期任务"]', '持续监控名称')
  await click('搜索')
  await wait(() => evaluate(`document.querySelectorAll('.jobs-table .el-table__row').length===1 && document.querySelector('.jobs-table').textContent.includes('持续监控名称'.repeat(18))`), 'long name in visible result')
  for (const theme of ['light', 'dark']) {
    await evaluate(`document.documentElement.classList.toggle('dark',${theme === 'dark'});localStorage.setItem('theme',${JSON.stringify(theme)})`)
    for (const [width, height] of [[1440,1000],[390,844]]) {
      await send('Emulation.setDeviceMetricsOverride', { width, height, deviceScaleFactor: 1, mobile: false })
      await screenshot(`${theme}-${width}`)
      assert.equal(await evaluate('document.documentElement.scrollWidth <= innerWidth + 1'), true, 'page width')
      await sheet('history')
      await screenshot(`history-${theme}-${width}`)
      assert.equal(await evaluate('document.documentElement.scrollWidth <= innerWidth + 1'), true, 'history page width')
      if (width === 390) {
        assert.equal(await evaluate(`(()=>{const cells=document.querySelector('.tasks-history .el-table__row').cells;return cells[cells.length-1].getBoundingClientRect().left>=cells[0].getBoundingClientRect().right})()`), true, 'history columns do not overlap')
        await evaluate(`(()=>{const wrap=document.querySelector('.tasks-history .el-table__body-wrapper .el-scrollbar__wrap');wrap.scrollLeft=wrap.scrollWidth})()`)
        await wait(() => evaluate(`(()=>{const buttons=[...document.querySelector('.tasks-history .el-table__row').cells].at(-1).querySelectorAll('button');return [...buttons].every(button=>{const r=button.getBoundingClientRect();return r.left>=0 && r.right<=innerWidth})})()`), 'history actions reachable by table scroll')
        await screenshot(`history-actions-${theme}-${width}`)
        await evaluate(`document.querySelector('.tasks-history .el-table__body-wrapper .el-scrollbar__wrap').scrollLeft=0`)
      }
      await sheet('jobs')
    }
  }
  await send('Emulation.setDeviceMetricsOverride', { width: 1440, height: 1000, deviceScaleFactor: 1, mobile: false })
  await evaluate(`document.querySelector('input[aria-label="搜索长期任务"]').focus()`)
  await send('Input.dispatchKeyEvent', { type: 'keyDown', key: 'Tab', code: 'Tab', windowsVirtualKeyCode: 9 })
  await send('Input.dispatchKeyEvent', { type: 'keyUp', key: 'Tab', code: 'Tab', windowsVirtualKeyCode: 9 })
  assert.equal(await evaluate(`document.activeElement.tagName`), 'BUTTON')
  await send('Input.dispatchKeyEvent', { type: 'keyDown', key: 'Enter', code: 'Enter', windowsVirtualKeyCode: 13 })
  await send('Input.dispatchKeyEvent', { type: 'keyUp', key: 'Enter', code: 'Enter', windowsVirtualKeyCode: 13 })
  await input('input[aria-label="搜索长期任务"]', '出口流量监控')
  await click('搜索')
  await wait(() => evaluate(`document.querySelectorAll('.jobs-table .el-table__row').length===1 && document.querySelector('.jobs-table .el-table__row').textContent.includes('出口流量监控') && !document.querySelector('.jobs-table .el-loading-mask')`), 'target search loaded')
  await click('更多')
  await wait(() => evaluate(`document.body.textContent.includes('删除定义')`), 'delete menu')
  await evaluate(`[...document.querySelectorAll('.el-dropdown-menu__item')].find(e=>e.textContent.trim()==='删除定义').click()`)
  await wait(() => evaluate(`!!document.querySelector('.el-message-box')`), 'delete confirmation')
  assert.equal(await evaluate(`document.querySelector('.el-message-box').textContent.includes('历史和已发布结果仍然保留')`), true)
  assert.equal(await evaluate(`document.querySelector('.el-message-box').textContent.includes('出口流量监控')`), true)
  await screenshot('delete-confirmation')
  await click('删除定义', `document.querySelector('.el-message-box')`)
  await wait(async () => (await api('list', { search: '出口流量监控' })).total === 0, 'definition deleted')
  assert.equal((await api('runs', { job_id: saved.job_id })).total, 2)
  await evaluate(`(()=>{const original=XMLHttpRequest.prototype.send;XMLHttpRequest.prototype.send=function(...args){XMLHttpRequest.prototype.send=original;setTimeout(()=>original.apply(this,args),1200)};return true})()`)
  await click('刷新')
  await wait(() => evaluate(`!!document.querySelector('.jobs-table .el-loading-mask')`), 'loading state')
  await screenshot('loading')
  await wait(() => evaluate(`!document.querySelector('.jobs-table .el-loading-mask')`), 'loading completes')
  // A failed list read must replace the empty/list content and keep a discoverable retry.
  await evaluate(`(()=>{const original=XMLHttpRequest.prototype.open;XMLHttpRequest.prototype.open=function(method,url,...rest){if(String(url).endsWith('/tasks/jobs/list')){XMLHttpRequest.prototype.open=original;url='/api/tasks/jobs/invalid-fixture'}return original.call(this,method,url,...rest)};return true})()`)
  await click('刷新')
  await wait(() => evaluate(`document.body.textContent.includes('长期任务读取失败')`), 'read failure')
  await screenshot('read-failure')
  await click('重试')
  await wait(() => evaluate(`!document.body.textContent.includes('长期任务读取失败')`), 'read retry')
  assert.equal(browser.exceptions.length, 0, JSON.stringify(browser.exceptions))
  await sheet('history')
  // The active editor result must still update when its task is excluded by the history search.
  await input('input[aria-label="搜索任务历史"]', '没有匹配的执行记录')
  await click('搜索', `document.querySelector('.tasks-history')`)
  await input('.sql-textarea textarea', 'SELECT x FROM dataframe.input')
  await evaluate(`document.querySelector('.el-radio-button:last-child input').click()`)
  await click('执行')
  await wait(() => evaluate(`document.querySelector('.result-section .row-count')?.textContent.includes('2 行')`), 'async result outside filtered history')
  await evaluate(`(()=>{const original=XMLHttpRequest.prototype.open;XMLHttpRequest.prototype.open=function(method,url,...rest){if(String(url).endsWith('/tasks/list')){XMLHttpRequest.prototype.open=original;url='/api/tasks/invalid-fixture'}return original.call(this,method,url,...rest)};return true})()`)
  await evaluate(`document.querySelector('button[aria-label="刷新任务历史"]').click()`)
  await wait(() => evaluate(`document.querySelector('.tasks-history').textContent.includes('任务状态读取未完成')`), 'history read failure')
  await screenshot('history-read-failure')
  await click('重试', `document.querySelector('.tasks-history')`)
  await wait(() => evaluate(`!document.querySelector('.tasks-history').textContent.includes('任务状态读取未完成')`), 'history read retry')
  assert.equal(browser.exceptions.length, 0, JSON.stringify(browser.exceptions))
  console.log('PASS combined tabs, independent search/pagination/context, filtered async result, lifecycle, themes/widths/keyboard and both read retries')
  }
} catch (error) {
  await screenshot('failure')
  await writeFile(path.join(evidence, 'failure.json'), JSON.stringify({ jobs: await api('list'), text: await evaluate('document.body.innerText') }, null, 2))
  throw error
} finally { await browser.close() }
