<template>
  <div class="ui-toolbar" role="status">
    <UiDetails title="连接验证设置"><label>验证预算（秒） <el-input-number :model-value="modelValue" :min="1" :max="30" :precision="0" @update:model-value="$emit('update:modelValue', $event)" /></label></UiDetails>
    <span v-if="testing">{{ subject }} · 连接验证进行中</span>
    <el-button v-if="testing" @click="$emit('cancel')">取消验证</el-button>
    <template v-if="result && !testing">
      <span>{{ subject }} · {{ result.code === 'CANCELLED' ? '验证已取消' : ({ passed: '连接验证通过', failed: '验证失败', cancelled: '验证已取消', timeout: '验证超时' })[result.status] || result.status }} · 读写权限未验证</span>
      <UiDetails title="连接验证详情"><pre>{{ JSON.stringify(result, null, 2) }}</pre><p>此验证只检查认证和元数据；读权限和写权限均未验证。</p></UiDetails>
    </template>
  </div>
</template>
<script setup>
import UiDetails from './UiDetails.vue'
defineProps({ modelValue: Number, testing: Boolean, result: Object, subject: String })
defineEmits(['update:modelValue', 'cancel'])
</script>
