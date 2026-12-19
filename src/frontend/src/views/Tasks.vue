<template>
  <div class="tasks">
    <h1 class="page-title">SQL 工作台</h1>
    <JobEditor v-if="saveJobVisible" v-model="saveJobVisible" :sql-text="sqlText" @saved="showSavedJob" />

    <!-- SQL 编辑器 -->
    <el-card class="sql-editor-card">
      <template #header>
        <div class="card-header">
          <span>SQL 编辑器</span>
          <div class="header-actions">
            <el-button v-if="!executionPolicy.readOnly" :disabled="!sqlText.trim()" @click="saveJobVisible = true">保存为长期任务</el-button>
            <el-button @click="fillStreamDemoSql">流式示例 SQL</el-button>
            <el-tag v-if="isMultiSql" type="warning">多 SQL（仅异步）</el-tag>
            <el-tag v-else-if="sqlTaskKind === 'stream'" type="warning">流式 SQL（仅异步）</el-tag>
            <el-tag v-else-if="sqlTaskKind === 'mixed'" type="warning">混合 SQL（仅异步）</el-tag>
            <el-tag v-else-if="sqlTaskKind === 'batch'" type="info">批任务 SQL</el-tag>
            <el-radio-group v-if="!executionPolicy.readOnly" v-model="executeMode" size="small">
              <el-radio-button :disabled="!allowSyncMode" label="sync">同步</el-radio-button>
              <el-radio-button label="async">异步</el-radio-button>
            </el-radio-group>
            <el-button v-if="!executionPolicy.readOnly" aria-label="执行预览" :loading="previewing"
              :disabled="!sqlText.trim() || executing || previewing" @click="executeSQL(true)">执行预览</el-button>
            <el-button type="primary" @click="executeSQL()" :disabled="previewing" :loading="executing" aria-label="执行 SQL">
              <el-icon><CaretRight /></el-icon>
              执行
            </el-button>
          </div>
        </div>
      </template>

      <el-input
        v-model="sqlText"
        type="textarea"
        :rows="8"
        placeholder="多SQL采用分号(;)分隔"
        class="sql-textarea"
      />
      <ExecutionPreview v-model="previewVisible" :plans="plans" />
      <UiFeedback v-if="analysisError" v-bind="analysisError" />
      <UiDetails v-if="executionPolicy.notice" title="执行方式说明">{{ executionPolicy.notice }}</UiDetails>

      <!-- 执行结果 -->
      <div v-if="currentResult" class="result-section">
        <div class="result-heading">
          <h3>执行结果</h3>
          <span v-if="currentResult.message && !currentResult.error" class="result-status">{{ currentResult.message }}</span>
          <UiDetails v-if="currentResult.details" title="执行详情"><pre>{{ JSON.stringify(currentResult.details, null, 2) }}</pre></UiDetails>
        </div>
        <div v-if="currentResult.error" class="error-message">
          <UiFeedback :message="currentResult.error" title="SQL 执行未完成" />
        </div>
        <TaskResultView v-if="currentResult.taskId" :task-id="currentResult.taskId" :results="currentResult.results" :result-state="currentResult.resultState" />
      </div>
    </el-card>

    <el-tabs v-model="activeSheet" class="task-lists" aria-label="任务列表">
      <el-tab-pane label="任务历史" name="history" class="tasks-history">
        <div class="history-toolbar">
          <el-input v-model="historySearch" clearable placeholder="搜索任务 ID 或 SQL" aria-label="搜索任务历史" @keyup.enter="searchHistory" @clear="searchHistory" />
          <el-button @click="searchHistory">搜索</el-button>
          <el-button @click="loadTasks" :loading="loading" :icon="Refresh" aria-label="刷新任务历史">刷新</el-button>
          <UiFeedback :message="operationError" title="任务操作未完成" :retry="retryOperation" />
        </div>
        <UiFeedback v-if="historyError" :message="historyError" title="任务状态读取未完成" :retry="loadTasks" />
        <el-table v-else :empty-text="historyQuery ? '未找到匹配任务' : '暂无任务'" :data="tasks" style="width: 100%" v-loading="loading">
          <el-table-column prop="id" label="任务ID" min-width="260" show-overflow-tooltip />
          <el-table-column prop="sql_text" label="SQL" show-overflow-tooltip min-width="300" />
          <el-table-column prop="task_kind" label="任务类型" width="110">
            <template #default="scope">
              <el-tag :type="taskKindTag(scope.row.task_kind)">
                {{ formatTaskKind(scope.row.task_kind) }}
              </el-tag>
            </template>
          </el-table-column>
          <el-table-column prop="status" label="状态" width="100">
            <template #default="scope">
              <el-tag :type="taskStatusTag(scope.row.status)">
                {{ scope.row.status }}
              </el-tag>
            </template>
          </el-table-column>
          <el-table-column prop="created_at" label="创建时间" width="180" />
          <el-table-column label="操作" width="250">
            <template #default="scope">
                <el-button
                  v-if="isTerminal(scope.row.status)" text
                  size="small"
                  :loading="resultLoadingId === (scope.row.id || scope.row.task_id)"
                  @click="viewResult(scope.row)"
                >
                  查看结果
                </el-button>
                <el-button
                  v-else text
                  size="small"
                  @click="cancelTaskAction(scope.row)"
                >
                  取消
                </el-button>
                <el-button
                  size="small" text
                  :disabled="!canOpenRuntimeGraph(scope.row)"
                  @click="openRuntimeGraph(scope.row)"
                >
                  运行拓扑
                </el-button>
                <el-dropdown trigger="click"><el-button text size="small" aria-label="更多任务操作">更多</el-button><template #dropdown><el-dropdown-menu>
                  <el-dropdown-item :disabled="!isTerminal(scope.row.status)" :title="!isTerminal(scope.row.status) ? '任务结束后可删除' : ''" @click="deleteTask(scope.row)">删除</el-dropdown-item>
                </el-dropdown-menu></template></el-dropdown>
            </template>
          </el-table-column>
        </el-table>
        <el-pagination :current-page="historyPage" :page-size="20" :total="historyTotal" layout="prev, pager, next, total" @current-change="changeHistoryPage" />
      </el-tab-pane>
      <el-tab-pane label="长期任务" name="jobs" lazy>
        <Jobs ref="jobsView" :active="activeSheet === 'jobs'" />
      </el-tab-pane>
    </el-tabs>

    <!-- 结果查看对话框 -->
    <el-dialog v-model="resultDialogVisible" title="任务结果" width="80%" destroy-on-close>
      <div v-if="dialogResult">
        <div v-if="dialogResult.error" class="error-message">
          <UiFeedback :message="dialogResult.error" title="任务执行未完成" />
        </div>
        <p v-if="dialogResult.message && !dialogResult.error" class="result-status">{{ dialogResult.message }}</p>
        <UiDetails v-if="dialogResult.details" title="运行详情"><pre>{{ JSON.stringify(dialogResult.details, null, 2) }}</pre></UiDetails>
        <TaskResultView v-if="dialogResult.taskId" :task-id="dialogResult.taskId" :results="dialogResult.results" :result-state="dialogResult.resultState" />
      </div>
    </el-dialog>
  </div>
</template>

<script setup>
import { ref, shallowRef, computed, watch, nextTick, onMounted, onUnmounted } from 'vue'
import { CaretRight, Refresh } from '@element-plus/icons-vue'
import { useRoute, useRouter } from 'vue-router'
import api from '../api'
import { semanticsCall } from '../utils/dataSemantics.js'
import { channelReading, operatorReading } from '../utils/semanticReading.js'
import { showJsonReading } from '../utils/semanticJsonDialog.js'
import ExecutionPreview from '../components/ExecutionPreview.vue'
import UiDetails from '../components/UiDetails.vue'
import UiFeedback from '../components/UiFeedback.vue'
import TaskResultView from '../components/TaskResultView.vue'
import { formatTaskResult } from '../utils/taskResult.js'
import { taskExecutionPolicy } from '../utils/taskExecution.js'
import { ElMessage, ElMessageBox } from 'element-plus'

import JobEditor from '../components/JobEditor.vue'
import Jobs from './Jobs.vue'
const saveJobVisible = ref(false)
const router = useRouter()
const route = useRoute()
const activeSheet = computed({
  get: () => route.query.tab === 'jobs' ? 'jobs' : 'history',
  set: tab => router.replace({ query: { ...route.query, tab: tab === 'jobs' ? 'jobs' : undefined } })
})
const jobsView = ref(null)
async function showSavedJob(job) {
  await router.replace({ query: { ...route.query, tab: 'jobs' } })
  await nextTick()
  await jobsView.value.open(job)
}
const historySearch = ref(''), historyQuery = ref(''), historyPage = ref(1), historyTotal = ref(0)
function searchHistory() { historyQuery.value = historySearch.value.trim(); historyPage.value = 1; loadTasks() }
function changeHistoryPage(page) { historyPage.value = page; loadTasks() }
let historyGeneration = 0
const sqlText = ref(''), historyError = ref(''), operationError = ref(''), retryOperation = shallowRef(null)
const executeMode = ref('sync')
const executing = ref(false)
const previewing = ref(false)
const previewVisible = ref(false)
const analysisError = shallowRef(null)
const plans = shallowRef([])
const sqlTaskKind = ref('unknown')
const currentResult = ref(null)
let descriptionReader = null
function openDescription(observed) {
  const channel = observed.subject.kind === 'channel'
  descriptionReader = showJsonReading({
    title: channel ? '通道说明' : '算子说明', value: channel ? channelReading(observed) : operatorReading(observed),
    links: [{ label: '当前对象管理页', href: channel ? '/channels?dataset=' + encodeURIComponent(JSON.stringify(observed.subject.locator)) : '/operators?name=' + encodeURIComponent(observed.subject.name) },
      ...(observed.basis.dictionary_ref ? [{ label: '本次精确版本', href: '/semantics?ref=' + encodeURIComponent(observed.basis.dictionary_ref) }] : [])],
    resolve: !channel && observed.basis.contract_ref ? { label: '读取本次完整契约', load: () => semanticsCall('resolve', { exact_reference: observed.basis.contract_ref }) } : null
  })
}
let executionGeneration = 0
const tasks = ref([])
const loading = ref(false)
const resultDialogVisible = ref(false)
const dialogResult = ref(null)
const resultLoadingId = ref('')
const currentTaskId = ref('')
const currentTaskKind = ref('batch')
let pollTimer = null
let analyzeTimer = null
let analyzeSeq = 0
const sqlAnalyze = ref({
  statement_count: 0,
  statements: [],
  statement_kinds: [],
  task_kind: 'unknown',
  requires_async: false
})
const POLL_INTERVAL_MS = 2000
const STREAM_DEMO_SQL = `SELECT * FROM tcp_session_mock.tcp_src
USING builtin.tcp_service_merge_stream
INTO dataframe.serviceaccess`

const resetSqlAnalyze = () => {
  sqlAnalyze.value = {
    statement_count: 0,
    statements: [],
    statement_kinds: [],
    task_kind: 'unknown',
    requires_async: false
  }
}

const normalizeAnalyzePayload = (payload) => {
  const statements = Array.isArray(payload?.statements) ? payload.statements.filter(it => typeof it === 'string') : []
  const statementKinds = Array.isArray(payload?.statement_kinds)
    ? payload.statement_kinds.filter(it => typeof it === 'string')
    : []
  const statementCount = Number.isInteger(payload?.statement_count)
    ? payload.statement_count
    : statements.length
  const taskKind = payload?.command_kind === 'describe' ? null : typeof payload?.task_kind === 'string' ? payload.task_kind : 'unknown'
  return {
    command_kind: payload?.command_kind || null,
    plans: payload?.plans,
    target: payload?.target || null,
    statement_count: statementCount,
    statements,
    statement_kinds: statementKinds,
    task_kind: taskKind,
    requires_async: payload?.requires_async === true
  }
}

const buildStreamGroupPayload = (sqls) => {
  const sqlText = sqls.join(';\n') + ';'
  return {
    execution_kind: 'group',
    group_mode: 'dag',
    timeout_s: 0,
    sql_text: sqlText
  }
}

const parseApiError = (error) => {
  const payload = error?.response?.data || {}
  const code = payload.error_code || ''
  const raw = payload.error || error?.message || '未知错误'
    const codeTips = {
      STREAM_GROUP_SQL_TEXT_INVALID: 'SQL 文本格式错误：多 SQL 请使用分号分隔，且 single/group 入参需符合契约',
      STREAM_GROUP_TIMEOUT: '流式组任务执行超时',
      STREAM_GROUP_SHARE_SET_READY_TIMEOUT: '同源分支就绪超时，请检查上游数据与节点启动状态',
      STREAM_GROUP_DAG_INVALID: 'DAG 构建失败，请检查 SQL 之间的依赖关系',
      STREAM_GROUP_DAG_CYCLE_DETECTED: 'DAG 存在环路依赖，请调整 SQL 拓扑',
      STREAM_GROUP_NODE_KIND_INVALID: '节点类型判定失败，请检查 SQL 的 source/sink 类型',
      STREAM_GROUP_NODE_EXECUTION_FAILED: '节点执行失败，请查看节点 phase 与错误详情',
      STREAM_GROUP_NON_STREAM_SINK_MULTI_WRITER: '非 stream sink 当前仅支持单写入者，请调整 DAG 写入拓扑',
      STREAM_GROUP_SINK_CAPABILITY_MISMATCH: '共享 sink 并发写能力不足，请检查 sink 通道并发模式',
      STREAM_CHANNEL_VERSION_CHANGED: '通道配置在执行前被并发修改，请重试',
      STREAM_CHANNEL_MUTATING: '通道正在被修改，请稍后重试',
      STREAM_SOURCE_IN_USE: 'source 通道正在被其他任务占用'
  }
  if (!code) return raw
  const tip = codeTips[code]
  if (!tip) return `${raw} [${code}]`
  if (raw && raw !== tip) return `${tip}（${raw}） [${code}]`
  return `${tip} [${code}]`
}

const sqlStatements = computed(() => {
  const list = sqlAnalyze.value?.statements
  return Array.isArray(list) ? list : []
})
const isMultiSql = computed(() => sqlStatements.value.length > 1)
const executionPolicy = computed(() => taskExecutionPolicy(sqlAnalyze.value, executeMode.value))
const allowSyncMode = computed(() => executionPolicy.value.allowSync)

const isTerminal = (status) => ['completed', 'failed', 'stopped', 'cancelled', 'timeout'].includes(status)

const taskStatusTag = (status) => {
  if (status === 'completed' || status === 'stopped') return 'success'
  if (status === 'running' || status === 'pending') return 'warning'
  return 'danger'
}

const formatTaskKind = (kind) => {
  if (kind === 'stream') return 'stream'
  if (kind === 'batch') return 'batch'
  return kind || 'unknown'
}

const taskKindTag = (kind) => {
  if (kind === 'stream') return 'warning'
  if (kind === 'batch') return 'info'
  return ''
}

const canOpenRuntimeGraph = (row) => {
  const taskId = row?.id || row?.task_id
  return Boolean(taskId)
}

const openRuntimeGraph = (row) => {
  const taskId = row?.id || row?.task_id
  if (!taskId) return
  router.push({ name: 'TaskRuntime', params: { taskId: String(taskId) } })
}

const stopPolling = () => {
  if (pollTimer) {
    clearInterval(pollTimer)
    pollTimer = null
  }
}

const startPolling = () => {
  if (pollTimer) return
  pollTimer = setInterval(loadTasks, POLL_INTERVAL_MS)
}

const applySqlTaskKind = (kind) => {
  if (kind === 'stream') {
    sqlTaskKind.value = 'stream'
    executeMode.value = 'async'
    return
  }
  if (kind === 'batch') {
    sqlTaskKind.value = 'batch'
    return
  }
  sqlTaskKind.value = 'unknown'
}

const analyzeCurrentSql = async (includePlan) => {
  const sql = sqlText.value.trim()
  const seq = ++analyzeSeq
  if (!sql) {
    resetSqlAnalyze()
    applySqlTaskKind('unknown')
    return normalizeAnalyzePayload(null)
  }

  try {
    const res = await api.analyzeSql(sql, includePlan)
    if (seq !== analyzeSeq) return null
    const normalized = normalizeAnalyzePayload(res?.data)
    sqlAnalyze.value = normalized
    if (normalized.command_kind === 'explain') return normalized
    executeMode.value = taskExecutionPolicy(normalized, executeMode.value).mode
    if (normalized.task_kind === 'batch' || normalized.task_kind === 'stream') {
      applySqlTaskKind(normalized.task_kind)
    } else {
      applySqlTaskKind('unknown')
    }
    return normalized
  } catch (error) {
    if (seq !== analyzeSeq) return null
    if (includePlan === false) {
      resetSqlAnalyze()
      applySqlTaskKind('unknown')
      return null
    }
    throw error
  }
}

const scheduleSqlAnalyze = () => {
  if (analyzeTimer) {
    clearTimeout(analyzeTimer)
    analyzeTimer = null
  }
  analyzeTimer = setTimeout(() => {
    analyzeCurrentSql(false)
  }, 250)
}

const syncActiveStreamTaskStatuses = async (rows) => {
  const streamRows = rows.filter((row) => {
    const kind = row.task_kind || ''
    const taskId = row.id || row.task_id
    return kind === 'stream' && taskId && !isTerminal(row.status)
  })
  if (streamRows.length === 0) return rows

  const updates = await Promise.all(streamRows.map(async (row) => {
    const taskId = row.id || row.task_id
    try {
      const res = await api.getStreamTaskStatus(taskId)
      const status = res?.data?.status
      if (!status) return null
      return {
        taskId,
        status,
        runtime_status: res?.data?.runtime_status,
        runtime_kind: res?.data?.runtime_kind || row.runtime_kind || '',
        group_mode: res?.data?.group_mode || row.group_mode || '',
        error_code: String(res?.data?.error_code ?? row.error_code ?? ''),
        error_message: res?.data?.error_message || row.error_message || ''
      }
    } catch {
      return null
    }
  }))

  const updateMap = new Map()
  updates.forEach((it) => {
    if (it && it.taskId) updateMap.set(it.taskId, it)
  })
  if (updateMap.size === 0) return rows

  return rows.map((row) => {
    const taskId = row.id || row.task_id
    const next = updateMap.get(taskId)
    if (!next) return row
    return {
      ...row,
      status: next.status,
      runtime_status: next.runtime_status,
      runtime_kind: next.runtime_kind,
      group_mode: next.group_mode,
      error_code: next.error_code,
      error_message: next.error_message
    }
  })
}

const executeSQL = async (preview = false) => {
  const sql = sqlText.value.trim()
  if (!sql) {
    ElMessage.warning('请输入 SQL 语句')
    return
  }

  const generation = ++executionGeneration
  const loadingState = preview && !executionPolicy.value.readOnly ? previewing : executing
  loadingState.value = true
  let analysis
  analysisError.value = null
  descriptionReader?.close()

  try {
    if (analyzeTimer) {
      clearTimeout(analyzeTimer)
      analyzeTimer = null
    }
    analysis = await analyzeCurrentSql(preview ? true : undefined)
    if (!analysis || generation !== executionGeneration) return
    if (analysis.command_kind === 'explain' || (preview && analysis.command_kind === 'execute')) {
      if (!analysis.plans?.length) throw new Error('没有收到执行计划')
      plans.value = analysis.plans
      previewVisible.value = true
      return
    }
    if (analysis.command_kind === 'describe') {
      const data = await semanticsCall('describe-sql', { sql })
      if (generation !== executionGeneration) return
      openDescription(data)
      return
    }
    if (preview || analysis.command_kind !== 'execute') throw new Error('无法识别 SQL 命令')
    currentResult.value = null
    currentTaskId.value = ''
    executeMode.value = taskExecutionPolicy(analysis, executeMode.value).mode
    currentTaskKind.value = analysis.task_kind === 'batch' ? 'batch' : 'stream'
    const sqls = Array.isArray(analysis?.statements) ? analysis.statements : []
    if (sqls.length === 0) {
      throw new Error('SQL 文本为空或无法解析')
    }
    if (sqls.length > 1) {
      executeMode.value = 'async'
      if (analysis.task_kind === 'stream' || analysis.task_kind === 'mixed') {
        const payload = buildStreamGroupPayload(sqls)
        const streamRes = await api.executeStreamTask(payload)
        if (generation !== executionGeneration) return
        const submit = streamRes.data || {}
        const taskId = submit.task_id
        currentTaskId.value = taskId
        const nodeCount = submit.node_count || sqls.length
        const groupKindLabel = analysis.task_kind === 'mixed' ? '混合组任务' : '流式组任务'
        currentResult.value = {
          columns: [],
          rows: [],
          message: `${groupKindLabel}已提交，正在执行`, details: { task_id: taskId, node_count: nodeCount }
        }
        await loadTasks()
        startPolling()
        return
      }
      if (analysis.task_kind === 'batch') {
        const res = await api.executeBatchTask(sql, executeMode.value)
        if (generation !== executionGeneration) return
        const submit = res.data || {}
        const taskId = submit.task_id
        currentTaskId.value = taskId
        currentResult.value = {
          columns: [],
          rows: [],
          message: '批任务已提交，正在异步执行', details: { task_id: taskId }
        }
        await loadTasks()
        startPolling()
        return
      }
      throw new Error('多 SQL 暂不支持 batch 与 stream 混合执行')
    }
    if (analysis.task_kind === 'stream') {
      const streamRes = await api.executeStreamTask({
        execution_kind: 'single',
        sql_text: sqls[0],
        timeout_s: 0
      })
      if (generation !== executionGeneration) return
      const submit = streamRes.data || {}
      const taskId = submit.task_id
      currentTaskId.value = taskId
      currentResult.value = {
        columns: [],
        rows: [],
        message: '流式任务已提交，正在异步执行', details: { task_id: taskId }
      }
      await loadTasks()
      startPolling()
      return
    }
    if (analysis.task_kind !== 'batch') {
      throw new Error('无法判定 SQL 类型，请检查语句')
    }

    const res = await api.executeBatchTask(sqls[0], executeMode.value)
        if (generation !== executionGeneration) return
    const submit = res.data || {}
    const taskId = submit.task_id

    if (executeMode.value === 'sync') {
      currentTaskId.value = ''
      currentResult.value = formatTaskResult(submit)
      await loadTasks()
      return
    }

    currentTaskId.value = taskId
    currentResult.value = {
      columns: [],
      rows: [],
      message: '任务已提交，正在异步执行', details: { task_id: taskId }
    }

    // 刷新任务列表
    await loadTasks()
    startPolling()
  } catch (error) {
    if (generation !== executionGeneration) return
    const detail = parseApiError(error)
    if (!analysis || preview || analysis.command_kind === 'explain') {
      const index = error.response?.data?.sql_index
      analysisError.value = {
        title: preview || sqlAnalyze.value.command_kind === 'explain' ? '预览失败' : 'SQL 分析失败',
        message: Number.isInteger(index) ? `语句 ${index + 1} · ${detail}` : detail,
        retry: () => executeSQL(preview)
      }
      return
    }
    currentResult.value = error.response?.data?.task_id
      ? formatTaskResult(error.response.data) : { error: detail }
  } finally {
    if (generation === executionGeneration) loadingState.value = false
  }
}

const fillStreamDemoSql = () => {
  sqlText.value = STREAM_DEMO_SQL
}

const loadTasks = async () => {
  const listGeneration = ++historyGeneration
  loading.value = true
  try {
    const res = await api.getTasks({ page: historyPage.value, page_size: 20, search: historyQuery.value })
    const rows = await syncActiveStreamTaskStatuses(res.data)
    if (listGeneration !== historyGeneration) return
    tasks.value = rows; historyTotal.value = res.total; historyError.value = ''
    const lastPage = Math.max(1, Math.ceil(res.total / 20))
    if (historyPage.value > lastPage) {
      historyPage.value = lastPage
      return await loadTasks()
    }
    if (currentTaskId.value) {
      const taskId = currentTaskId.value, generation = executionGeneration
      const stream = currentTaskKind.value === 'stream'
      const statusPayload = (await (stream ? api.getStreamTaskStatus(taskId) : api.getTaskResult(taskId))).data
      if (taskId !== currentTaskId.value || generation !== executionGeneration) return
      if (isTerminal(statusPayload.status)) {
        if (stream) {
          const runtimeKind = statusPayload.runtime_kind || 'single'
          const groupMode = statusPayload.group_mode || ''
          const runtimeStatus = statusPayload.runtime_status || statusPayload.status || 'unknown'
          const nodeCount = Array.isArray(statusPayload.nodes) ? statusPayload.nodes.length : 0
          const shareSetCount = Array.isArray(statusPayload.share_sets) ? statusPayload.share_sets.length : 0
          currentResult.value = {
            columns: [],
            rows: [],
            message: `流任务已结束 · ${runtimeStatus}`, details: { task_id: taskId, runtime_kind: runtimeKind, group_mode: groupMode, node_count: nodeCount, share_set_count: shareSetCount }
          }
        } else {
          currentResult.value = formatTaskResult(statusPayload)
        }
        currentTaskId.value = ''
      }
    }
    if (currentTaskId.value || tasks.value.some(t => !isTerminal(t.status))) startPolling()
    else stopPolling()
  } catch (error) {
    if (listGeneration === historyGeneration) historyError.value = parseApiError(error)
  } finally {
    if (listGeneration === historyGeneration) loading.value = false
  }
}

const viewResult = async (rowOrTaskId) => {
  const row = (rowOrTaskId && typeof rowOrTaskId === 'object') ? rowOrTaskId : null
  const taskId = row
    ? (row.id || row.task_id)
    : rowOrTaskId
  const isStreamTask = row
    ? ((row.task_kind || '') === 'stream')
    : false

  operationError.value = ''; retryOperation.value = null
  resultLoadingId.value = String(taskId || '')
  try {
    if (isStreamTask) {
      const res = await api.getStreamTaskStatus(taskId)
      const payload = res?.data || {}
        const runtimeKind = payload.runtime_kind || 'single'
        if (runtimeKind === 'group') {
          const nodes = Array.isArray(payload.nodes) ? payload.nodes : []
          const rows = nodes.map((n) => ({
            node_id: n.id || n.node_id || '',
            node_kind: n.node_kind || '',
            sql_index: Number.isInteger(n.sql_index) ? n.sql_index : '',
            status: n.status || '',
            phase: n.phase || '',
            start_condition: n.start_condition || '',
            depends_on: Array.isArray(n.depends_on) ? n.depends_on.join(',') : '',
            processed_rows: n.processed_rows ?? 0,
            output_rows: n.output_rows ?? 0,
            error_code: n.error_code || '',
            error_message: (() => {
              if (typeof n.error_message === 'string' && n.error_message) return n.error_message
              if (typeof n.last_error === 'string' && n.last_error) return n.last_error
              if (n.last_error && typeof n.last_error === 'object') {
                if (typeof n.last_error.error_message === 'string' && n.last_error.error_message) {
                  return n.last_error.error_message
                }
                if (typeof n.last_error.message === 'string' && n.last_error.message) {
                  return n.last_error.message
                }
              }
              return ''
            })()
          }))
          const shareSetCount = Array.isArray(payload.share_sets) ? payload.share_sets.length : 0
          const resolvedCount = Array.isArray(payload.resolved_sources) ? payload.resolved_sources.length : 0
          dialogResult.value = rows.length > 0
            ? {
              columns: ['node_id', 'node_kind', 'sql_index', 'status', 'phase', 'start_condition', 'depends_on', 'processed_rows', 'output_rows', 'error_code', 'error_message'],
              rows
            }
          : {
              columns: [],
              rows: [],
              message: `组任务状态：${payload.status || 'unknown'}`, details: { task_id: taskId, group_mode: payload.group_mode || 'dag', share_set_count: shareSetCount, resolved_source_count: resolvedCount }
            }
      } else {
        const sharedHubId = typeof payload.shared_hub_id === 'string' ? payload.shared_hub_id : ''
        const sharedSourceKeys = Array.isArray(payload.shared_source_keys)
          ? payload.shared_source_keys.filter(it => typeof it === 'string')
          : []
        const subscriberStats = Array.isArray(payload.subscriber_stats) ? payload.subscriber_stats : []
        if (subscriberStats.length > 0) {
          const rows = subscriberStats.map((s) => ({
            shared_hub_id: sharedHubId || '-',
            shared_source_keys: sharedSourceKeys.join(',') || '-',
            subscriber_id: s?.subscriber_id || '',
            runtime_task_id: s?.runtime_task_id || '',
            active: Boolean(s?.active),
            ready: Boolean(s?.ready),
            delivered_batches: Number(s?.delivered_batches ?? 0),
            dropped_batches: Number(s?.dropped_batches ?? 0),
            lag: Number(s?.lag ?? 0)
          }))
          dialogResult.value = {
            columns: ['shared_hub_id', 'shared_source_keys', 'subscriber_id', 'runtime_task_id', 'active', 'ready', 'delivered_batches', 'dropped_batches', 'lag'],
            rows
          }
        } else {
          const message = `流任务状态：${payload.status || 'unknown'}，processed_rows=${payload.processed_rows ?? 0}，output_rows=${payload.output_rows ?? 0}，hub=${sharedHubId || '-'}`
          dialogResult.value = {
            columns: [],
            rows: [],
            message
          }
        }
      }
    } else {
      const res = await api.getTaskResult(taskId)
      const result = res.data
      dialogResult.value = formatTaskResult(result)
    }

    resultDialogVisible.value = true
  } catch (error) {
    operationError.value = '加载结果失败：' + parseApiError(error); retryOperation.value = () => viewResult(rowOrTaskId)
  } finally {
    resultLoadingId.value = ''
  }
}

const deleteTask = async (row) => {
  const taskId = row.id || row.task_id
  if (!taskId) return
  try {
    await ElMessageBox.confirm(`确认删除任务 ${taskId}？`, '删除任务', {
      type: 'warning',
      confirmButtonText: '删除',
      cancelButtonText: '取消'
    })
    operationError.value = ''; retryOperation.value = null
    await api.deleteTask(taskId)
    ElMessage.success('任务已删除')
    await loadTasks()
  } catch (error) {
    if (error === 'cancel' || error === 'close') return
    const detail = error.response?.data?.error || error.message || '未知错误'
    operationError.value = '删除任务失败：' + detail; retryOperation.value = null
  }
}

const cancelTaskAction = async (row) => {
  const taskId = row.id || row.task_id
  if (!taskId) return
  operationError.value = ''; retryOperation.value = null
  try {
    if ((row.task_kind || '') === 'stream') {
      await api.stopStreamTask(taskId)
      ElMessage.success('已停止流式任务')
    } else {
      await api.cancelTask(taskId)
      ElMessage.success('已发出取消请求')
    }
    await loadTasks()
  } catch (error) {
    const detail = error.response?.data?.error || error.message || '未知错误'
    operationError.value = '取消任务失败：' + detail; retryOperation.value = null
  }
}

onMounted(() => {
  loadTasks()
})

watch(sqlText, () => {
  executionGeneration++
  analyzeSeq++
  executing.value = false
  previewing.value = false
  previewVisible.value = false
  plans.value = []
  analysisError.value = null
  resetSqlAnalyze()
  applySqlTaskKind('unknown')
  scheduleSqlAnalyze()
})
watch(activeSheet, sheet => { if (sheet === 'history') loadTasks() })

onUnmounted(() => {
  descriptionReader?.close()
  analyzeSeq++
  executionGeneration++
  historyGeneration++
  stopPolling()
  if (analyzeTimer) {
    clearTimeout(analyzeTimer)
    analyzeTimer = null
  }
})
</script>

<style scoped>
.tasks {
  min-width: 0;
}

.page-title {
  font-size: 24px;
  font-weight: 600;
  margin-bottom: 20px;
  color: var(--text-primary);
}

.sql-editor-card {
  margin-bottom: 20px;
}

.card-header {
  display: flex;
  justify-content: space-between;
  align-items: center;
  flex-wrap: wrap;
  gap: 16px;
}

.header-actions {
  display: flex;
  align-items: center;
  gap: 8px;
  flex-wrap: wrap;
}

.header-actions .el-button + .el-button { margin-left: 0; }

.sql-textarea {
  font-family: 'Courier New', monospace;
  font-size: 14px;
}

.result-section {
  margin-top: 20px;
}

.result-heading {
  display: flex;
  align-items: center;
  justify-content: space-between;
  flex-wrap: wrap;
  gap: 8px;
  margin: 18px 0 4px;
}

.result-heading h3 {
  margin: 0;
  font-size: 14px;
  font-weight: 600;
}

.result-status {
  color: var(--el-text-color-secondary);
  font-size: 12px;
}

.error-message {
  margin: 10px 0;
}

.task-lists { min-width: 0; }
.history-toolbar { display: flex; align-items: center; flex-wrap: wrap; gap: 8px; margin-bottom: 16px; }
.history-toolbar .el-input { width: min(280px, 100%); }
.history-toolbar .el-button + .el-button { margin-left: 0; }
.tasks-history .el-pagination { margin-top: 16px; max-width: 100%; overflow-x: auto; }
</style>
