import assert from 'node:assert/strict'
import test from 'node:test'
import * as taskResult from './taskResult.js'
const { formatTaskResult, createQueryChart, readResultPage } = taskResult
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

function pagedReader(total, capacity) {
  const calls = []
  const fields = [{ field_id: 'f0', name: 'id', logical_type: 'number' }]
  const read = async args => {
    calls.push(args)
    if (args.limit > capacity(args.offset)) throw Object.assign(Error('page too large'), { code: 'RESULT_PAGE_LIMIT' })
    const row_indices = Array.from({ length: Math.min(args.limit, Math.max(0, total - args.offset)) }, (_, i) => (args.offset + i) * 3)
    return { fields, row_indices, rows: row_indices.map(i => [{ type: 'int64', value: String(9007199254740993n + BigInt(i)) }]),
      offset: args.offset, total_rows: total, has_more: args.offset + row_indices.length < total, content_sha256: 'snapshot' }
  }
  return { read, calls, fields }
}

test('wide selected pages retain logical page boundaries, row identities and exact values', async () => {
  const { read, calls, fields } = pagedReader(250, () => 16)
  const args = { dataset_id: 'primary', lease_id: 'lease', offset: 100, limit: 100, row_indices: [3, 9], view_id: 'groups' }
  const page = await readResultPage(read, args)
  assert.equal(page.offset, 100); assert.equal(page.total_rows, 250); assert.equal(page.has_more, true)
  assert.equal(page.content_sha256, 'snapshot'); assert.equal(page.fields, fields)
  assert.deepEqual(page.row_indices, Array.from({ length: 100 }, (_, i) => (100 + i) * 3))
  assert.equal(page.rows[0][0].value, '9007199254741293'); assert.equal(page.rows.at(-1)[0].value, '9007199254741590')
  assert.deepEqual(calls.slice(0, 4).map(c => [c.offset, c.limit]), [[100, 100], [100, 50], [100, 25], [100, 12]])
  assert(calls.every(c => c.dataset_id === args.dataset_id && c.lease_id === args.lease_id && c.row_indices === args.row_indices && c.view_id === args.view_id))
  assert.equal(args.limit, 100); assert.equal(args.offset, 100)
})

test('chart pages shrink again when later rows are wider and never skip rows', async () => {
  const { read, calls } = pagedReader(1905, offset => offset < 250 ? 125 : 60)
  const page = await readResultPage(read, { offset: 0, limit: 1000 })
  assert.equal(page.rows.length, 1000); assert.equal(page.has_more, true)
  assert.deepEqual(page.row_indices, Array.from({ length: 1000 }, (_, i) => i * 3))
  assert.deepEqual(calls.slice(0, 4).map(c => c.limit), [1000, 500, 250, 125])
  assert.deepEqual(calls.filter(c => c.offset === 250).map(c => c.limit), [125, 62, 31])
})

test('ordinary, short final and empty pages preserve server pagination semantics', async () => {
  const ordinary = pagedReader(250, () => 1000)
  assert.equal((await readResultPage(ordinary.read, { offset: 0, limit: 100 })).rows.length, 100)
  assert.equal(ordinary.calls.length, 1)
  const last = pagedReader(250, () => 16)
  const page = await readResultPage(last.read, { offset: 200, limit: 100 })
  assert.equal(page.offset, 200); assert.equal(page.rows.length, 50); assert.equal(page.has_more, false)
  assert.deepEqual(page.row_indices, Array.from({ length: 50 }, (_, i) => (200 + i) * 3))
  const empty = await readResultPage(pagedReader(0, () => 1000).read, { offset: 0, limit: 100 })
  assert.deepEqual(empty.rows, []); assert.equal(empty.total_rows, 0); assert.equal(empty.has_more, false)
})

test('non-budget errors propagate immediately, including failures after partial reads', async () => {
  for (const code of ['RESULT_EXPIRED', 'RESULT_INTEGRITY', undefined]) {
    const failure = Object.assign(Error('failed'), { code })
    let calls = 0
    await assert.rejects(readResultPage(async () => { ++calls; throw failure }, { offset: 0, limit: 100 }), error => error === failure)
    assert.equal(calls, 1)
  }
  const reader = pagedReader(250, () => 25), failure = Object.assign(Error('expired'), { code: 'RESULT_EXPIRED' })
  await assert.rejects(readResultPage(args => args.offset ? Promise.reject(failure) : reader.read(args), { offset: 0, limit: 100 }), error => error === failure)
})

test('a single oversized row stops at limit one with the original error', async () => {
  const limits = [], failure = Object.assign(Error('single row too large'), { code: 'RESULT_PAGE_LIMIT' })
  await assert.rejects(readResultPage(async args => { limits.push(args.limit); throw failure }, { offset: 0, limit: 8 }), error => error === failure)
  assert.deepEqual(limits, [8, 4, 2, 1])
})
