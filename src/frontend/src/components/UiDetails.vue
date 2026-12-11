<template>
  <span class="ui-details">
    <el-button class="ui-help-trigger" link :aria-label="title" :aria-expanded="visible" aria-haspopup="dialog" @click="visible = true">{{ label || title }}</el-button>
    <el-dialog v-model="visible" :title="title" width="720px" class="ui-detail-dialog" append-to-body @open="$emit('open')" @closed="$emit('closed')">
      <div class="ui-detail-body ui-native-form"><slot /></div>
    </el-dialog>
  </span>
</template>
<script setup>
import { ref } from 'vue'
defineProps({ title: { type: String, required: true }, label: String })
const visible = ref(false)
defineEmits(['open', 'closed'])
defineExpose({ open: visible })
</script>
