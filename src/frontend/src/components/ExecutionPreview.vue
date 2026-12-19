<template>
  <el-dialog v-model="visible" class="execution-preview" title="执行预览" width="840px" append-to-body destroy-on-close>
    <section v-for="plan in plans" :key="plan.statement_index" class="statement">
      <header>
        <h2>语句 {{ plan.statement_index + 1 }}</h2>
        <el-tag type="info">{{ plan.requires_async || plans.length > 1 ? '仅异步执行' : '支持同步执行' }}</el-tag>
      </header>
      <ol>
        <li v-for="(stage, index) in plan.stages" :key="index">
          <div class="stage">
            <strong>{{ stageTitle(stage) }}</strong>
            <span>{{ locations[stage.location] }}</span>
            <span>{{ transfers[stage.transfer] }}</span>
            <span>{{ storage[stage.materialization] }}</span>
          </div>
          <div class="detail">
            <span v-if="stage.inputs.length > 1">输入阶段 {{ stage.inputs.map(i => i + 1).join('、') }}</span>
            <span>{{ stage.reason }}</span>
            <UiDetails v-if="stage.fields" :title="stage.name + ' 的字段'" :label="stage.fields.length + ' 个字段'">
              <el-table :data="stage.fields">
                <el-table-column prop="name" label="字段" min-width="120" />
                <el-table-column label="类型" min-width="100">
                  <template #default="{ row }">{{ row.type === 'unknown' ? '未确定' : row.type }}</template>
                </el-table-column>
                <el-table-column v-if="stage.fields.some(field => field.unit)" prop="unit" label="单位" />
              </el-table>
            </UiDetails>
          </div>
        </li>
      </ol>
      <div>中断恢复 · {{ plan.recovery }}</div>
    </section>
  </el-dialog>
</template>

<script setup>
import UiDetails from './UiDetails.vue'

const visible = defineModel({ type: Boolean })
defineProps({ plans: { type: Array, required: true } })
const kinds = { source: '来源', filter: '过滤', aggregate: '聚合', operator: '算子', output: '出口' }
const stageTitle = ({ kind, name }) => kinds[kind] === name ? name : `${kinds[kind]} · ${name}`
const locations = { source: '源端', local: 'FlowSQL 本地', worker: 'Python Worker', output: '结果出口', unknown: '位置未确定' }
const transfers = { detail: '传输明细', summary: '传输汇总', none: '无跨端搬运', unknown: '搬运未确定' }
const storage = { batch: '逐批处理', state: '维护活动状态', table: '整表加载', unknown: '内存使用未确定' }
</script>

<style scoped>
.statement + .statement { margin-top: 24px; }
header, .detail { display: flex; align-items: center; flex-wrap: wrap; gap: 8px; }
h2 { margin: 0; }
h2, .stage { color: var(--text-primary); }
ol { padding-left: 24px; margin: 12px 0; }
li { padding: 12px 0; border-bottom: 1px solid var(--border-subtle); }
.stage { display: grid; grid-template-columns: minmax(0, 1fr) repeat(3, 120px); gap: 8px; }
.stage, .detail { overflow-wrap: anywhere; }
.detail { margin-top: 4px; color: var(--text-secondary); }
@media (max-width: 760px) {
  .stage { display: flex; flex-wrap: wrap; gap: 4px 12px; }
  .stage strong { width: 100%; }
}
</style>
