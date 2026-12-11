<template>
  <div class="task-runtime">
    <div class="runtime-header">
      <div>
        <h1 class="page-title">运行拓扑</h1>

      </div>
      <div class="actions">
        <el-button @click="goBack">返回 SQL 工作台</el-button>
        <el-button :icon="Refresh" @click="refreshNow" :loading="loading">刷新</el-button>
      </div>
    </div>

    <UiFeedback :message="loadError" :title="graph ? '刷新失败，显示上次快照' : '运行实例读取未完成'" :retry="refreshNow" />
    <div v-if="graph" class="runtime-summary ui-toolbar">
      <el-tag :type="statusTag(meta.status)">{{ meta.status }}</el-tag>
      <span>{{ canvas.nodes.length }} 个节点 · {{ canvas.edges.length }} 条连线</span>
      <UiDetails title="运行实例信息"><dl class="runtime-facts"><dt>任务 ID</dt><dd>{{ taskId }}</dd><dt>任务类型</dt><dd>{{ meta.taskKind }}</dd><dt>运行类型</dt><dd>{{ meta.runtimeKind }}</dd><dt>快照时间</dt><dd>{{ snapshotTimeText }}</dd></dl><UiFeedback :message="graph.error_message" title="任务执行失败" /></UiDetails>
      <UiDetails title="SQL 对照"><div v-for="(sql, idx) in runtimeSqls" :key="idx"><h3>SQL {{ idx + 1 }}</h3><pre>{{ sql }}</pre></div><p v-if="!runtimeSqls.length">暂无 SQL 文本</p></UiDetails>
    </div>

    <el-card class="graph-card" v-loading="loading">
      <template #header>
        <div class="graph-title-row">
          <span class="card-title">任务 DAG（单画布连线）</span>
          <div class="legend">
            <span class="legend-item"><i class="swatch on-data"></i>on_data</span>
            <span class="legend-item"><i class="swatch on-start"></i>on_start</span>
            <span class="legend-item"><i class="swatch on-finish"></i>on_finish</span>
          </div>
        </div>
      </template>

      <el-empty v-if="canvas.nodes.length === 0 && !loadError" :description="loading ? '正在读取运行实例' : '未获取到可视化节点'" />

      <div v-if="canvas.nodes.length" class="canvas-wrap" :style="{ background: canvasBackground }">
        <svg :width="canvas.width" :height="canvas.height" :viewBox="`0 0 ${canvas.width} ${canvas.height}`">
          <defs>
            <marker id="arrow" markerWidth="8" markerHeight="8" refX="7" refY="4" orient="auto" markerUnits="strokeWidth">
              <path d="M 0 0 L 8 4 L 0 8 z" :fill="edgeArrowColor" />
            </marker>
          </defs>

          <g class="edge-layer">
            <g v-for="edge in canvas.edges" :key="edge.id">
              <path
                :d="edge.path"
                :stroke="edgeColor(edge)"
                :stroke-dasharray="edgeDash(edge)"
                :stroke-width="edgeWidth(edge)"
                fill="none"
                marker-end="url(#arrow)"
              />
              <text
                v-if="edge.label"
                :x="edge.labelX"
                :y="edge.labelY"
                class="edge-label"
              >
                {{ edge.label }}
              </text>
            </g>
          </g>

          <g class="node-layer">
            <g
              v-for="node in canvas.nodes"
              :key="node.id" role="button" tabindex="0" :aria-label="'查看节点 ' + (node.name || node.id)" class="runtime-node"
              @click="openNode(node)" @keydown.enter.prevent="openNode(node)" @keydown.space.prevent="openNode(node)"
              :transform="`translate(${node.x}, ${node.y})`"
            >
              <rect
                :width="NODE_W"
                :height="NODE_H"
                :rx="6"
                :fill="nodeFill(node)"
                :stroke="nodeStroke(node)"
                stroke-width="1.5"
              />
              <text x="10" y="16" class="node-kind">{{ node.kind || 'unknown' }}</text>
              <text x="10" y="30" class="node-name">{{ truncate(node.name || node.id, 18) }}</text>
              <text x="10" y="43" class="node-id">{{ truncate(node.id, 22) }}</text>
              <text x="10" y="57" class="node-meta">
                sql_index={{ normalizeSqlIndex(node.sql_index) }}
                <tspan v-if="node.phase"> · {{ node.phase }}</tspan>
              </text>
              <text x="10" y="71" class="node-metrics">
                p={{ Number(node.processed_rows || 0) }} / o={{ Number(node.output_rows || 0) }}
              </text>
              <text v-if="node.error_message" x="10" y="85" class="node-error">
                执行失败 · 查看节点详情
              </text>
            </g>
          </g>
        </svg>
      </div>
    </el-card>
  </div>
</template>

<script setup>
import { computed, onMounted, onUnmounted, ref } from 'vue'
import { useRoute, useRouter } from 'vue-router'
import { Refresh } from '@element-plus/icons-vue'
import UiDetails from '../components/UiDetails.vue'
import UiFeedback from '../components/UiFeedback.vue'
import { showJsonReading } from '../utils/semanticJsonDialog.js'
import api from '../api'

const NODE_W = 180
const NODE_H = 96
const PAD_X = 20
const PAD_Y = 16
const H_GAP = 60
const V_GAP = 16
const CONTROL_TOP_GAP = 46

const route = useRoute()
const router = useRouter()
const taskId = computed(() => String(route.params.taskId || ''))
const isDarkTheme = ref(document.documentElement.classList.contains('dark'))

const loading = ref(false), loadError = ref('')
let nodeReader
const openNode = node => { nodeReader = showJsonReading({ title: '节点 ' + (node.name || node.id), value: node }) }
const graph = ref(null)
const cursor = ref(0)
const events = ref([])
let pollTimer = null
let themeObserver = null

const isTerminal = (status) => {
  const s = String(status || '').toLowerCase()
  return ['completed', 'failed', 'stopped', 'cancelled', 'timeout'].includes(s)
}

const statusTag = (status) => {
  const s = String(status || '').toLowerCase()
  if (s === 'completed' || s === 'stopped' || s === 'done') return 'success'
  if (s === 'running' || s === 'pending' || s === 'created' || s === 'preparing' || s === 'submitted' || s === 'active' || s === 'idle') return 'warning'
  return 'danger'
}

const normalizeSqlIndex = (value) => {
  if (Number.isInteger(value)) return value
  if (typeof value === 'number' && Number.isFinite(value)) return Math.trunc(value)
  return -1
}

const truncate = (text, max = 24) => {
  const s = String(text || '')
  if (s.length <= max) return s
  return s.slice(0, max - 1) + '…'
}

const meta = computed(() => ({
  status: graph.value?.status || 'unknown',
  taskKind: graph.value?.task_kind || 'unknown',
  runtimeKind: graph.value?.runtime_kind || 'unknown',
  snapshotTimeMs: Number(graph.value?.snapshot_time_ms || 0)
}))

const snapshotTimeText = computed(() => {
  const ts = meta.value.snapshotTimeMs
  if (!Number.isFinite(ts) || ts <= 0) return '-'
  return new Date(ts).toLocaleString()
})

const splitSqlText = (text) => {
  const parts = String(text || '')
    .split(';')
    .map((s) => s.trim())
    .filter((s) => s.length > 0)
  return parts
}

const runtimeSqls = computed(() => {
  const fromArray = Array.isArray(graph.value?.sqls)
    ? graph.value.sqls.map((s) => String(s || '').trim()).filter((s) => s.length > 0)
    : []
  if (fromArray.length > 0) return fromArray
  const raw = String(graph.value?.sql_text || '').trim()
  if (!raw) return []
  return splitSqlText(raw)
})

const canvasBackground = computed(() => {
  if (isDarkTheme.value) {
    return 'radial-gradient(circle at 16% 18%, #1e293b 0%, #0f172a 48%, #0b1220 100%)'
  }
  return 'radial-gradient(circle at 20% 20%, #f8fbff 0%, #ffffff 48%, #f8fafc 100%)'
})

const edgeArrowColor = computed(() => (isDarkTheme.value ? '#94a3b8' : '#64748b'))

const normalizedNodes = computed(() => {
  const list = Array.isArray(graph.value?.nodes) ? graph.value.nodes.slice() : []
  if (list.length > 0) {
    return list.sort((a, b) => {
      const ai = normalizeSqlIndex(a?.sql_index)
      const bi = normalizeSqlIndex(b?.sql_index)
      if (ai !== bi) return ai - bi
      return String(a?.id || '').localeCompare(String(b?.id || ''))
    })
  }
  if (!graph.value) return []
  return [{
    id: String(taskId.value),
    kind: 'operator',
    name: graph.value?.task_kind === 'batch' ? 'batch_worker' : 'operator',
    sql_index: 0,
    status: graph.value?.status || 'unknown',
    phase: '',
    processed_rows: 0,
    output_rows: 0,
    error_message: graph.value?.error_message || ''
  }]
})

const normalizedEdges = computed(() => {
  const list = Array.isArray(graph.value?.edges) ? graph.value.edges.slice() : []
  return list.sort((a, b) => String(a?.id || '').localeCompare(String(b?.id || '')))
})

const isControlEdge = (edge) => {
  const kind = String(edge?.edge_kind || '').toLowerCase()
  if (kind === 'control') return true
  const trigger = String(edge?.trigger || '').toLowerCase()
  return trigger === 'on_finish' || trigger === 'on_start'
}

const isDefaultTransferOperator = (node) => {
  const kind = String(node?.kind || '').toLowerCase()
  const name = String(node?.name || '').trim().toLowerCase()
  return kind === 'operator' && name === 'transfer'
}

const parseHubChild = (channelName) => {
  const m = String(channelName || '').match(/^(stream_hub\.[^\[]+)\[(\d+|\*)\]$/)
  if (!m) return null
  return {
    hubName: m[1],
    selector: `[${m[2]}]`
  }
}

const statusRank = (status) => {
  const s = String(status || '').toLowerCase()
  if (s === 'failed' || s === 'timeout') return 5
  if (s === 'cancelled') return 4
  if (s === 'completed' || s === 'stopped' || s === 'done') return 3
  if (s === 'running' || s === 'stopping' || s === 'active' || s === 'preparing' || s === 'created') return 2
  if (s === 'pending' || s === 'idle') return 1
  return 0
}

const buildSemanticGraph = (rawNodes, rawEdges) => {
  const nodeMap = new Map()
  rawNodes.forEach((n) => nodeMap.set(String(n.id), { ...n }))

  const edges = rawEdges
    .map((e) => ({
      ...e,
      from: String(e?.from || ''),
      to: String(e?.to || '')
    }))
    .filter((e) => nodeMap.has(e.from) && nodeMap.has(e.to))

  const dataEdges = edges.filter((e) => !isControlEdge(e))
  const controlEdges = edges.filter((e) => isControlEdge(e))

  const dataIn = new Map()
  const dataOut = new Map()
  dataEdges.forEach((e) => {
    if (!dataIn.has(e.to)) dataIn.set(e.to, [])
    if (!dataOut.has(e.from)) dataOut.set(e.from, [])
    dataIn.get(e.to).push(e)
    dataOut.get(e.from).push(e)
  })

  const controlTouched = new Set()
  controlEdges.forEach((e) => {
    controlTouched.add(e.from)
    controlTouched.add(e.to)
  })

  const collapsedOps = new Map()
  nodeMap.forEach((node, nodeId) => {
    if (!isDefaultTransferOperator(node)) return
    if (controlTouched.has(nodeId)) return
    const incoming = dataIn.get(nodeId) || []
    const outgoing = dataOut.get(nodeId) || []
    if (incoming.length !== 1 || outgoing.length !== 1) return
    const inEdge = incoming[0]
    const outEdge = outgoing[0]
    if (inEdge.from === outEdge.to) return
    collapsedOps.set(nodeId, { inEdge, outEdge })
  })

  const keptDataEdges = []
  dataEdges.forEach((e) => {
    if (collapsedOps.has(e.from) || collapsedOps.has(e.to)) return
    keptDataEdges.push({ ...e })
  })
  collapsedOps.forEach((pair, opId) => {
    keptDataEdges.push({
      id: `edge:collapsed:${opId}`,
      from: pair.inEdge.from,
      to: pair.outEdge.to,
      edge_kind: 'data',
      trigger: 'on_data',
      status: pair.outEdge.status || pair.inEdge.status || '',
      rows: Number(pair.outEdge.rows || pair.inEdge.rows || 0),
      fire_count: Number(pair.outEdge.fire_count || 0),
      last_fire_at_ms: Number(pair.outEdge.last_fire_at_ms || 0)
    })
  })

  const semanticNodes = []
  nodeMap.forEach((node, nodeId) => {
    if (collapsedOps.has(nodeId)) return
    semanticNodes.push({ ...node })
  })

  const semanticNodeMap = new Map()
  semanticNodes.forEach((n) => semanticNodeMap.set(String(n.id), n))

  const childToHub = new Map()
  const hubMetricsById = new Map()
  semanticNodes.forEach((n) => {
    if (String(n.kind || '').toLowerCase() !== 'channel') return
    const parsed = parseHubChild(n.name)
    if (!parsed) return
    const childId = String(n.id)
    const hubId = `channel:${parsed.hubName}`
    childToHub.set(childId, { hubId, hubName: parsed.hubName, selector: parsed.selector })

    if (!semanticNodeMap.has(hubId)) {
      const syntheticHub = {
        ...n,
        id: hubId,
        name: parsed.hubName
      }
      semanticNodes.push(syntheticHub)
      semanticNodeMap.set(hubId, syntheticHub)
    }
    if (!hubMetricsById.has(hubId)) {
      hubMetricsById.set(hubId, {
        status: semanticNodeMap.get(hubId).status || 'pending',
        processed_rows: Number(semanticNodeMap.get(hubId).processed_rows || 0),
        output_rows: Number(semanticNodeMap.get(hubId).output_rows || 0)
      })
    }
    const aggr = hubMetricsById.get(hubId)
    if (statusRank(n.status) > statusRank(aggr.status)) aggr.status = n.status
    aggr.processed_rows = Math.max(aggr.processed_rows, Number(n.processed_rows || 0))
    aggr.output_rows = Math.max(aggr.output_rows, Number(n.output_rows || 0))
  })

  hubMetricsById.forEach((aggr, hubId) => {
    const hub = semanticNodeMap.get(hubId)
    if (!hub) return
    hub.status = aggr.status
    hub.processed_rows = aggr.processed_rows
    hub.output_rows = aggr.output_rows
  })

  const visibleNodes = semanticNodes.filter((n) => !childToHub.has(String(n.id)))
  const visibleNodeMap = new Map()
  visibleNodes.forEach((n) => visibleNodeMap.set(String(n.id), n))

  const transformedEdges = []
  for (const e of keptDataEdges) {
    let from = String(e.from)
    let to = String(e.to)
    let branchLabel = ''

    const fromHub = childToHub.get(from)
    if (fromHub) {
      from = fromHub.hubId
      branchLabel = fromHub.selector
    }

    const toHub = childToHub.get(to)
    if (toHub) {
      to = toHub.hubId
      if (!branchLabel) branchLabel = toHub.selector
    }

    if (!visibleNodeMap.has(from) || !visibleNodeMap.has(to)) continue
    transformedEdges.push({
      ...e,
      from,
      to,
      branch_label: branchLabel
    })
  }

  for (const e of controlEdges) {
    const from = String(e.from)
    const to = String(e.to)
    if (!visibleNodeMap.has(from) || !visibleNodeMap.has(to)) continue
    transformedEdges.push({
      ...e,
      from,
      to
    })
  }

  const dedup = new Map()
  transformedEdges.forEach((e) => {
    const key = [String(e.edge_kind || ''), String(e.trigger || ''), e.from, e.to, String(e.branch_label || '')].join('|')
    if (!dedup.has(key)) {
      dedup.set(key, { ...e })
      return
    }
    const prev = dedup.get(key)
    if (statusRank(e.status) > statusRank(prev.status)) prev.status = e.status
    prev.rows = Math.max(Number(prev.rows || 0), Number(e.rows || 0))
    prev.fire_count = Math.max(Number(prev.fire_count || 0), Number(e.fire_count || 0))
    prev.last_fire_at_ms = Math.max(Number(prev.last_fire_at_ms || 0), Number(e.last_fire_at_ms || 0))
  })

  const finalEdges = [...dedup.values()].sort((a, b) => String(a.id || '').localeCompare(String(b.id || '')))
  const finalNodes = visibleNodes.sort((a, b) => String(a.id || '').localeCompare(String(b.id || '')))
  return { nodes: finalNodes, edges: finalEdges }
}

const canvas = computed(() => {
  const semantic = buildSemanticGraph(normalizedNodes.value, normalizedEdges.value)
  const nodes = semantic.nodes
  const edges = semantic.edges
  if (nodes.length === 0) {
    return { width: 800, height: 420, nodes: [], edges: [] }
  }

  const nodeMap = new Map()
  nodes.forEach((n) => nodeMap.set(String(n.id), n))

  const indegree = new Map()
  const adj = new Map()
  nodes.forEach((n) => {
    const id = String(n.id)
    indegree.set(id, 0)
    adj.set(id, [])
  })

  const validEdges = []
  edges.forEach((e) => {
    const from = String(e?.from || '')
    const to = String(e?.to || '')
    if (!nodeMap.has(from) || !nodeMap.has(to)) return
    validEdges.push({ ...e, from, to })
  })

  const layoutEdges = validEdges.filter((e) => !isControlEdge(e))
  layoutEdges.forEach((e) => {
    adj.get(e.from).push(e.to)
    indegree.set(e.to, (indegree.get(e.to) || 0) + 1)
  })

  const level = new Map()
  const queue = [...indegree.entries()]
    .filter(([, v]) => v === 0)
    .map(([id]) => id)
    .sort((a, b) => a.localeCompare(b))

  const indegreeWork = new Map(indegree)
  queue.forEach((id) => level.set(id, 0))

  while (queue.length > 0) {
    const cur = queue.shift()
    const curLevel = level.get(cur) || 0
    const nexts = adj.get(cur) || []
    for (const to of nexts) {
      const candidate = curLevel + 1
      level.set(to, Math.max(level.get(to) || 0, candidate))
      indegreeWork.set(to, (indegreeWork.get(to) || 1) - 1)
      if (indegreeWork.get(to) === 0) {
        queue.push(to)
      }
    }
    queue.sort((a, b) => a.localeCompare(b))
  }

  nodes.forEach((n) => {
    const id = String(n.id)
    if (!level.has(id)) level.set(id, 0)
  })

  const buckets = new Map()
  nodes.forEach((n) => {
    const id = String(n.id)
    const lv = level.get(id) || 0
    if (!buckets.has(lv)) buckets.set(lv, [])
    buckets.get(lv).push(n)
  })

  const cols = [...buckets.keys()].sort((a, b) => a - b)
  cols.forEach((c) => {
    buckets.get(c).sort((a, b) => String(a.id).localeCompare(String(b.id)))
  })

  let maxRows = 0
  cols.forEach((c) => {
    maxRows = Math.max(maxRows, buckets.get(c).length)
  })
  const hasControl = validEdges.some((e) => isControlEdge(e))
  const topGap = hasControl ? CONTROL_TOP_GAP : 0
  const width = Math.max(640, PAD_X * 2 + cols.length * NODE_W + Math.max(0, cols.length - 1) * H_GAP)
  const height = Math.max(380, PAD_Y * 2 + topGap + maxRows * NODE_H + Math.max(0, maxRows - 1) * V_GAP)

  const pos = new Map()
  cols.forEach((c, colIndex) => {
    const colNodes = buckets.get(c)
    colNodes.forEach((n, rowIndex) => {
      const x = PAD_X + colIndex * (NODE_W + H_GAP)
      const y = PAD_Y + topGap + rowIndex * (NODE_H + V_GAP)
      pos.set(String(n.id), { x, y })
    })
  })

  const renderNodes = nodes.map((n) => {
    const p = pos.get(String(n.id)) || { x: PAD_X, y: PAD_Y }
    return { ...n, x: p.x, y: p.y }
  })

  const renderEdges = validEdges.map((e) => {
    const fromPos = pos.get(e.from)
    const toPos = pos.get(e.to)
    if (!fromPos || !toPos) {
      return {
        ...e,
        path: '',
        labelX: 0,
        labelY: 0,
        label: ''
      }
    }

    if (isControlEdge(e)) {
      const sx = fromPos.x + NODE_W / 2
      const sy = fromPos.y - 8
      const tx = toPos.x + NODE_W / 2
      const ty = toPos.y - 8
      const midY = Math.max(PAD_Y + 6, Math.min(sy, ty) - 26)
      const d = `M ${sx} ${sy} C ${sx} ${midY}, ${tx} ${midY}, ${tx} ${ty}`
      return {
        ...e,
        path: d,
        labelX: (sx + tx) / 2,
        labelY: Math.max(PAD_Y + 2, midY - 4),
        label: String(e.trigger || '')
      }
    }

    const sx = fromPos.x + NODE_W
    const sy = fromPos.y + NODE_H / 2
    const tx = toPos.x
    const ty = toPos.y + NODE_H / 2
    const delta = Math.max(22, Math.abs(tx - sx) * 0.24)
    const c1x = sx + delta
    const c2x = tx - delta
    const d = `M ${sx} ${sy} C ${c1x} ${sy}, ${c2x} ${ty}, ${tx} ${ty}`

    return {
      ...e,
      path: d,
      labelX: (sx + tx) / 2,
      labelY: (sy + ty) / 2 - 6,
      label: String(e.branch_label || '')
    }
  })

  return { width, height, nodes: renderNodes, edges: renderEdges }
})

const nodeFill = (node) => {
  if (isDarkTheme.value) {
    const kind = String(node?.kind || '').toLowerCase()
    if (kind === 'channel') return '#0b3e49'
    if (kind === 'operator') return '#3a2554'
    if (kind === 'control') return '#4a3415'
    return '#263244'
  }
  const kind = String(node?.kind || '').toLowerCase()
  if (kind === 'channel') return '#ecfeff'
  if (kind === 'operator') return '#eff6ff'
  if (kind === 'control') return '#fffbeb'
  return '#f8fafc'
}

const nodeStroke = (node) => {
  const status = String(node?.status || '').toLowerCase()
  if (status === 'completed' || status === 'stopped' || status === 'done') return '#16a34a'
  if (status === 'running' || status === 'pending' || status === 'active' || status === 'created' || status === 'preparing') return '#f59e0b'
  return '#ef4444'
}

const edgeColor = (edge) => {
  const status = String(edge?.status || '').toLowerCase()
  if (status === 'blocked') return '#ef4444'
  const trigger = String(edge?.trigger || 'on_data').toLowerCase()
  if (trigger === 'on_start') return '#64748b'
  if (trigger === 'on_finish') return '#16a34a'
  return '#2563eb'
}

const edgeDash = (edge) => {
  const trigger = String(edge?.trigger || 'on_data').toLowerCase()
  if (trigger === 'on_start') return '6 5'
  if (trigger === 'on_finish') return '3 5'
  return ''
}

const edgeWidth = (edge) => {
  const status = String(edge?.status || '').toLowerCase()
  if (status === 'active') return 2.6
  return 1.8
}

const stopPolling = () => {
  if (pollTimer) {
    clearInterval(pollTimer)
    pollTimer = null
  }
}

const loadRuntimeGraph = async ({ resetCursor = false } = {}) => {
  if (!taskId.value) return
  if (resetCursor) {
    cursor.value = 0
    events.value = []
  }
  loading.value = true
  try {
    const res = await api.getTaskRuntimeGraph(taskId.value, cursor.value, true)
    const payload = res?.data || {}
    graph.value = payload; loadError.value = ''

    const batch = Array.isArray(payload.events) ? payload.events : []
    if (batch.length > 0) {
      events.value = [...events.value, ...batch].slice(-200)
    }

    const nextCursor = payload?.next_cursor
    if (Number.isFinite(nextCursor) && nextCursor >= 0) {
      cursor.value = Number(nextCursor)
    }
  } catch (error) {
    loadError.value = error?.response?.data?.error || error?.message || '未知错误'
  } finally {
    loading.value = false
  }
}

const refreshNow = async () => {
  await loadRuntimeGraph({ resetCursor: true })
}

const startPolling = () => {
  if (pollTimer) return
  pollTimer = setInterval(async () => {
    await loadRuntimeGraph()
    if (isTerminal(graph.value?.status)) {
      stopPolling()
    }
  }, 2000)
}

const goBack = () => {
  router.push('/tasks')
}

onMounted(async () => {
  const syncTheme = () => {
    isDarkTheme.value = document.documentElement.classList.contains('dark')
  }
  syncTheme()
  themeObserver = new MutationObserver(syncTheme)
  themeObserver.observe(document.documentElement, {
    attributes: true,
    attributeFilter: ['class']
  })

  await loadRuntimeGraph({ resetCursor: true })
  if (!isTerminal(graph.value?.status)) {
    startPolling()
  }
})

onUnmounted(() => {
  nodeReader?.close()
  stopPolling()
  if (themeObserver) {
    themeObserver.disconnect()
    themeObserver = null
  }
})
</script>

<style scoped>
.task-runtime {
  display: flex;
  flex-direction: column;
  gap: 16px;
}

.runtime-header {
  display: flex;
  align-items: flex-start;
  justify-content: space-between;
  gap: 16px; flex-wrap: wrap;
}

.page-title {
  margin: 0;
  font-size: 24px;
  font-weight: 600;
}

.actions {
  display: flex;
  gap: 8px;
}

.card-title {
  font-weight: 600;
}

.graph-title-row {
  display: flex;
  justify-content: space-between;
  align-items: center;
  gap: 12px;
}

.legend {
  display: flex;
  align-items: center;
  gap: 10px;
  flex-wrap: wrap;
}

.legend-item {
  display: inline-flex;
  align-items: center;
  gap: 6px;
  color: var(--text-secondary);
  font-size: 12px;
}

.swatch {
  width: 20px;
  height: 2px;
  display: inline-block;
}

.swatch.on-data {
  background: #2563eb;
}

.swatch.on-start {
  background: #64748b;
  border-top: 1px dashed #64748b;
  height: 0;
}

.swatch.on-finish {
  background: #16a34a;
  border-top: 1px dashed #16a34a;
  height: 0;
}

.canvas-wrap {
  overflow: auto;
  border: 1px solid var(--border-color);
  border-radius: 6px;
}

svg {
  display: block;
}

.node-kind {
  font-size: 12px;
  font-weight: 700;
  fill: var(--text-secondary);
}

.node-name {
  font-size: 12px;
  font-weight: 700;
  fill: var(--text-primary);
}

.node-id {
  font-size: 12px;
  fill: var(--text-secondary);
}

.node-meta,
.node-metrics {
  font-size: 12px;
  fill: var(--text-primary);
}

.node-error {
  font-size: 12px;
  fill: var(--danger);
}

.edge-label {
  font-size: 12px;
  fill: var(--text-secondary);
  text-anchor: middle;
}

@media (max-width: 900px) {
  .runtime-header {
    flex-direction: column;
    align-items: stretch;
  }

  .actions {
    justify-content: flex-start;
  }

  .graph-title-row {
    flex-direction: column;
    align-items: flex-start;
  }
}
.runtime-node { cursor: pointer; } .runtime-node:focus-visible { outline: 2px solid var(--accent); outline-offset: 4px; }
.runtime-facts { display: grid; grid-template-columns: 120px minmax(0, 1fr); gap: 12px; } .runtime-facts dd { margin: 0; overflow-wrap: anywhere; }
</style>
