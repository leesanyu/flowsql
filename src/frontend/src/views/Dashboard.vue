<template>
  <div class="dashboard">
    <h1 class="page-title">仪表盘</h1>
    <UiFeedback :message="loadError" title="概览加载失败" :retry="loadData" />

    <el-row :gutter="24" class="stats-row" v-loading="loading">
      <el-col :span="8" :style="{ height: '100%' }">
        <router-link class="stat-card" to="/channels">
          <div class="stat-content">
            <el-icon class="stat-icon"><Connection /></el-icon>
            <div class="stat-info">
              <div class="stat-value">{{ stats.channels ?? '—' }}</div>
              <div class="stat-label">通道总数</div>
            </div>
          </div>
        </router-link>
      </el-col>
      <el-col :span="8" :style="{ height: '100%' }">
        <router-link class="stat-card" to="/operators">
          <div class="stat-content">
            <el-icon class="stat-icon"><Operation /></el-icon>
            <div class="stat-info">
              <div class="stat-value">{{ stats.activeOperators ?? '—' }} / {{ stats.totalOperators ?? '—' }}</div>
              <div class="stat-label">活跃算子 / 总数</div>
            </div>
          </div>
        </router-link>
      </el-col>
      <el-col :span="8" :style="{ height: '100%' }">
        <router-link class="stat-card" to="/tasks">
          <div class="stat-content">
            <el-icon class="stat-icon"><Document /></el-icon>
            <div class="stat-info">
              <div class="stat-value">{{ stats.successTasks ?? '—' }} / {{ stats.totalTasks ?? '—' }}</div>
              <div class="stat-label">成功任务 / 总数</div>
            </div>
          </div>
        </router-link>
      </el-col>
    </el-row>

    <el-card class="recent-tasks">
      <template #header>
        <div class="card-header">
          <span>最近任务</span>
        </div>
      </template>
      <el-table v-if="!loadError" :data="recentTasks" style="width: 100%" v-loading="loading">
        <el-table-column prop="id" label="任务ID" width="180" show-overflow-tooltip />
        <el-table-column prop="sql_text" label="SQL" min-width="420" show-overflow-tooltip />
        <el-table-column prop="status" label="状态" width="100">
          <template #default="scope">
            <el-tag :type="taskStatusTag(scope.row.status)">
              {{ scope.row.status }}
            </el-tag>
          </template>
        </el-table-column>
        <el-table-column prop="created_at" label="创建时间" width="180" />
      </el-table>
    </el-card>
  </div>
</template>

<script setup>
import { ref, onMounted } from 'vue'
import { Connection, Operation, Document } from '@element-plus/icons-vue'
import api from '../api'
import UiFeedback from '../components/UiFeedback.vue'

const loading = ref(true), loadError = ref('')
const stats = ref({
  channels: null,
  activeOperators: null,
  totalOperators: null,
  successTasks: null,
  totalTasks: null
})

const recentTasks = ref([])

const parseOperatorActive = (op) => {
  if (!op || typeof op !== 'object') return false
  const v = op.active
  return v === 1 || v === '1' || v === true
}

const taskStatusTag = (status) => {
  if (status === 'completed' || status === 'stopped') return 'success'
  if (status === 'running' || status === 'pending') return 'warning'
  return 'danger'
}

const loadData = async () => {
  loading.value = true; loadError.value = ''
  try {
    const [channelsRes, builtinRes, pythonRes, cppRes, tasksRes] = await Promise.all([
      api.getChannels(),
      api.getOperators('builtin'),
      api.getOperators('python'),
      api.getOperators('cpp'),
      api.getTasks()
    ])

    const channels = Array.isArray(channelsRes.data) ? channelsRes.data : []
    const operators = [
      ...(Array.isArray(builtinRes.data) ? builtinRes.data : []),
      ...(Array.isArray(pythonRes.data) ? pythonRes.data : []),
      ...(Array.isArray(cppRes.data) ? cppRes.data : [])
    ]
    const tasks = Array.isArray(tasksRes.data) ? tasksRes.data : []

    stats.value.channels = channels.length
    stats.value.totalOperators = operators.length
    stats.value.activeOperators = operators.filter(parseOperatorActive).length

    stats.value.totalTasks = tasks.length
    stats.value.successTasks = tasks.filter(t => t.status === 'completed' || t.status === 'stopped').length

    recentTasks.value = tasks.slice(0, 5)
  } catch (error) {
    loadError.value = error.message
    stats.value = Object.fromEntries(Object.keys(stats.value).map(key => [key, null]))
    recentTasks.value = []
  } finally {
    loading.value = false
  }
}

onMounted(() => {
  loadData()
})
</script>

<style scoped>
.stats-row {
  margin-bottom: 24px;
}

.stat-card {
  display: block;
  height: 100%;
  color: var(--text-primary);
  border-bottom: 1px solid var(--border-color);
  padding: 16px 0;
  cursor: pointer;
}

.stat-card:hover {
  border-color: var(--accent);
}

.stat-content {
  display: flex;
  align-items: center;
  padding: 10px;
}

.stat-icon {
  font-size: 48px;
  margin-right: 20px;
  color: var(--accent);
}

.stat-info {
  flex: 1;
}

.stat-value {
  font-size: 28px;
  font-weight: 600;
  color: var(--text-primary);
  margin-bottom: 5px;
}

.stat-label {
  font-size: 14px;
  color: var(--text-secondary);
}

.recent-tasks {
  margin-top: 20px;
}

.card-header {
  font-size: 16px;
  font-weight: 600;
}
</style>
