// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
export const formatTaskResult = (result, runningMessage = '') => ({
  taskId: result.task_id,
  results: result.results || [],
  resultState: result.result_state || 'available',
  error: result.status === 'failed' ? (typeof result.error === 'object' ? result.error.message : result.error) || '执行失败' : '',
  message: ['pending', 'running'].includes(result.status)
    ? runningMessage || `任务执行中（${result.status}）`
    : `任务${result.status === 'completed' ? '完成' : result.status || '状态未知'}（${result.rows ?? result.rows_affected ?? 0} 行）`
})

// Fill one UI page using smaller HTTP batches when the response byte budget is reached.
export async function readResultPage(read, args) {
  const rows = [], row_indices = []
  let limit = args.limit
  while (true) {
    let page
    limit = Math.min(limit, args.limit - rows.length)
    try {
      page = await read({ ...args, offset: args.offset + rows.length, limit })
    } catch (error) {
      if (error.code !== 'RESULT_PAGE_LIMIT' || limit === 1) throw error
      limit = Math.max(1, Math.floor(limit / 2))
      continue
    }
    rows.push(...page.rows); row_indices.push(...page.row_indices)
    if (rows.length === args.limit || !page.has_more) return { ...page, offset: args.offset, rows, row_indices }
  }
}

// Reading configuration for one saved dataset. Draw existing rows; never aggregate or infer statistics.
export function createQueryChart(dataset, { kind = 'bar', x = '', y = '' } = {}) {
  if (!['bar', 'line', 'scatter'].includes(kind)) throw Error('Unsupported query chart kind')
  const numeric = dataset.fields.filter(field => field.logical_type === 'number')
  const horizontal = kind === 'scatter' ? numeric : dataset.fields
  const xField = horizontal.find(field => field.field_id === x)
    || horizontal.find(field => field.logical_type !== 'number') || horizontal[0]
  const yField = numeric.find(field => field.field_id === y)
    || numeric.find(field => field !== xField) || numeric[0]
  if (!xField || !yField) return null
  return {
    view_id: 'query-chart', dataset_id: dataset.dataset_id, kind,
    title: `${yField.name || yField.field_id} / ${xField.name || xField.field_id}`,
    description: '按查询结果逐行绘制，不重新聚合。',
    mapping: { x: xField.field_id, y: yField.field_id },
    options: kind === 'line' ? { x_type: xField.logical_type === 'number' ? 'value' : 'category' } : {}
  }
}
