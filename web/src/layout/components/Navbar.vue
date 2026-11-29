<template>
  <div class="navbar">
    <div class="navbar__left">
      <el-button
        v-if="showToggle"
        class="navbar__toggle"
        text
        :icon="collapse ? Expand : Fold"
        @click="emit('update:collapse', !collapse)"
      />
      <el-icon :size="17" class="navbar__icon"><component :is="icon" /></el-icon>
      <span class="navbar__title">{{ title }}</span>
    </div>

    <div class="navbar__right">
      <el-tag :type="online ? 'success' : 'info'" effect="dark" round size="small">
        {{ online ? '设备在线' : '设备离线' }}
      </el-tag>
      <span class="navbar__time">最近上报 {{ updatedText }}</span>
      <el-button :icon="Refresh" circle size="small" @click="refresh" />
    </div>
  </div>
</template>

<script setup>
import { computed } from 'vue'
import { useRoute } from 'vue-router'
import { ElMessage } from 'element-plus'
import { Expand, Fold, Refresh } from '@element-plus/icons-vue'
import { ID, device, online, fetchState, nextSeq, setProps } from '../../store/device'

defineProps({
  collapse: { type: Boolean, default: false },
  showToggle: { type: Boolean, default: true }
})
const emit = defineEmits(['update:collapse'])

const route = useRoute()

const title = computed(() => route.meta.title || '工作台')
const icon = computed(() => route.meta.icon || 'Monitor')
const updatedText = computed(() =>
  device.latest
    ? new Date(device.latest).toLocaleTimeString('zh-CN', { hour12: false })
    : '—'
)

/**
 * 强制刷新：只重读云端没用——设备不主动上报，云端一直是旧值。
 * 写一下 cmd_seq，设备收到 set 消息后会立刻补发一次完整状态。
 */
async function refresh() {
  try {
    await setProps({ [ID.seq]: nextSeq() })
    ElMessage({ message: '已请求设备刷新', type: 'success', duration: 1200 })
  } catch (e) {
    ElMessage({ message: e.message, type: 'error', duration: 3000 })
  }
  setTimeout(fetchState, 1200)
  setTimeout(fetchState, 2600)
}
</script>

<style scoped>
.navbar {
  display: flex;
  align-items: center;
  justify-content: space-between;
  height: 100%;
  padding: 0 16px 0 6px;
  gap: 8px;
}

.navbar__left {
  display: flex;
  align-items: center;
  gap: 6px;
  min-width: 0;
}

.navbar__toggle {
  margin-right: 2px;
}

.navbar__icon {
  color: #409eff;
}

.navbar__title {
  font-size: 15px;
  font-weight: 600;
  color: #303133;
  white-space: nowrap;
  overflow: hidden;
  text-overflow: ellipsis;
}

.navbar__right {
  display: flex;
  align-items: center;
  gap: 12px;
  flex-shrink: 0;
}

.navbar__time {
  font-size: 12.5px;
  color: #909399;
  font-variant-numeric: tabular-nums;
}

/* 手机上把"最近上报"和时间省掉，只留在在线标签和刷新按钮 */
@media (max-width: 640px) {
  .navbar__time {
    display: none;
  }
}
</style>
