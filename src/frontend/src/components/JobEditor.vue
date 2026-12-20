<template>
  <el-dialog :model-value="modelValue" :title="job ? '编辑长期任务' : '保存为长期任务'" width="720px"
    :close-on-click-modal="false" @update:model-value="$emit('update:modelValue', $event)">
    <el-form label-position="top" @submit.prevent="save">
      <el-form-item label="名称" :error="invalidName ? '请输入名称' : ''">
        <el-input v-model="form.name" aria-label="长期任务名称" autofocus />
      </el-form-item>
      <el-form-item label="SQL">
        <el-input v-model="form.sql_text" type="textarea" :rows="5" aria-label="长期任务 SQL" />
      </el-form-item>
      <el-form-item label="超时（秒，0 表示不限时）">
        <el-input-number v-model="form.timeout_s" :min="0" :max="2147483647" :precision="0" aria-label="超时秒数" />
      </el-form-item>
      <div class="strategy-options">
        <el-checkbox v-model="form.auto_start" aria-label="服务重启后自动启动">服务重启后自动启动</el-checkbox>
        <el-checkbox v-model="retry" aria-label="启用故障重试">启用故障重试</el-checkbox>
        <UiDetails title="恢复方式与限制" :label="form.auto_start || retry ? '可能缺失或重复，查看恢复限制' : '恢复方式与限制'">
          <p>保存策略后仍需手动启动。主动停止、取消或超时后不会自启。</p>
          <p>实时采集会从当前时刻开始，停机期间可能缺失报文。NPM 使用新会话。Kafka 需确认位点和输出，跨系统写入可能重复。托管基线需有相容的检查点。</p>
          <p>仅在网卡暂时无法打开、尚未读取输入且没有写入时重试。独占消费的结构化 Kafka 固定窗口直写 Kafka 事件时，使用 after_success 且检查点核验通过可自动续算。交付未知或位点不符时需人工核对。</p>
        </UiDetails>
      </div>
      <div v-if="retry" class="retry-fields">
        <el-form-item label="最多重试次数" :error="invalidRetry && !form.max_retries ? '请输入正整数' : ''">
          <el-input-number v-model="form.max_retries" :min="1" :max="2147483647" :precision="0" aria-label="最多重试次数" />
        </el-form-item>
        <el-form-item label="重试间隔（秒）" :error="invalidRetry && !form.retry_interval_s ? '请输入正整数' : ''">
          <el-input-number v-model="form.retry_interval_s" :min="1" :max="2147483647" :precision="0" aria-label="重试间隔秒数" />
        </el-form-item>
      </div>
      <UiFeedback :message="error" title="任务未保存" />
    </el-form>
    <template #footer>
      <el-button :disabled="saving" @click="$emit('update:modelValue', false)">取消</el-button>
      <el-button type="primary" :loading="saving" @click="save">保存</el-button>
    </template>
  </el-dialog>
</template>
<script setup>
import { reactive, ref } from 'vue'
import api from '../api'
import UiFeedback from './UiFeedback.vue'
import UiDetails from './UiDetails.vue'
const props = defineProps({ modelValue: Boolean, job: Object, sqlText: { type: String, default: '' } })
const emit = defineEmits(['update:modelValue', 'saved'])
const form = reactive({ name: props.job?.name || '', sql_text: props.job?.sql_text ?? props.sqlText, timeout_s: props.job?.timeout_s || 0,
  auto_start: props.job?.auto_start ?? false, max_retries: props.job?.max_retries || 3, retry_interval_s: props.job?.retry_interval_s || 60 })
const retry = ref(!!props.job?.max_retries), invalidRetry = ref(false)
const saving = ref(false), error = ref(''), invalidName = ref(false)
async function save() {
  invalidName.value = !form.name.trim()
  invalidRetry.value = retry.value && (!form.max_retries || !form.retry_interval_s)
  if (invalidName.value || invalidRetry.value || saving.value) return
  saving.value = true; error.value = ''
  try {
    const payload = { ...form, timeout_s: form.timeout_s ?? 0 }
    if (!retry.value) { payload.max_retries = 0; payload.retry_interval_s = 0 }
    const response = props.job
      ? await api.updateJob({ ...payload, job_id: props.job.job_id, revision: props.job.revision })
      : await api.createJob(payload)
    emit('saved', response.data); emit('update:modelValue', false)
  } catch (e) {
    const issue = e.response?.data?.error
    error.value = issue?.message || (typeof issue === 'string' ? issue : e.message)
  } finally { saving.value = false }
}
</script>
<style scoped>
.strategy-options, .retry-fields { display: flex; flex-wrap: wrap; align-items: center; gap: 8px 24px; }
.strategy-options { margin-bottom: 12px; }
.strategy-options .el-checkbox { margin: 0; }
</style>
