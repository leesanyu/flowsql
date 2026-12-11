import assert from 'node:assert/strict'
import test from 'node:test'
import { formatTaskResult, createQueryChart } from './taskResult.js'
test('current/history retain immutable references including failed prefixes', () => {
  const results = [{ result_id: 'frozen', statement_index: 1, stage_index: 0 }]
  for (const status of ['completed', 'failed']) {
    const view = formatTaskResult({ task_id: 'task', status, results, error: 'downstream failed', result_state: 'unavailable' })
    assert.equal(view.taskId, 'task'); assert.equal(view.results, results)
    assert.equal(view.resultState, 'unavailable'); assert.equal(view.columns, undefined)
    assert.equal(view.error, status === 'failed' ? 'downstream failed' : '')
  }
})
test('receipts, empty results and running messages stay explicit', () => {
  assert.deepEqual(formatTaskResult({ task_id: 'empty', status: 'completed', rows: 8 }).results, [])
  assert.match(formatTaskResult({ status: 'completed', rows: 8 }).message, /8/)
  assert.equal(formatTaskResult({ status: 'running' }, '等待完成').message, '等待完成')
})
const dataset = { dataset_id: 'primary', row_count: 16, fields: [
  { field_id: 'f0', name: 'column_name', logical_type: 'string' },
  { field_id: 'f1', name: 'mean', logical_type: 'number' },
  { field_id: 'f2', name: 'mean', logical_type: 'number' }
] }
test('ordinary results support explicit charts without a published view', () => {
  assert.deepEqual(createQueryChart(dataset).mapping, { x: 'f0', y: 'f1' })
  const selected = createQueryChart(dataset, { kind: 'bar', x: 'f0', y: 'f2' })
  assert.equal(selected.dataset_id, 'primary')
  assert.equal(selected.mapping.y, 'f2')
  assert.equal(selected.kind, 'bar')
  const line = createQueryChart(dataset, { kind: 'line', x: 'f1', y: 'f2' })
  assert.equal(line.options.x_type, 'value')
  assert.equal(createQueryChart(dataset, { kind: 'line' }).options.x_type, 'category')
})
test('scatter uses numeric fields and preserves exact field identities', () => {
  assert.deepEqual(createQueryChart(dataset, { kind: 'scatter', x: 'f0' }).mapping, { x: 'f1', y: 'f2' })
  assert.deepEqual(createQueryChart(dataset, { kind: 'scatter', x: 'f2', y: 'f1' }).mapping, { x: 'f2', y: 'f1' })
  assert.throws(() => createQueryChart(dataset, { kind: 'histogram' }), /chart kind/)
})
test('non-numeric and zero-column results have no chart; empty numeric tables retain schema', () => {
  assert.equal(createQueryChart({ ...dataset, fields: dataset.fields.slice(0, 1) }), null)
  assert.equal(createQueryChart({ ...dataset, fields: [] }), null)
  assert.equal(createQueryChart({ ...dataset, row_count: 0 }).mapping.y, 'f1')
})
