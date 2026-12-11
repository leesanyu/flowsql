<template>
  <span v-if="message" class="ui-status" :data-tone="tone" role="status">
    <span>{{ title }}</span>
    <UiDetails :title="title" label="详情"><div class="ui-error-body">{{ message }}</div></UiDetails>
    <el-button v-if="retry" link @click="retry">重试</el-button>
  </span>
</template>
<script setup>
import UiDetails from './UiDetails.vue'
defineProps({ message: String, title: { type: String, default: '操作未完成' }, tone: { type: String, default: 'danger' }, retry: Function })
</script>
