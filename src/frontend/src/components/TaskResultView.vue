<template>
  <section class="task-result-view" aria-label="分析结果" :data-result-id="manifest?.result_id" :data-producer="manifest?.producer">
    <UiFeedback v-if="resultState === 'unavailable'" message="执行节点暂不可用，结果引用已保留；节点恢复后可重试读取。" title="执行节点暂不可用" tone="warning" :retry="load" />
    <el-empty v-if="!results.length" description="此任务没有已保存的数据结果" />
    <template v-else>
      <div class="result-toolbar">
        <div class="result-tabs" role="tablist" aria-label="结果视图">
          <button v-for="item in tabs" :key="item.name" type="button" role="tab" :aria-selected="tab === item.name"
            :class="{ active: tab === item.name }" @click="tab = item.name">{{ item.label }}</button>
        </div>
        <div class="result-actions">
          <ResultSemanticPanel v-if="manifest?.context.sources && manifest?.context.fields" ref="semanticReader" :context="manifest.context" />
          <el-select v-if="results.length > 1" v-model="resultId" aria-label="语句与阶段" class="result-picker" size="small">
            <el-option v-for="r in results" :key="r.result_id" :value="r.result_id" :label="resultLabel(r)" />
          </el-select>
          <template v-if="manifest">
            <UiDetails title="计算与执行依据"><h4>计算依据</h4><pre>{{ prettyJson(manifest.basis) }}</pre><h4>执行说明</h4><pre>{{ prettyJson(manifest.context) }}</pre></UiDetails>
            <el-popover trigger="click" placement="bottom-end" :width="340">
              <template #reference>
                <el-button link size="small" aria-label="结果详情"><el-icon><InfoFilled /></el-icon>详情</el-button>
              </template>
              <div class="result-details">
                <strong>结果详情</strong>
                <dl>
                  <dt>结果</dt><dd>{{ manifest.basis.description || manifest.producer }}</dd>
                  <dt>语句 / 阶段</dt><dd>{{ manifest.statement_index + 1 }} / {{ manifest.stage_index + 1 }}</dd>
                  <dt>生产者</dt><dd>{{ manifest.producer }}</dd>
                  <dt>状态</dt><dd>{{ { ready: '可读取', expired: '已到期', unavailable: '不可用' }[manifest.state] }}</dd>
                  <dt>计算范围</dt><dd>{{ manifest.basis.scope }}</dd>
                  <dt>到期时间</dt><dd>{{ new Date(manifest.expires_at_ms).toLocaleString() }}</dd>
                </dl>
              </div>
            </el-popover>
            <el-button link size="small" :loading="saving" :disabled="manifest.state !== 'ready'" @click="saveReport"
              :title="manifest.views.length ? '保存分析图表、数据和说明' : '保存结果数据和执行说明'">
              <el-icon><DocumentAdd /></el-icon>{{ manifest.views.length ? '保存为报告' : '保存数据报告' }}
            </el-button>
          </template>
        </div>
      </div>
      <UiFeedback :message="error" title="结果操作未完成" :retry="errorRetry" />
      <p v-if="savedReport" class="saved-report">报告已保存 · 修订 {{ savedReport.revision }}
        <a href="/diagnosis/" target="_blank" rel="noopener">查看报告</a><UiDetails title="已保存报告信息"><pre>{{ prettyJson(savedReport) }}</pre></UiDetails></p>
      <template v-if="manifest?.state === 'ready'">
        <div v-if="tab === 'chart'" class="chart-panel">
          <UiFeedback :message="chartError" title="图表暂不可用" :retry="renderChart" />
          <div class="chart-config">
            <el-select v-if="manifest.views.length > 1" v-model="viewId" aria-label="选择图表" class="preset-picker" size="small">
              <el-option v-for="v in manifest.views" :key="v.view_id" :value="v.view_id" :label="v.title || v.view_id" />
            </el-select>
            <template v-if="!manifest.views.length">
              <label v-if="manifest.datasets.length > 1">数据集
                <el-select v-model="chartDatasetId" aria-label="图表数据集" size="small">
                  <el-option v-for="d in manifest.datasets" :key="d.dataset_id" :value="d.dataset_id" :label="datasetLabel(d)" />
                </el-select>
              </label>
              <label>图表
                <el-select v-model="queryChart.kind" aria-label="图表类型" size="small">
                  <el-option label="柱状图" value="bar" /><el-option label="折线图" value="line" /><el-option label="散点图" value="scatter" />
                </el-select>
              </label>
              <label>横轴
                <el-select v-model="queryChart.x" aria-label="横轴字段" size="small" :disabled="!horizontalFields.length">
                  <el-option v-for="f in horizontalFields" :key="f.field_id" :value="f.field_id" :label="fieldLabel(f)" />
                </el-select>
              </label>
              <label>纵轴
                <el-select v-model="queryChart.y" aria-label="纵轴字段" size="small" :disabled="!numericFields.length">
                  <el-option v-for="f in numericFields" :key="f.field_id" :value="f.field_id" :label="fieldLabel(f)" />
                </el-select>
              </label>
            </template>
          </div>
          <UiDetails v-if="currentView?.description" title="图表说明">{{ currentView.description }}</UiDetails>
          <el-empty v-if="!currentView" description="此结果没有数值字段，可在数据页查看。" />
          <div v-else ref="chartHost" class="task-chart-host" />
        </div>
        <template v-if="tab === 'data' || selection">
          <div class="data-toolbar">
            <el-select v-if="manifest.datasets.length > 1" v-model="datasetId" aria-label="选择数据集" size="small" @change="clearSelection">
              <el-option v-for="d in manifest.datasets" :key="d.dataset_id" :value="d.dataset_id" :label="datasetLabel(d)" />
            </el-select>
            <span class="row-count">{{ page.total_rows ?? '—' }} 行 · {{ page.fields?.length ?? '—' }} 列</span>
            <span v-if="selection" class="selection-label">已选择 {{ selection.row_indices.length }} 个图形记录
              <el-button link size="small" @click="clearSelection">清除选区</el-button></span>
          </div>
          <el-table v-loading="readingPage" :empty-text="error ? '数据尚未读取' : '暂无数据'" :data="page.rows || []" border max-height="440" aria-label="结果数据">
            <el-table-column v-for="(field,index) in page.fields || []" :key="field.field_id" :label="field.name || field.field_id" min-width="130">
              <template #header><span>{{ field.name || field.field_id }}</span><el-button v-if="datasetId === 'primary' && manifest.context.fields?.some(f => f.output_index === index)" link :aria-label="`${field.name || field.field_id} 第${index + 1}列说明`" @click="semanticReader.open(index)"><el-icon><InfoFilled /></el-icon></el-button></template>
              <template #default="scope">{{ formatCell(scope.row[index]) }}</template>
            </el-table-column>
          </el-table>
          <el-pagination v-if="page.total_rows > 100" v-model:current-page="pageNumber" :page-size="100" :total="page.total_rows" layout="prev, pager, next, total" @current-change="loadPage" />
        </template>
      </template>
    </template>
  </section>
</template>
<script setup>
import { ref, shallowRef, reactive, computed, watch, nextTick, onBeforeUnmount } from 'vue'
import { InfoFilled, DocumentAdd } from '@element-plus/icons-vue'
import { createQueryChart, readResultPage } from '../utils/taskResult.js'
import { parseJson, prettyJson } from '../utils/dataSemantics.js'
import { renderBlock, formatCell } from '../../../artifacts/src/component.js'
import UiDetails from './UiDetails.vue'
import UiFeedback from './UiFeedback.vue'
import ResultSemanticPanel from './ResultSemanticPanel.vue'
import { ElMessageBox } from 'element-plus'
const props = defineProps({ taskId: String, results: { type: Array, default: () => [] }, resultState: String })
const resultId = ref(''), datasetId = ref('primary'), viewId = ref(''), tab = ref('data')
const manifest = ref(null), error = ref(''), chartError = ref(''), page = ref({}), pageNumber = ref(1), selection = ref(null), chartHost = ref(null)
const saving = ref(false), savedReport = ref(null), readingPage = ref(false), errorRetry = shallowRef(null)
const semanticReader = ref(null)
let reportRequest = null
let lease = null, controller = null, generation = 0, chartGeneration = 0, pageGeneration = 0
const tabs = [{ name: 'data', label: '数据' }, { name: 'chart', label: '图表' }]
const chartDatasetId = ref('primary'), queryChart = reactive({ kind: 'bar', x: '', y: '' })
const chartDataset = computed(() => manifest.value?.datasets.find(d => d.dataset_id === chartDatasetId.value))
const numericFields = computed(() => chartDataset.value?.fields.filter(f => f.logical_type === 'number') || [])
const horizontalFields = computed(() => queryChart.kind === 'scatter' ? numericFields.value : chartDataset.value?.fields || [])
const currentView = computed(() => !manifest.value ? null : manifest.value.views.length
  ? manifest.value.views.find(v => v.view_id === viewId.value)
  : chartDataset.value ? createQueryChart(chartDataset.value, queryChart) : null)
const resultLabel = result => `语句 ${result.statement_index + 1} · ${result.producer === 'sql.final' ? '查询结果' : `阶段 ${result.stage_index + 1} · ${result.producer}`}`
const datasetLabel = dataset => dataset.dataset_id === 'primary' ? '主结果' : dataset.dataset_id
function fieldLabel(field) {
  const fields = chartDataset.value.fields
  return fields.filter(f => f.name === field.name).length > 1
    ? `${field.name || '未命名'}（第 ${fields.indexOf(field) + 1} 列）` : field.name || field.field_id
}
function configureQueryChart() {
  if (!chartDataset.value) return
  const view = createQueryChart(chartDataset.value, queryChart)
  queryChart.x = view?.mapping.x || ''; queryChart.y = view?.mapping.y || ''
}
async function call(operation, args, identity = { task_id: props.taskId, result_id: resultId.value }) {
  const response = await fetch('/api/tasks/results/' + operation, { method: 'POST', headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify({ ...identity, ...args }), cache: 'no-store' })
  const body = parseJson(await response.text())
  if (!response.ok || body.error) throw Object.assign(Error(typeof body.error === 'string' ? body.error : body.error?.message || `读取失败 (${response.status})`), { code: body.error?.code })
  return body
}
async function release(old = lease) {
  if (!old) return
  if (old === lease) lease = null
  try { await fetch('/api/tasks/results/lease', { method: 'POST', headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify({ ...old, action: 'release' }), keepalive: true }) } catch (e) { console.error('结果读取租约释放失败', e.message) }
}
async function load() {
  const own = ++generation
  ++chartGeneration; ++pageGeneration
  const identity = { task_id: props.taskId, result_id: resultId.value }
  controller?.dispose(); controller = null
  await release()
  if (own !== generation) return
  manifest.value = null; selection.value = null; error.value = ''; chartError.value = ''; page.value = {}; pageNumber.value = 1
  savedReport.value = null
  if (!resultId.value) return
  try {
    const result = await call('describe', {}, identity)
    if (own !== generation) return
    manifest.value = result
    if (result.state !== 'ready') throw Error(result.state === 'expired' ? '结果已到期' : '结果不可用')
    const acquired = await call('lease', { action: 'acquire', ttl_ms: 300000 }, identity)
    const acquiredLease = { ...identity, lease_id: acquired.lease_id }
    if (own !== generation) { await release(acquiredLease); return }
    lease = acquiredLease
    datasetId.value = result.datasets[0].dataset_id
    chartDatasetId.value = datasetId.value; queryChart.kind = 'bar'; queryChart.x = ''; queryChart.y = ''; configureQueryChart()
    viewId.value = result.views[0]?.view_id || ''
    tab.value = result.views.length ? 'chart' : 'data'
    await loadPage(); await renderChart()
  } catch (e) { if (own === generation) { error.value = e.message; errorRetry.value = load } }
}
async function loadPage() {
  if (!manifest.value || !lease) return
  const own = generation, pageOwn = ++pageGeneration
  const identity = { task_id: props.taskId, result_id: resultId.value }, operation = selection.value ? 'select' : 'read'
  readingPage.value = true
  if (errorRetry.value === loadPage) error.value = ''
  try {
    const body = await readResultPage(args => call(operation, args, identity), { dataset_id: datasetId.value,
      lease_id: lease.lease_id, offset: (pageNumber.value - 1) * 100, limit: 100, ...selection.value })
    if (own === generation && pageOwn === pageGeneration) page.value = body
  } catch (e) { if (own === generation && pageOwn === pageGeneration) { error.value = e.message; errorRetry.value = loadPage } }
  finally { if (own === generation && pageOwn === pageGeneration) readingPage.value = false }
}
async function renderChart() {
  const chartOwn = ++chartGeneration
  chartError.value = ''
  controller?.dispose(); controller = null
  if (tab.value !== 'chart' || !currentView.value || !lease) return
  const own = generation, view = currentView.value, identity = { task_id: props.taskId, result_id: resultId.value }
  await nextTick()
  if (own !== generation || chartOwn !== chartGeneration || !chartHost.value) return
  chartHost.value.replaceChildren()
  try {
    if (view.kind === 'text') {
      controller = renderBlock(chartHost.value, { ...view, text: view.description || view.title }, null); return
    }
    const dataset = manifest.value.datasets.find(d => d.dataset_id === view.dataset_id)
    if (dataset.row_count > 5000) throw Error('此图表超过 5,000 行展示预算，请由算子发布带采样依据的独立展示表；完整结果可在数据页分页读取。')
    const rows = [], indices = []; let offset = 0, fields = []
    do {
      const body = await readResultPage(args => call('read', args, identity), { dataset_id: view.dataset_id, lease_id: lease.lease_id, offset, limit: 1000 })
      if (own !== generation || chartOwn !== chartGeneration) return
      rows.push(...body.rows); indices.push(...body.row_indices); fields = body.fields; offset += body.rows.length
      if (!body.has_more) break
    } while (offset < 5000)
    const evidence = { evidence_kind: 'data', fields, rows, basis: manifest.value.basis }
    controller = renderBlock(chartHost.value, { ...view, block_id: view.view_id }, evidence, { showDataTable: false, onSelection: async chosen => {
      const mapping = view.selection
      selection.value = { row_indices: chosen.rows.map(i => indices[i]), ...(mapping ? { view_id: view.view_id } : {}) }
      datasetId.value = mapping?.dataset_id || view.dataset_id; pageNumber.value = 1; await loadPage()
    } })
  } catch (e) { if (own === generation && chartOwn === chartGeneration) chartError.value = e.message }
}
function clearSelection() { selection.value = null; pageNumber.value = 1; loadPage() }
async function saveReport() {
  let answer
  try { answer = await ElMessageBox.prompt('报告使用智能诊断当前登录身份保存。', manifest.value.views.length ? '保存为报告' : '保存数据报告', {
    confirmButtonText: '保存', cancelButtonText: '取消',
    inputValue: reportRequest?.result_id === resultId.value ? reportRequest.title : manifest.value.producer, inputValidator: value => !!value?.trim() && value.length <= 200 || '请输入不超过200字的标题'
  }) } catch { return }
  const title = answer.value.trim()
  if (!reportRequest || reportRequest.result_id !== resultId.value || reportRequest.title !== title)
    reportRequest = { task_id: props.taskId, result_id: resultId.value, request_id: crypto.randomUUID(), title }
  saving.value = true; error.value = ''
  try {
    const response = await fetch('/api/tasks/results/save-report', { method: 'POST', headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify(reportRequest), credentials: 'same-origin' })
    const body = await response.json()
    if (!response.ok) throw Error(response.status === 401 || response.status === 403 || body.error?.code === 'UNSUPPORTED_OPERATION'
      ? '请先在智能诊断登录，并确认当前身份有报告写入权限。' : body.error?.message || '报告保存失败')
    savedReport.value = body
  } catch (e) { error.value = e.message; errorRetry.value = saveReport } finally { saving.value = false }
}
watch(() => props.results, values => { if (!values.some(r => r.result_id === resultId.value)) resultId.value = values[0]?.result_id || '' }, { immediate: true })
watch(resultId, load, { immediate: true })
watch(() => props.taskId, load)
watch([chartDatasetId, () => queryChart.kind], configureQueryChart)
watch(currentView, clearSelection)
watch([currentView, tab], renderChart)
onBeforeUnmount(() => { ++generation; ++chartGeneration; ++pageGeneration; controller?.dispose(); release() })
</script>
<style scoped>
.task-result-view { margin-top: 8px; min-width: 0; }
.result-toolbar { display: flex; align-items: center; justify-content: space-between; flex-wrap: wrap; gap: 8px 24px; border-bottom: 1px solid var(--el-border-color-light); margin-bottom: 14px; }
.result-tabs { display: flex; align-self: stretch; gap: 24px; }
.result-tabs button { appearance: none; border: 0; border-bottom: 2px solid transparent; border-radius: 0; padding: 12px 0; background: transparent; color: var(--el-text-color-regular); font: inherit; font-size: 14px; cursor: pointer; }
.result-tabs button:hover, .result-tabs button.active { color: var(--el-color-primary); }
.result-tabs button.active { border-bottom-color: var(--el-color-primary); font-weight: 600; }
.result-tabs button:focus-visible { outline: 2px solid var(--el-color-primary); outline-offset: 3px; }
.result-actions { display: flex; align-items: center; justify-content: flex-end; flex-wrap: wrap; gap: 14px; padding: 6px 0; }
.result-actions .el-button + .el-button { margin-left: 0; }
.result-actions .el-icon { margin-right: 4px; }
.result-picker { width: 280px; }
.result-details dl { display: grid; grid-template-columns: 76px minmax(0, 1fr); gap: 10px 12px; margin: 16px 0 0; font-size: 13px; }
.result-details dt { color: var(--el-text-color-secondary); }
.result-details dd { margin: 0; overflow-wrap: anywhere; }
.data-toolbar { display: flex; align-items: center; flex-wrap: wrap; gap: 12px; margin: 12px 0; font-size: 13px; }
.data-toolbar .el-select { width: 220px; }
.row-count, .chart-caption { color: var(--el-text-color-secondary); }
.selection-label { color: var(--el-color-primary); }
.chart-config { display: flex; align-items: center; flex-wrap: wrap; gap: 12px 20px; margin: 16px 0 8px; }
.chart-config label { display: flex; align-items: center; gap: 8px; color: var(--el-text-color-secondary); font-size: 13px; }
.chart-config .el-select { width: 170px; }
.chart-config .preset-picker { width: 260px; }
.chart-caption { margin: 10px 0; font-size: 12px; }
.task-chart-host { min-width: 0; }
.task-chart-host :deep(h2) { font-size: 15px; font-weight: 600; margin: 16px 0 10px; }
.task-chart-host :deep(h2:has(~ .artifact-chart)), .task-chart-host :deep(.scope-note) { display: none; }
.task-chart-host :deep(.artifact-chart) { height: 420px; width: 100%; position: relative; }
.task-chart-host :deep(.chart-controls) { display: flex; flex-wrap: wrap; gap: 12px; padding: 8px; }
.task-chart-host :deep(button), .task-chart-host :deep(input), .task-chart-host :deep(select) { font: inherit; font-size: 14px; color: var(--el-text-color-regular); background: var(--el-fill-color-blank); border: 1px solid var(--el-border-color); border-radius: 6px; min-height: 32px; padding: 4px 8px; }
.task-chart-host :deep(button) { cursor: pointer; }
.task-chart-host :deep(button:hover) { color: var(--el-color-primary); border-color: var(--el-color-primary); }
.task-chart-host :deep(.table-controls) { display: flex; flex-wrap: wrap; gap: 8px; align-items: center; margin-bottom: 12px; }
.task-chart-host :deep(table) { width: 100%; border-collapse: collapse; font-size: 13px; }
.task-chart-host :deep(th), .task-chart-host :deep(td) { padding: 8px 12px; text-align: left; border: 1px solid var(--el-border-color-light); }
.task-chart-host :deep(.brush-overlay) { position: absolute; inset: 0; cursor: crosshair; }
.task-chart-host :deep(.brush-rectangle) { position: absolute; border: 1px solid #3185c4; background: #3185c422; }
.saved-report { font-size: 13px; color: var(--el-text-color-regular); }
pre { white-space: pre-wrap; overflow-wrap: anywhere; max-height: 440px; overflow: auto; }
.el-pagination { margin-top: 12px; justify-content: flex-end; }
@media (max-width: 760px) {
  .result-toolbar { gap: 0; }
  .result-actions { width: 100%; justify-content: flex-start; }
  .result-picker { flex: 1; min-width: 180px; max-width: 100%; }
  .chart-config { gap: 10px; }
  .chart-config label { width: 100%; }
  .chart-config label .el-select { flex: 1; }
  .result-details dl { gap: 8px; }
}
</style>
