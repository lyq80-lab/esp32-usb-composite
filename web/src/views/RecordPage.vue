<template>
  <div class="page">
    <el-row :gutter="16">
      <el-col :xs="24" :lg="10">
        <el-card shadow="never" class="rec-card" :class="{ 'rec-card--live': recording }">
          <div class="rec">
            <div class="rec__icon" :class="{ 'rec__icon--live': recording }">
              <el-icon :size="42"><Microphone /></el-icon>
            </div>
            <div class="rec__state">{{ recText }}</div>
            <div class="rec__hint">{{ hint }}</div>
          </div>
        </el-card>
      </el-col>

      <el-col :xs="24" :lg="14">
        <el-card shadow="never" class="mb-16">
          <template #header><span class="card-title">录音控制</span></template>
          <div class="ctrl">
            <el-button
              type="danger"
              size="large"
              :icon="VideoPlay"
              :disabled="busy || recording"
              @click="toggle(0)"
            >开始录音</el-button>
            <el-button
              size="large"
              :icon="Close"
              :disabled="busy || !recording"
              @click="toggle(1)"
            >停止录音</el-button>
          </div>
        </el-card>
      </el-col>
    </el-row>
  </div>
</template>

<script setup>
import { computed, ref } from 'vue'
import { ElMessage } from 'element-plus'
import { Close, Microphone, VideoPlay } from '@element-plus/icons-vue'
import { ID, friendlyError, liveNum, nextSeq, setProps } from '../store/device'
import { REC_LABEL, labelOf } from '../store/labels'

const busy = ref(false)
const recState = computed(() => liveNum('rec'))
const recording = computed(() => recState.value === 1)

const recText = computed(() => {
  const v = recState.value
  return labelOf(REC_LABEL, v)
})

const hint = computed(() => {
  if (recording.value) return '正在录音，点「停止录音」结束并自动压缩'
  if (recState.value === 2) return '正在把 WAV 压缩成 MP3，请稍候'
  return '当前未录音'
})

async function toggle(cmd) {
  if (busy.value) return
  busy.value = true
  try {
    // 物模型 record_cmd：0=开始 1=停止
    await setProps({ [ID.recCmd]: cmd, [ID.seq]: nextSeq() })
    ElMessage({
      message: cmd === 0 ? '开始录音指令已发送' : '停止录音指令已发送',
      type: 'success',
      duration: 1500
    })
  } catch (e) {
    ElMessage({ message: friendlyError(e), type: 'error', duration: 4000 })
  } finally {
    setTimeout(() => { busy.value = false }, 800)
  }
}
</script>

<style scoped>
.rec-card :deep(.el-card__body) {
  padding: 28px 20px;
}

.rec-card--live {
  border-color: #f56c6c;
  background: #fef0f0;
}

.rec {
  display: flex;
  flex-direction: column;
  align-items: center;
  gap: 10px;
  text-align: center;
}

.rec__icon {
  display: flex;
  align-items: center;
  justify-content: center;
  width: 84px;
  height: 84px;
  border-radius: 50%;
  background: #f4f4f5;
  color: #909399;
}

.rec__icon--live {
  background: #fde2e2;
  color: #f56c6c;
  animation: pulse 1.4s ease-in-out infinite;
}

.rec__state {
  font-size: 22px;
  font-weight: 700;
  color: #303133;
}

.rec-card--live .rec__state {
  color: #f56c6c;
}

.rec__hint {
  font-size: 13px;
  color: #909399;
}

.ctrl {
  display: grid;
  grid-template-columns: 1fr 1fr;
  gap: 12px;
}

.ctrl .el-button {
  width: 100%;
  margin: 0;
}

.card-title {
  font-weight: 600;
  color: #303133;
}

@keyframes pulse {
  0%, 100% { transform: scale(1); opacity: 1; }
  50% { transform: scale(1.06); opacity: 0.85; }
}
</style>
