<template>
  <section class="jobs-page">
    <div class="jobs-toolbar">
      <el-input v-model="search" clearable placeholder="搜索名称" aria-label="搜索长期任务" @keyup.enter="searchJobs" @clear="searchJobs" />
      <el-button @click="searchJobs">搜索</el-button>
      <el-button :loading="loading" @click="load()">刷新</el-button>
      <UiFeedback v-if="!drawer" :message="operationError" title="任务操作未完成" />
    </div>
    <UiFeedback v-if="loadError" :message="loadError" title="长期任务读取失败" :retry="() => load()" />
    <el-table v-else :data="jobs" v-loading="loading" :empty-text="searchTerm ? '未找到匹配长期任务' : '暂无长期任务'" class="jobs-table">
      <el-table-column label="名称" min-width="220" show-overflow-tooltip>
        <template #default="{ row }"><el-button link @click="open(row)">{{ row.name }}</el-button></template>
      </el-table-column>
      <el-table-column label="状态" width="130">
        <template #default="{ row }"><el-tag :type="stateTone(row.state)">{{ stateLabel(row.state, row.state_basis) }}</el-tag></template>
      </el-table-column>
      <el-table-column label="最近运行" min-width="180"><template #default="{ row }">{{ row.last_run?.created_at || '—' }}</template></el-table-column>
      <el-table-column label="操作" width="250">
        <template #default="{ row }">
          <el-button v-if="row.can_start" type="primary" link :loading="busy === row.job_id" @click="act(row, 'start')">{{ startLabel(row) }}</el-button>
          <el-button v-if="row.can_stop" link :loading="busy === row.job_id" @click="act(row, 'stop')">{{ stopLabel(row) }}</el-button>
          <el-button v-if="row.can_edit" link @click="edit(row)">编辑</el-button>
          <el-button link @click="open(row)">详情</el-button>
          <el-dropdown trigger="click"><el-button link aria-label="更多长期任务操作">更多</el-button>
            <template #dropdown><el-dropdown-menu>
              <el-dropdown-item v-if="row.can_cancel" @click="act(row, 'cancel')">强制取消</el-dropdown-item>
              <el-dropdown-item v-if="row.can_delete" @click="remove(row)">删除定义</el-dropdown-item>
              <el-dropdown-item @click="open(row)">历次运行</el-dropdown-item>
            </el-dropdown-menu></template>
          </el-dropdown>
        </template>
      </el-table-column>
    </el-table>
    <el-pagination :current-page="page" :page-size="20" :total="total" layout="prev, pager, next, total" @current-change="changePage" />
    <JobEditor v-if="editorVisible" v-model="editorVisible" :job="editing" @saved="saved" />
    <el-drawer v-model="drawer" :title="selected?.name || '长期任务详情'" size="min(900px, 100vw)" @closed="selected = null">
      <UiFeedback :message="detailError" title="详情读取失败" :retry="refreshDetail" />
      <el-skeleton v-if="!selected && !detailError" animated :rows="3" />
      <template v-if="selected">
        <div class="jobs-toolbar"><el-tag :type="stateTone(selected.state)">{{ stateLabel(selected.state, selected.state_basis) }}</el-tag>
          <span>修订 {{ selected.revision }}</span>
          <el-button v-if="selected.can_start" type="primary" :loading="busy === selected.job_id" @click="act(selected, 'start')">{{ startLabel(selected) }}</el-button>
          <el-button v-if="selected.can_stop" :loading="busy === selected.job_id" @click="act(selected, 'stop')">{{ stopLabel(selected) }}</el-button>
          <el-button v-if="selected.can_edit" @click="edit(selected)">编辑</el-button>
          <el-button @click="refreshAll">刷新</el-button>
        </div>
        <UiFeedback :message="operationError" title="任务操作未完成" />
        <div class="jobs-toolbar">
          <span v-if="selected.state === 'waiting_retry'">下次重试 {{ new Date(selected.recovery.next_retry_at * 1000).toLocaleString('zh-CN') }}</span>
          <JobRecovery :job="selected" />
          <UiDetails title="已保存 SQL 与参数"><pre>{{ selected.sql_text }}</pre><p>超时：{{ selected.timeout_s }} 秒；0 表示不限时</p><p>任务标识：{{ selected.job_id }}</p></UiDetails>
        </div>
        <h2>历次运行</h2>
        <UiFeedback v-if="runsError" :message="runsError" title="运行历史读取失败" :retry="loadRuns" />
        <el-table v-else :data="runs" empty-text="保留期内暂无运行" v-loading="runsLoading">
          <el-table-column label="修订" width="72" prop="revision" />
          <el-table-column label="状态" width="110"><template #default="{ row }">{{ runLabel(row) }}</template></el-table-column>
          <el-table-column label="触发方式" width="110"><template #default="{ row }">{{ triggers[row.trigger] }}</template></el-table-column>
          <el-table-column label="开始时间" min-width="170"><template #default="{ row }">{{ row.task.started_at || row.task.created_at }}</template></el-table-column>
          <el-table-column label="操作" width="180"><template #default="{ row }">
            <el-button link @click="showRun(row)">查看本次运行</el-button>
          </template></el-table-column>
        </el-table>
        <el-pagination :current-page="runsPage" :page-size="20" :total="runsTotal" layout="prev, pager, next" @current-change="p => { runsPage = p; loadRuns() }" />
      </template>
    </el-drawer>
    <el-dialog :model-value="!!run" title="本次运行" width="1000px" @update:model-value="value => { if (!value) run = null }">
      <template v-if="run">
        <div class="jobs-toolbar"><span>修订 {{ run.revision }} · {{ runLabel(run) }}</span>
          <span>{{ triggers[run.trigger] }}</span>
          <JobRecovery v-if="run.previous_task_id || Object.keys(run.evidence).length" :job="run" />
          <el-button link @click="router.push('/tasks/runtime/' + encodeURIComponent(run.task_id))">运行拓扑</el-button>
          <el-button link @click="diagnostics">诊断</el-button>
        </div>
        <pre class="run-sql">{{ run.sql_text }}</pre>
        <p>超时：{{ run.timeout_s }} 秒 · {{ run.task.result_row_count }} 行</p>
        <UiFeedback :message="run.task.error_message" title="本次运行异常" />
        <UiDetails title="运行身份与绑定"><pre>{{ JSON.stringify({ task_id: run.task_id, runtime_task_id: run.task.runtime_task_id, bindings: run.bindings, task_kind: run.task.task_kind, started_at: run.task.started_at, finished_at: run.task.finished_at, result_target: run.task.result_target, error_code: run.task.error_code }, null, 2) }}</pre></UiDetails>
        <UiFeedback :message="diagnosticError" title="诊断读取失败" />
        <UiDetails v-if="diagnosticData" title="诊断记录"><pre>{{ JSON.stringify(diagnosticData, null, 2) }}</pre></UiDetails>
        <TaskResultView v-if="run.task.results?.length" :key="run.task_id" :task-id="run.task_id" :results="run.task.results" :result-state="run.task.result_state" />
        <el-empty v-else description="本次运行未保存结果快照" />
      </template>
    </el-dialog>
  </section>
</template>
<script setup>
import { ref, watch, onMounted, onUnmounted } from 'vue'
import { useRouter } from 'vue-router'
import { ElMessageBox } from 'element-plus'
import api from '../api'
import JobEditor from '../components/JobEditor.vue'
import JobRecovery from '../components/JobRecovery.vue'
import UiFeedback from '../components/UiFeedback.vue'
import UiDetails from '../components/UiDetails.vue'
import TaskResultView from '../components/TaskResultView.vue'
const props = defineProps({ active: { type: Boolean, required: true } })
const router = useRouter()
const jobs = ref([]), search = ref(''), searchTerm = ref(''), page = ref(1), total = ref(0), loading = ref(false), loadError = ref('')
const operationError = ref(''), busy = ref(''), drawer = ref(false), selected = ref(null), detailError = ref('')
const editorVisible = ref(false), editing = ref(null), runs = ref([]), runsTotal = ref(0), runsPage = ref(1), runsLoading = ref(false), runsError = ref('')
const selectedId = ref('')
const run = ref(null), diagnosticData = ref(null), diagnosticError = ref('')
const triggers = { manual: '手动启动', retry: '故障重试', service_restart: '重启自启' }
const startLabel = job => job.recovery.needs_ack ? '重新运行' : '启动'
const stopLabel = job => job.active_task_id ? '停止' : '撤销等待'
const labels = { waiting_retry: '等待重试', evaluating: '核对中', review_required: '待核对', never_started: '从未启动', history_cleared: '运行历史已清理', pending: '已受理', running: '运行中', stopping: '停止中', cancelling: '取消中', completed: '已完成', stopped: '已停止', cancelled: '已取消', failed: '失败', timeout: '已超时', interrupted: '已中断', reconciliation_pending: '待核对' }
const stateLabel = (state, basis) => state === 'pending' && basis === 'submitting' ? '提交中' : labels[state] || state
const runLabel = item => {
  if (item.task.error_code === 'PROCESS_RESTART') return labels.interrupted
  if (item.task.status === 'pending' && !['submitting', 'accepted'].includes(item.dispatch_state)) return labels.reconciliation_pending
  return stateLabel(item.task.status, item.dispatch_state)
}
const stateTone = state => ['failed', 'interrupted', 'timeout', 'review_required'].includes(state) ? 'danger' : ['running', 'completed'].includes(state) ? 'success' : 'info'
const message = e => e.response?.data?.error?.message || (typeof e.response?.data?.error === 'string' ? e.response.data.error : e.message)
let listGeneration = 0, detailGeneration = 0, timer
async function load(quiet = false) {
  const generation = ++listGeneration
  if (!quiet) loading.value = true
  try {
    const { data } = await api.listJobs({ page: page.value, page_size: 20, search: searchTerm.value })
    if (generation !== listGeneration) return
    jobs.value = data.items; total.value = data.total; loadError.value = ''
  } catch (e) { if (generation === listGeneration) loadError.value = message(e) }
  finally { if (generation === listGeneration) loading.value = false }
}
function searchJobs() { searchTerm.value = search.value.trim(); page.value = 1; load() }
function changePage(value) { page.value = value; load() }
async function open(row) {
  selectedId.value = row.job_id; drawer.value = true; selected.value = null; runs.value = []; run.value = null; runsPage.value = 1
  await refreshDetail(row.job_id)
  await loadRuns()
}
async function refreshDetail(id = selectedId.value) {
  if (typeof id !== 'string') id = selectedId.value
  if (!id) return
  const generation = ++detailGeneration
  try {
    const { data } = await api.getJob(id)
    if (generation === detailGeneration && drawer.value) { selected.value = data; detailError.value = '' }
  } catch (e) { if (generation === detailGeneration) detailError.value = message(e) }
}
async function loadRuns() {
  const id = selected.value?.job_id
  if (!id) return
  runsLoading.value = true
  try {
    const { data } = await api.jobRuns(id, runsPage.value)
    if (selected.value?.job_id !== id) return
    runs.value = data.items; runsTotal.value = data.total; runsError.value = ''
    if (run.value) run.value = data.items.find(item => item.task_id === run.value.task_id) || run.value
  } catch (e) { if (selected.value?.job_id === id) runsError.value = message(e) }
  finally { runsLoading.value = false }
}
async function edit(row) {
  try { editing.value = (await api.getJob(row.job_id)).data; editorVisible.value = true }
  catch (e) { operationError.value = message(e) }
}
async function saved(job) {
  if (selected.value?.job_id === job.job_id) selected.value = job
  await load()
}
async function act(row, operation) {
  if (busy.value) return
  let acknowledged
  if (operation === 'start' && row.recovery.needs_ack) {
    try {
      await ElMessageBox.confirm(`“${row.name}”上次运行可能有数据缺口或重复写入。请确认已经核对上次输出，再按当前定义重新运行。`, '重新运行', { confirmButtonText: '确认重新运行', cancelButtonText: '返回', type: 'warning' })
    } catch { return }
    acknowledged = row.recovery.task_id
  }
  if (operation === 'cancel') {
    try { await ElMessageBox.confirm(`强制取消“${row.name}”的本次运行？未交付的尾部结果可能丢失，已交付数据保留。`, '强制取消', { confirmButtonText: '强制取消', cancelButtonText: '返回', type: 'warning' }) }
    catch { return }
  }
  busy.value = row.job_id; operationError.value = ''
  try { await api[{ start: 'startJob', stop: 'stopJob', cancel: 'cancelJob' }[operation]](row, acknowledged) }
  catch (e) { operationError.value = message(e) }
  finally {
    busy.value = ''; await load(true)
    if (selected.value?.job_id === row.job_id) { await refreshDetail(); await loadRuns() }
  }
}
async function remove(row) {
  try { await ElMessageBox.confirm(`删除“${row.name}”的长期任务定义？保留期内的运行历史和已发布结果仍然保留。`, '删除任务定义', { confirmButtonText: '删除定义', cancelButtonText: '取消', type: 'warning' }) }
  catch { return }
  try { await api.deleteJob(row); if (selected.value?.job_id === row.job_id) drawer.value = false; await load() }
  catch (e) { operationError.value = message(e); await load(true) }
}
async function refreshAll() { await refreshDetail(); await loadRuns() }
async function showRun(row) { run.value = row; diagnosticData.value = null; diagnosticError.value = ''; await loadRuns() }
async function diagnostics() {
  diagnosticData.value = null; diagnosticError.value = ''
  try { diagnosticData.value = (await api.getTaskDiagnostics(run.value.task_id)).data }
  catch (e) { diagnosticError.value = message(e) }
}
onMounted(async () => {
  await load()
  timer = setInterval(async () => {
    if (!props.active || loading.value || busy.value || editorVisible.value || document.hidden) return
    await load(true)
    if (drawer.value && (selected.value?.active_task_id || selected.value?.desired_state === 'running')) { await refreshDetail(); await loadRuns() }
  }, 2000)
})
watch(() => props.active, active => { if (active) load() })
defineExpose({ open })
onUnmounted(() => { clearInterval(timer); ++listGeneration; ++detailGeneration })
</script>
<style scoped>
.jobs-page { min-width: 0; }
.jobs-toolbar { display: flex; align-items: center; flex-wrap: wrap; gap: 8px; margin-bottom: 16px; }
.jobs-toolbar .el-input { width: min(280px, 100%); }
.jobs-toolbar .el-button + .el-button { margin-left: 0; }
.jobs-table { width: 100%; margin-bottom: 16px; }
pre { white-space: pre-wrap; overflow-wrap: anywhere; }
.run-sql { max-height: 240px; overflow: auto; }
.el-pagination { margin-top: 16px; max-width: 100%; overflow-x: auto; }
h2 { margin: 24px 0 16px; }
</style>
