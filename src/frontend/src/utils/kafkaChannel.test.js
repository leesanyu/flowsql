// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
import assert from 'node:assert/strict'
import test from 'node:test'
import { connectionDraft, channelDraft, buildConnection, buildChannel, blockedReason, kafkaError } from './kafkaChannel.js'
test('packet edit retains uint64 domain and independent directions, validates inputs and budgets', () => {
  const source = { encoding: 'flowsql_packet', stream_id: 'probe-a', observation_domain_id: '18446744073709551615', inputs: [{ source_id: 4294967295, queue_id: 2, source_name: '探针/eth0' }], offset_reset: 'error', commit_policy: 'none', max_packets_per_batch: 9, max_bytes_per_batch: 8192, max_message_bytes: 16384, max_wait_ms: 75 }
  const row = { name: 'packets', connection_name: 'auth', role: 'both', topic: 'packets', consumer_group: 'npm', payload_kind: 'packet', payload_options: { source, sink: {} } }
  const draft = channelDraft(row)
  assert.deepEqual(buildChannel(draft, 7).payload_options, row.payload_options)
  assert.equal(buildChannel(draft, 7).expected_revision, 7)
  draft.packet_source.inputs[0].source_name = 'changed'
  assert.equal(source.inputs[0].source_name, '探针/eth0')
  draft.role = 'sink'; assert.deepEqual(buildChannel(draft).payload_options, { sink: {} }); assert.equal(buildChannel(draft).consumer_group, undefined)
  draft.role = 'source'; assert.equal(buildChannel(draft).payload_options.sink, undefined)
  draft.packet_source.observation_domain_id = '18446744073709551616'; assert.throws(() => buildChannel(draft), /uint64/)
  draft.packet_source.observation_domain_id = '7'; draft.packet_source.inputs.push({ ...draft.packet_source.inputs[0] }); assert.throws(() => buildChannel(draft), /重复/)
  draft.packet_source.inputs.pop(); draft.packet_source.max_message_bytes = 1023; assert.throws(() => buildChannel(draft), /范围/)
  draft.payload_kind = 'structured'; assert.equal(buildChannel(draft).payload_options, undefined)
  assert.match(blockedReason({ in_use: true }, 'channels'), /正在使用/)
})
test('conditional auth payload drops hidden fields and never reuses masked passwords', () => {
  const d = connectionDraft({ name: 'auth', bootstrap_servers: ['localhost:9092'], security_protocol: 'SASL_SSL', sasl_mechanism: 'PLAIN', sasl: { username: 'alice' }, credential_bindings: { password: { configured: true } } })
  assert.deepEqual(buildConnection(d, 7), { name: 'auth', bootstrap_servers: ['localhost:9092'], security_protocol: 'SASL_SSL', tls: {}, sasl_mechanism: 'PLAIN', sasl: { username: 'alice' }, expected_revision: 7 })
  d.secrets.password = { operation: 'replace', mode: 'value', value: '********' }
  assert.throws(() => buildConnection(d), /遮罩/)
  d.security_protocol = 'PLAINTEXT'
  assert.deepEqual(buildConnection(d), { name: 'auth', bootstrap_servers: ['localhost:9092'], security_protocol: 'PLAINTEXT' })
})
test('mechanism changes, references and clear obey the active secret contract', () => {
  const d = connectionDraft({ name: 'auth', bootstrap_servers: ['localhost:9092'], security_protocol: 'SASL_SSL' })
  d.sasl_mechanism = 'OAUTHBEARER'; d.sasl.token_endpoint = 'https://idp/token'; d.sasl.client_id = 'client'
  d.secrets.client_secret = { operation: 'replace', mode: 'reference', reference: 'env:oauth' }
  const payload = buildConnection(d)
  assert.equal(payload.credential_bindings.client_secret.reference, 'env:oauth')
  assert.equal(payload.sasl.username, undefined)
  d.secrets.client_secret.operation = 'clear'
  assert.throws(() => buildConnection(d), /不能清除/)
})
test('source/sink payloads, revision and busy/referenced guards remain independent', () => {
  const d = channelDraft({ name: 'events', connection_name: 'auth', role: 'sink', topic: 'events', consumer_group: 'old' })
  assert.equal(buildChannel(d, 4).consumer_group, undefined)
  assert.equal(buildChannel(d, 4).expected_revision, 4)
  d.role = 'both'; assert.equal(buildChannel(d).consumer_group, 'old')
  d.consumer_group = ''; assert.throws(() => buildChannel(d), /消费组/)
  assert.match(blockedReason({ in_use: true }, 'channels'), /正在使用/)
  assert.match(blockedReason({ references: ['events'] }, 'connections', true), /events/)
  assert.match(kafkaError({ response: { status: 409 } }), /草稿已保留/)
})
test('structured source edit preserves explicit schema, units and offset policy without retaining hidden directions', () => {
  const source = { encoding: 'json', entity: 'metrics', fields: [{ name: 'time', path: '/time', type: 'int64', nullable: false, unit: 'unix_ms' }], offset_reset: 'error', commit_policy: 'none', max_batch_rows: 17, max_message_bytes: 2048 }
  const row = { name: 'events', connection_name: 'auth', role: 'both', topic: 'events', consumer_group: 'test', payload_kind: 'structured', payload_options: { source } }
  const draft = channelDraft(row)
  assert.deepEqual(buildChannel(draft, 4).payload_options.source, source)
  draft.source.fields[0].name = 'changed'
  assert.equal(source.fields[0].name, 'time')
  draft.source.fields.push({ ...draft.source.fields[0] })
  assert.throws(() => buildChannel(draft), /字段/)
  draft.role = 'sink'
  assert.equal(buildChannel(draft).payload_options, undefined)
  draft.role = 'both'; draft.payload_kind = 'packet'
  assert.equal(buildChannel(draft).payload_options, undefined)
})

import { readFileSync } from 'node:fs'
import * as vue from 'vue'
import { parse, compileScript } from '@vue/compiler-sfc'
import { transform } from 'esbuild'
import * as utils from './kafkaChannel.js'
const node = (tag, text = '') => ({ tag, text, props: {}, parent: null, children: [] })
const text = (n) => n.text + n.children.map(text).join('')
const find = (n, predicate) => predicate(n) ? n : n.children.map((child) => find(child, predicate)).find(Boolean)
const settle = async () => { for (let i = 0; i < 3; ++i) { await new Promise(setImmediate); await vue.nextTick() } }
async function mountPage(api) {
  const { descriptor } = parse(readFileSync(new URL('../views/KafkaChannels.vue', import.meta.url), 'utf8'))
  const output = await transform(compileScript(descriptor, { id: 'kafka-test', inlineTemplate: true }).content, { format: 'cjs' })
  const module = { exports: {} }, messages = []
  const auxiliary = {
    '../components/ChannelDescriptionPanel.vue': {},
    '../components/KafkaVerification.vue': {},
    '../components/UiDetails.vue': vue.defineComponent({ setup (_, { slots }) { return () => vue.h('details', {}, slots.default?.()) } }),
    '../components/UiFeedback.vue': vue.defineComponent({ props: ['message'], setup (props) { return () => vue.h('feedback', {}, props.message || '') } })
  }
  const require = (name) => Object.hasOwn(auxiliary, name) ? auxiliary[name] : name === 'vue' ? vue : name === '../api' ? api : name === '../utils/kafkaChannel.js' ? utils : name === 'element-plus'
    ? { ElMessage: Object.fromEntries(['error', 'success', 'warning'].map((k) => [k, (v) => messages.push(v)])), ElMessageBox: { confirm: async () => {} } }
    : assert.fail(name)
  new Function('require', 'module', 'exports', output.code)(require, module, module.exports)
  const renderer = vue.createRenderer({
    createElement: (tag) => node(tag), createText: (v) => node('#text', v), createComment: (v) => node('#comment', v),
    setText: (n, v) => { n.text = v }, setElementText: (n, v) => { n.text = v; n.children = [] },
    patchProp: (n, k, _old, v) => { n.props[k] = v },
    insert: (n, parent, anchor = null) => { if (n.parent) n.parent.children.splice(n.parent.children.indexOf(n), 1); n.parent = parent; const index = anchor ? parent.children.indexOf(anchor) : -1; parent.children.splice(index < 0 ? parent.children.length : index, 0, n) },
    remove: (n) => { if (n.parent) n.parent.children.splice(n.parent.children.indexOf(n), 1); n.parent = null },
    parentNode: (n) => n.parent, nextSibling: (n) => n.parent?.children[n.parent.children.indexOf(n) + 1] || null
  })
  const root = node('root'), app = renderer.createApp(module.exports.default, { searchText: '' })
  const container = vue.defineComponent({ setup (_, { attrs, slots }) { return () => vue.h('box', attrs, slots.default?.()) } })
  const formItem = vue.defineComponent({ props: ['label'], setup (props, { slots }) { vue.provide('field', props.label); return () => vue.h('field', {}, slots.default?.()) } })
  const input = vue.defineComponent({ props: ['modelValue'], setup (props, { attrs }) { const field = vue.inject('field', ''); return () => vue.h('input', { ...attrs, field, value: props.modelValue }) } })
  const overlay = vue.defineComponent({ props: ['modelValue'], setup (props, { slots }) { return () => props.modelValue ? vue.h('overlay', {}, [slots.default?.(), slots.footer?.()]) : null } })
  const table = vue.defineComponent({ props: ['data'], setup (props, { slots }) { vue.provide('rows', vue.toRef(props, 'data')); return () => vue.h('table', {}, slots.default?.()) } })
  const column = vue.defineComponent({ setup (_, { slots }) { const rows = vue.inject('rows'); return () => vue.h('column', {}, rows.value.flatMap((row) => slots.default?.({ row }) || [])) } })
  for (const name of ['el-button', 'el-alert', 'el-form', 'el-tag', 'el-option', 'el-tab-pane']) app.component(name, container)
  app.component('el-form-item', formItem); app.component('el-input', input); app.component('el-select', input); app.component('el-tabs', input); app.component('el-input-number', input)
  app.component('el-dialog', overlay); app.component('el-drawer', overlay); app.component('el-table', table); app.component('el-table-column', column); app.directive('loading', {})
  app.mount(root); await settle()
  const click = async (label) => { const target = find(root, (n) => n.tag === 'box' && typeof n.props.onClick === 'function' && text(n) === label); assert.ok(target, `button ${label}`); assert.ok(!target.props.disabled); await target.props.onClick(); await settle() }
  const change = async (field, value) => { const input = find(root, (n) => n.tag === 'input' && n.props.field === field); assert.ok(input, field); input.props['onUpdate:modelValue'](value); await settle() }
  return { root, app, click, change, messages }
}
const definitions = { security_protocols: ['PLAINTEXT', 'SASL_SSL'], roles: ['source', 'sink', 'both'], sasl_mechanisms: [{ name: 'PLAIN', available: true }], mechanism_fields: { PLAIN: ['username', 'password'] }, credential_aliases: { files: [], environments: [] } }
test('Vue page keeps a failed draft, removes sink group, and cancels verification on unmount', async () => {
  const calls = [], channels = [], connections = [{ name: 'auth', revision: 1, security_protocol: 'PLAINTEXT' }]
  let conflict = true
  const api = {
    kafkaDefinitions: async () => ({ data: definitions }), kafkaQuery: async (kind) => ({ data: { items: kind === 'connections' ? connections : channels } }),
    kafkaSave: async (kind, payload) => { calls.push(['save', kind, payload]); if (conflict) throw { response: { status: 409 } }; channels.push({ ...payload, revision: 1, adapter_status: { sink: 'not_installed' } }) },
    kafkaTestStart: async (payload) => { calls.push(['start', payload]); return { data: { test_id: 'lease' } } },
    kafkaTestQuery: async () => ({ data: { status: 'running', stage: 'network' } }),
    kafkaTestCancel: async (id) => { calls.push(['cancel', id]) }
  }
  const page = await mountPage(api)
  try {
    await page.click('新建 Kafka 通道'); await page.change('通道名称', 'events'); await page.change('连接配置', 'auth'); await page.change('Topic', 'events')
    await page.change('消费组', 'previous'); await page.change('角色', 'sink')
    assert.ok(!find(page.root, (n) => n.props.field === '消费组'))
    await page.click('保存通道')
    assert.equal(calls.at(-1)[2].consumer_group, undefined)
    assert.ok(text(page.root).includes('草稿已保留'))
    assert.ok(find(page.root, (n) => n.props.field === '通道名称' && n.props.value === 'events'))
    conflict = false; await page.click('保存通道'); await page.click('验证')
    assert.equal(calls.find((c) => c[0] === 'start')[1].expected_revision, 1)
  } finally { page.app.unmount(); await settle() }
  assert.ok(calls.some((c) => c[0] === 'cancel' && c[1] === 'lease'))
})
test('Vue secret input is blank with configured keep and hidden auth is omitted on protocol change', async () => {
  const saved = [], row = { name: 'auth', revision: 4, bootstrap_servers: ['localhost:9092'], security_protocol: 'SASL_SSL', sasl_mechanism: 'PLAIN', sasl: { username: 'alice' }, credential_bindings: { password: { configured: true } } }
  const page = await mountPage({ kafkaDefinitions: async () => ({ data: definitions }), kafkaQuery: async (kind) => ({ data: { items: kind === 'connections' ? [row] : [] } }), kafkaSave: async (_kind, payload) => { saved.push(payload) }, kafkaTestCancel: async () => {} })
  try {
    await page.change('', 'connections'); await page.click('编辑')
    assert.ok(text(page.root).includes('已配置（不回显）'))
    assert.ok(!find(page.root, (n) => n.props.type === 'password'))
    await page.change('安全协议', 'PLAINTEXT'); await page.click('保存连接')
    assert.deepEqual(saved[0], { name: 'auth', expected_revision: 4, bootstrap_servers: ['localhost:9092'], security_protocol: 'PLAINTEXT' })
  } finally { page.app.unmount() }
})
test('Vue structured source form saves edited entity and preserves field units and limits', async () => {
  const saved = [], source = { encoding: 'json', entity: 'metrics', fields: [{ name: 'time', path: '/time', type: 'int64', nullable: false, unit: 'unix_ms' }], offset_reset: 'error', commit_policy: 'none', max_batch_rows: 17, max_message_bytes: 2048 }
  const row = { name: 'events', revision: 3, connection_name: 'auth', role: 'source', topic: 'events', consumer_group: 'test', payload_kind: 'structured', payload_options: { source }, adapter_status: { source: 'ready' } }
  const page = await mountPage({ kafkaDefinitions: async () => ({ data: definitions }), kafkaQuery: async (kind) => ({ data: { items: kind === 'channels' ? [row] : [{ name: 'auth' }] } }), kafkaSave: async (_kind, payload) => { saved.push(payload) }, kafkaTestCancel: async () => {} })
  try {
    await page.click('编辑'); await page.change('实体名称', 'renamed'); await page.change('无有效位点', 'latest'); await page.click('保存通道')
    assert.equal(saved[0].expected_revision, 3)
    assert.deepEqual(saved[0].payload_options.source, { ...source, entity: 'renamed', offset_reset: 'latest' })
  } finally { page.app.unmount() }
})
test('Vue packet form keeps uint64 domain, revision and independent sink when edited', async () => {
  const saved = [], source = { encoding: 'flowsql_packet', stream_id: 'probe', observation_domain_id: '18446744073709551615', inputs: [{ source_id: 0, queue_id: 2, source_name: 'eth0' }], offset_reset: 'error', commit_policy: 'none', max_packets_per_batch: 17, max_bytes_per_batch: 8192, max_message_bytes: 16384, max_wait_ms: 75 }
  const row = { name: 'packets', revision: 6, connection_name: 'auth', role: 'both', topic: 'packets', consumer_group: 'npm', payload_kind: 'packet', payload_options: { source, sink: {} }, adapter_status: { source: 'ready', sink: 'not_installed' } }
  const page = await mountPage({ kafkaDefinitions: async () => ({ data: definitions }), kafkaQuery: async (kind) => ({ data: { items: kind === 'channels' ? [row] : [{ name: 'auth' }] } }), kafkaSave: async (_kind, payload) => { saved.push(payload) }, kafkaTestCancel: async () => {} })
  try {
    await page.click('编辑'); await page.change('stream_id', 'probe-edited'); await page.change('无有效位点', 'earliest'); await page.click('保存通道')
    assert.equal(saved[0].expected_revision, 6)
    assert.deepEqual(saved[0].payload_options, { source: { ...source, stream_id: 'probe-edited', offset_reset: 'earliest' }, sink: {} })
  } finally { page.app.unmount() }
})

test('sink and both round trip independent configurations, limits, revision and hidden directions', () => {
  const source = { encoding: 'json', entity: 'metrics', fields: [{ name: 'id', path: '/id', type: 'int64', nullable: false }] }
  const sink = { encoding: 'json', entity: 'alert', schema_version: 2, record_kind: 'upsert', key_fields: ['tenant', 'id'], revision_field: 'revision', max_message_bytes: 4096, queue_max_messages: 17, queue_max_bytes: 1048576, delivery_timeout_ms: 1800 }
  const row = { name: 'both', connection_name: 'auth', role: 'both', topic: 'events', consumer_group: 'test', payload_kind: 'structured', payload_options: { source, sink } }
  const draft = channelDraft(row), payload = buildChannel(draft, 8)
  assert.deepEqual(payload.payload_options.sink, sink)
  assert.equal(payload.payload_options.source.entity, source.entity)
  assert.equal(payload.expected_revision, 8)
  draft.sink.key_fields = 'id, revision'; assert.throws(() => buildChannel(draft), /独立/)
  draft.sink.key_fields = 'id, id'; assert.throws(() => buildChannel(draft), /重复/)
  draft.sink.key_fields = 'id'; draft.sink.record_kind = 'event'
  assert.equal(buildChannel(draft).payload_options.sink.revision_field, undefined)
  draft.sink.queue_max_bytes = 512; assert.throws(() => buildChannel(draft), /队列/)
  draft.sink.queue_max_bytes = 1048576; draft.role = 'source'
  assert.equal(buildChannel(draft).payload_options.sink, undefined)
  draft.role = 'sink'; assert.equal(buildChannel(draft).payload_options.source, undefined)
  draft.sink_enabled = false; assert.equal(buildChannel(draft).payload_options, undefined)
  assert.deepEqual(row.payload_options.sink, sink)
})

test('Vue both form preserves source while editing sink and hides event revision', async () => {
  const source = { encoding: 'json', entity: 'metrics', fields: [{ name: 'id', path: '/id', type: 'int64', nullable: false }] }
  const sink = { encoding: 'json', entity: 'alert', schema_version: 3, record_kind: 'upsert', key_fields: ['id'], revision_field: 'revision' }
  const row = { name: 'both', revision: 9, connection_name: 'auth', role: 'both', topic: 'events', consumer_group: 'test', payload_kind: 'structured', payload_options: { source, sink }, adapter_status: { source: 'ready', sink: 'ready' } }
  const saved = []
  const page = await mountPage({ kafkaDefinitions: async () => ({ data: definitions }), kafkaQuery: async (kind) => ({ data: { items: kind === 'channels' ? [row] : [{ name: 'auth' }] } }), kafkaSave: async (_kind, payload) => { saved.push(payload) }, kafkaTestCancel: async () => {} })
  try {
    await page.click('编辑'); await page.change('发布实体', 'renamed'); await page.change('记录语义', 'event')
    assert.ok(!find(page.root, (n) => n.props.field === 'revision 列'))
    await page.click('保存通道')
    assert.equal(saved[0].expected_revision, 9)
    assert.equal(saved[0].payload_options.source.entity, 'metrics')
    assert.equal(saved[0].payload_options.sink.entity, 'renamed')
    assert.equal(saved[0].payload_options.sink.revision_field, undefined)
    assert.equal(saved[0].credential_bindings, undefined)
  } finally { page.app.unmount() }
})


test('packet sink round trip, direction, byte budgets and hidden structured fields', () => {
  const sink = { encoding: 'flowsql_packet', stream_id: 'probe-a', max_message_bytes: 2097152, queue_max_messages: 64, queue_max_bytes: 8388608, delivery_timeout_ms: 10000 }
  const row = { name: 'packets', connection_name: 'auth', role: 'sink', topic: 'packets', payload_kind: 'packet', payload_options: { sink } }
  const draft = channelDraft(row)
  assert.deepEqual(buildChannel(draft, 9).payload_options, { sink })
  assert.equal(buildChannel(draft, 9).expected_revision, 9)
  draft.packet_sink.stream_id = 'changed'; assert.equal(sink.stream_id, 'probe-a')
  draft.packet_sink.queue_max_bytes = 1048576; assert.throws(() => buildChannel(draft), /不少于/)
  draft.packet_sink.queue_max_bytes = 8388608; draft.packet_sink.delivery_timeout_ms = 99; assert.throws(() => buildChannel(draft), /范围/)
  draft.packet_sink.delivery_timeout_ms = 10000; draft.packet_sink.stream_id = ''; assert.throws(() => buildChannel(draft), /stream_id/)
  draft.packet_sink.stream_id = 'probe-a'; draft.role = 'source'; draft.consumer_group = 'npm'; assert.equal(buildChannel(draft).payload_options, undefined)
  draft.role = 'sink'; draft.payload_kind = 'structured'; assert.equal(buildChannel(draft).payload_options, undefined)
})
test('Vue packet both form edits sink independently, keeps revision and preserves conflict draft', async () => {
  const source = { encoding: 'flowsql_packet', stream_id: 'remote', observation_domain_id: '7', inputs: [{ source_id: 0, queue_id: 2, source_name: 'eth0' }] }
  const sink = { encoding: 'flowsql_packet', stream_id: 'local', max_message_bytes: 2097152, queue_max_messages: 64, queue_max_bytes: 8388608, delivery_timeout_ms: 10000 }
  const row = { name: 'packets', revision: 12, connection_name: 'auth', role: 'both', topic: 'packets', consumer_group: 'npm', payload_kind: 'packet', payload_options: { source, sink }, adapter_status: { source: 'ready', sink: 'ready' } }
  const saved = []; let conflict = true
  const page = await mountPage({ kafkaDefinitions: async () => ({ data: definitions }), kafkaQuery: async (kind) => ({ data: { items: kind === 'channels' ? [row] : [{ name: 'auth' }] } }), kafkaSave: async (_kind, payload) => { saved.push(payload); if (conflict) throw { response: { status: 409 } } }, kafkaTestCancel: async () => {} })
  try {
    await page.click('编辑'); await page.change('发布 stream_id', 'edited'); await page.change('发布队列条数上限', 3); await page.click('保存通道')
    assert.match(text(page.root), /草稿已保留/); assert.equal(saved[0].expected_revision, 12)
    assert.equal(saved[0].payload_options.source.stream_id, 'remote'); assert.equal(saved[0].payload_options.sink.stream_id, 'edited')
    conflict = false; await page.click('保存通道'); assert.equal(saved[1].payload_options.sink.queue_max_messages, 3)
  } finally { page.app.unmount() }
})
