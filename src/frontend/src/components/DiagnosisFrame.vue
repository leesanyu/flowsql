<template>
  <section class="diagnosis-host">
    <iframe ref="frame" src="/diagnosis/?embed=1" title="智能诊断" />
  </section>
</template>
<script setup>
import { ref, watch, onMounted, onUnmounted } from 'vue'
const props = defineProps({ handoff: Object, theme: String })
const emit = defineEmits(['return', 'session'])
const frame = ref(null)
let ready = false
const send = () => {
  if (ready && props.handoff) frame.value.contentWindow.postMessage({ type: 'diagnosis-handoff', payload: JSON.parse(JSON.stringify(props.handoff)) }, location.origin)
}
const sendTheme = () => {
  if (ready) frame.value.contentWindow.postMessage({ type: 'diagnosis-theme', payload: { theme: props.theme } }, location.origin)
}
const receive = (event) => {
  if (event.origin !== location.origin || event.source !== frame.value?.contentWindow) return
  if (event.data?.type === 'diagnosis-ready') { ready = true; sendTheme(); send() }
  if (event.data?.type === 'diagnosis-return') emit('return')
  if (event.data?.type === 'diagnosis-session') emit('session', event.data.payload.session_id)
}
watch(() => props.handoff, send)
watch(() => props.theme, sendTheme)
onMounted(() => window.addEventListener('message', receive))
onUnmounted(() => window.removeEventListener('message', receive))
</script>
<style scoped>
.diagnosis-host, iframe { height: 100%; width: 100%; border: 0; display: block; min-height: 0; }
</style>
