<template>
  <UiDetails title="恢复详情">
    <dl class="job-recovery">
      <template v-if="decision">
        <dt>运行意愿</dt><dd>{{ job.desired_state === 'running' ? '保持运行' : '已停止' }}</dd>
        <dt>服务重启</dt><dd>{{ job.auto_start ? '允许自动启动' : '不自动启动' }}</dd>
        <dt>故障重试</dt><dd>{{ job.max_retries ? `已用 ${decision.retries} / ${job.max_retries} 次，间隔 ${job.retry_interval_s} 秒` : '已关闭' }}</dd>
        <template v-if="decision.next_retry_at"><dt>{{ decision.state === 'waiting_retry' ? '下次重试' : '下次核对' }}</dt><dd>{{ time(decision.next_retry_at * 1000) }}</dd></template>
        <template v-if="decision.reason"><dt>处理原因</dt><dd>{{ reasons[decision.reason] || decision.reason }}</dd></template>
        <template v-if="decision.last_error"><dt>最近错误</dt><dd>{{ decision.last_error }}</dd></template>
      </template>
      <template v-if="data.method"><dt>恢复方式</dt><dd>{{ methods[data.method] }}</dd></template>
      <template v-if="data.reason"><dt>恢复依据</dt><dd>{{ data.reason }}</dd></template>
      <template v-if="data.gap"><dt>可能缺口</dt><dd>{{ time(data.gap_from_ms) }} 至 {{ time(data.gap_to_ms) }}。停机期间的报文无法补回。</dd></template>
      <template v-if="data.capture_start_ms"><dt>采集起点</dt><dd>{{ time(data.capture_start_ms) }}</dd></template>
      <template v-if="data.previous_run_id"><dt>上次分析运行</dt><dd>{{ data.previous_run_id }}</dd></template>
      <template v-if="data.run_id"><dt>本次算子运行</dt><dd>{{ data.run_id }}</dd></template>
      <template v-if="data.run_status"><dt>结果写入</dt><dd>{{ data.metadata_status === 'known' ? runStates[data.run_status] || '未知' : '元数据尚未确认' }}<span v-if="data.rows_written != null">，已写入 {{ data.rows_written }} 行</span></dd></template>
      <template v-if="data.manifest">
        <dt>窗口检查点</dt><dd><span v-if="data.manifest.generation">第 {{ data.manifest.generation }} 代，</span>{{ windowStates[data.checkpoint_state] || '状态未知' }}</dd>
        <dt>输入批次</dt><dd>{{ data.manifest.source_batch }}</dd>
        <dt>{{ data.checkpoint_state === 'published' ? '已确认位点' : '批次下一位置' }}</dt>
        <dd>{{ data.manifest.positions.map(p => `分区 ${p.partition} 位点 ${p.next_offset}`).join('，') }}</dd>
        <dt>出口确认</dt><dd>{{ windowOutput }}</dd>
        <template v-if="data.manifest.output !== 'none'">
          <dt>发布标识</dt><dd>{{ data.manifest.publication_id }}</dd>
        </template>
      </template>
      <template v-else-if="data.output || data.method"><dt>出口确认</dt><dd>{{ outputs[data.output] || '未知' }}<span v-if="data.confirmed_rows != null">，已确认 {{ data.confirmed_rows }} 行</span></dd></template>
      <template v-if="data.duplicate_risk"><dt>重复风险</dt><dd>跨系统写入可能重复，请核对下游数据。</dd></template>
      <template v-if="data.actual_starts"><dt>实际续读起点</dt><dd>{{ offsets(data.actual_starts) }}</dd></template>
      <template v-if="data.positions"><dt>已确认位点</dt><dd>{{ offsets(data.positions) }}</dd></template>
      <template v-if="data.expected_generation || data.restored_generation != null"><dt>实际恢复代次</dt><dd>{{ data.restored_generation ?? '尚未确认' }}</dd></template>
      <template v-if="data.generation != null"><dt>已发布检查点</dt><dd>{{ data.generation || '尚未发布' }}</dd></template>
      <template v-for="position in data.restored_positions" :key="`start-${position.dataset_id}`">
        <dt>续算起点</dt><dd>{{ position.dataset_id }}，来源代次 {{ position.epoch }}，位置 {{ position.committed_position }}</dd>
      </template>
      <template v-for="position in data.source_positions" :key="position.dataset_id">
        <dt>{{ position.dataset_id }}</dt><dd>来源代次 {{ position.epoch }}，已提交位置 {{ position.committed_position }}</dd>
      </template>
      <template v-if="job.previous_task_id"><dt>前次任务</dt><dd>{{ job.previous_task_id }}</dd></template>
      <template v-if="decision?.task_id"><dt>判定所依据的任务</dt><dd>{{ decision.task_id }}</dd></template>
    </dl>
  </UiDetails>
</template>
<script setup>
import { computed } from 'vue'
import UiDetails from './UiDetails.vue'
const props = defineProps({ job: { type: Object, required: true } })
const decision = computed(() => props.job.recovery)
const data = computed(() => decision.value?.evidence || props.job.evidence || {})
const reasons = { PROCESS_RESTART: '服务重启，正在核对先前运行', completed: '自然完成', stopped: '已停止', stop: '用户停止', cancel: '强制取消', cancelled: '已取消', timeout: '已超时' }
const windowStates = { intent: '批次未完成，交付待核实', candidate: '提交待核实', published: '已发布', stopping: '尾窗排空待核实', stopped: '尾窗已排空' }
const windowOutput = computed(() => {
  const batch = data.value.manifest
  if (batch.output === 'none') return '本批无输出'
  if (batch.output === 'confirmed') return `已确认 ${batch.confirmed_rows} 行`
  return '交付未知，请核对出口'
})
const methods = { window_checkpoint: '窗口检查点续算', initial_start: '按原条件重试', live_capture: '从当前时刻采集', kafka_offsets: '按已提交位点续读', checkpoint: '从托管检查点续算' }
const runStates = { writing: '写入中', completed: '已完成', incomplete: '未完成' }
const outputs = { none: '尚未写入', pending: '尚未确认', unknown: '未知', confirmed: '已确认', isolated_run: '按运行独立保存', new_dataframe: '新建数据帧', checkpoint_committed: '与检查点一同提交' }
const time = ms => ms == null ? '未知' : new Date(ms).toLocaleString('zh-CN', { hour12: false })
const offsets = items => items.map(p => `分区 ${p.partition} 从 ${p.next_offset} 开始`).join('，')
</script>
<style scoped>
.job-recovery { display: grid; grid-template-columns: minmax(0, 8em) minmax(0, 1fr); gap: 12px 16px; margin: 0; line-height: 1.6; overflow-wrap: anywhere; }
.job-recovery dt { color: var(--el-text-color-secondary); }
.job-recovery dd { margin: 0; }
@media (max-width: 480px) {
  .job-recovery { grid-template-columns: minmax(0, 1fr); gap: 4px; }
  .job-recovery dd { margin-bottom: 8px; }
}
</style>
