<template>
  <el-dialog :model-value="modelValue" :title="job ? '编辑长期任务' : '保存为长期任务'" width="720px"
    :close-on-click-modal="false" @update:model-value="$emit('update:modelValue', $event)">
    <el-form label-position="top" @submit.prevent="save">
      <el-form-item label="名称" :error="invalidName ? '请输入名称' : ''">
        <el-input v-model="form.name" aria-label="长期任务名称" autofocus />
      </el-form-item>
      <el-form-item label="SQL">
        <el-input v-model="form.sql_text" type="textarea" :rows="8" aria-label="长期任务 SQL" />
      </el-form-item>
      <el-form-item label="超时（秒，0 表示不限时）">
        <el-input-number v-model="form.timeout_s" :min="0" :max="2147483647" :precision="0" aria-label="超时秒数" />
      </el-form-item>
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
const props = defineProps({ modelValue: Boolean, job: Object, sqlText: { type: String, default: '' } })
const emit = defineEmits(['update:modelValue', 'saved'])
const form = reactive({ name: props.job?.name || '', sql_text: props.job?.sql_text ?? props.sqlText, timeout_s: props.job?.timeout_s || 0 })
const saving = ref(false), error = ref(''), invalidName = ref(false)
async function save() {
  invalidName.value = !form.name.trim()
  if (invalidName.value || saving.value) return
  saving.value = true; error.value = ''
  try {
    const payload = { ...form, timeout_s: form.timeout_s ?? 0 }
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
