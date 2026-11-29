<template>
  <div class="page">
    <el-row :gutter="16">
      <el-col :xs="24" :lg="14">
        <el-card shadow="never" class="mb-16">
          <template #header>
            <div class="head">
              <span class="head__title">正在播放</span>
              <el-tag size="small" :type="stateTag" effect="light">{{ playerText }}</el-tag>
            </div>
          </template>

          <div class="now">
            <div class="now__cover" :class="{ 'now__cover--active': playing }">
              <el-icon :size="38"><Headset /></el-icon>
            </div>
            <div class="now__info">
              <div class="now__name" :title="trackName || ''">{{ trackName || '暂无曲目' }}</div>
              <div class="now__sub">第 {{ trackIndex ?? '—' }} / {{ trackTotal ?? '—' }} 首</div>
            </div>
          </div>

          <!-- 播放进度：靠固件上报的 track_pos / track_dur 驱动 -->
          <div class="progress">
            <el-progress
              :percentage="percent"
              :stroke-width="8"
              :show-text="false"
              :status="paused ? 'warning' : undefined"
            />
            <div class="progress__text">
              <span>{{ formatTime(pos) }}</span>
              <span>{{ formatTime(dur) }}</span>
            </div>
          </div>
        </el-card>

        <el-card shadow="never">
          <template #header><span class="head__title">播放控制</span></template>
          <div class="ctrl">
            <el-button :icon="ArrowLeft" :disabled="busy" @click="send(CMD.prev)">上一首</el-button>
            <el-button type="primary" :icon="VideoPlay" :disabled="busy" @click="send(CMD.play)">
              {{ paused ? '继续' : '播放' }}
            </el-button>
            <el-button type="warning" :icon="VideoPause" :disabled="busy || !playing || paused" @click="send(CMD.pause)">
              暂停
            </el-button>
            <el-button :icon="ArrowRight" :disabled="busy" @click="send(CMD.next)">下一首</el-button>
            <el-button class="ctrl__stop" :icon="Close" :disabled="busy" @click="send(CMD.stop)">
              停止
            </el-button>
          </div>
        </el-card>
      </el-col>

      <el-col :xs="24" :lg="10">
        <el-card shadow="never" class="mb-16">
          <template #header><span class="head__title">音量</span></template>
          <div class="volume">
            <el-slider
              v-model="volume"
              :min="0"
              :max="33"
              :disabled="volumeMissing"
              @change="onVolume"
            />
            <div class="volume__value" :class="{ bad: volumeMissing }">
              {{ volumeMissing ? '异常' : volume }}
            </div>
          </div>

          <el-divider />

          <div class="row">
            <span class="row__label">输出通道</span>
            <el-button-group>
              <el-button
                :type="output === 0 ? 'primary' : undefined"
                :disabled="busy"
                @click="setOutput(0)"
              >扬声器</el-button>
              <el-button
                :type="output === 1 ? 'primary' : undefined"
                :disabled="busy"
                @click="setOutput(1)"
              >耳机</el-button>
            </el-button-group>
          </div>
        </el-card>

        <el-card shadow="never">
          <template #header><span class="head__title">指令状态</span></template>
          <div class="result" :class="`result--${resultTone}`">
            <el-icon :size="22"><component :is="resultIcon" /></el-icon>
            <span class="result__text">{{ resultText }}</span>
          </div>
        </el-card>
      </el-col>
    </el-row>
  </div>
</template>

<script setup>
import { computed, ref, watch } from 'vue'
import { ElMessage } from 'element-plus'
import {
  ArrowLeft,
  ArrowRight,
  Close,
  Headset,
  VideoPause,
  VideoPlay
} from '@element-plus/icons-vue'
import { ID, friendlyError, liveNum, liveStr, nextSeq, setProps } from '../store/device'
import { CMD, PLAYER_LABEL, RESULT_LABEL, labelOf } from '../store/labels'

const busy = ref(false)
const volume = ref(0)

const stateNum = computed(() => liveNum('state'))
const paused = computed(() => stateNum.value === 2)
const playing = computed(() => stateNum.value === 1 || paused.value)

const stateTag = computed(() => {
  if (stateNum.value === 1) return 'success'
  if (stateNum.value === 2) return 'warning'
  return 'info'
})

const playerText = computed(() => {
  const v = stateNum.value
  return labelOf(PLAYER_LABEL, v)
})

const trackName = computed(() => liveStr('track'))
const trackIndex = computed(() => liveNum('index'))
const trackTotal = computed(() => liveNum('total'))
const output = computed(() => liveNum('output'))
const volumeMissing = computed(() => liveNum('volume') === null)

const pos = computed(() => liveNum('pos') ?? 0)
const dur = computed(() => liveNum('dur') ?? 0)
const percent = computed(() => {
  if (!dur.value) return 0
  return Math.min(100, Math.round((pos.value / dur.value) * 100))
})

const resultText = computed(() => {
  const v = liveNum('result')
  return labelOf(RESULT_LABEL, v)
})

/** 0=成功（绿勾），其它=失败（红叉），未上报=问号 */
const resultTone = computed(() => {
  const v = liveNum('result')
  if (v === null) return 'idle'
  return v === 0 ? 'good' : 'bad'
})

const resultIcon = computed(() => {
  const v = liveNum('result')
  if (v === null) return 'QuestionFilled'
  return v === 0 ? 'SuccessFilled' : 'CircleCloseFilled'
})

function formatTime(sec) {
  const s = Math.max(0, Math.floor(Number(sec) || 0))
  const m = Math.floor(s / 60)
  return `${String(m).padStart(2, '0')}:${String(s % 60).padStart(2, '0')}`
}

/* 设备上报的音量变化时同步滑块 */
watch(
  () => liveNum('volume'),
  (v) => {
    if (v !== null && v !== volume.value) volume.value = v
  },
  { immediate: true }
)

async function send(cmd) {
  if (busy.value) return
  busy.value = true
  try {
    // cmd_seq 让设备能识别"连点两次下一首"（属性只保留最终值）
    await setProps({ [ID.cmd]: cmd, [ID.seq]: nextSeq() })
    ElMessage({ message: '指令已发送', type: 'success', duration: 1200 })
  } catch (e) {
    ElMessage({ message: friendlyError(e), type: 'error', duration: 4000 })
  } finally {
    setTimeout(() => { busy.value = false }, 800)
  }
}

async function onVolume(v) {
  try {
    await setProps({ [ID.volume]: v })
    ElMessage({ message: `音量 ${v}`, type: 'success', duration: 1000 })
  } catch (e) {
    ElMessage({ message: friendlyError(e), type: 'error', duration: 4000 })
  }
}

async function setOutput(v) {
  if (busy.value) return
  busy.value = true
  try {
    await setProps({ [ID.output]: v })
    ElMessage({
      message: v === 0 ? '已切换到扬声器' : '已切换到耳机',
      type: 'success',
      duration: 1200
    })
  } catch (e) {
    ElMessage({ message: friendlyError(e), type: 'error', duration: 4000 })
  } finally {
    setTimeout(() => { busy.value = false }, 800)
  }
}
</script>

<style scoped>
.head {
  display: flex;
  align-items: center;
  justify-content: space-between;
}

.head__title {
  font-weight: 600;
  color: #303133;
}

.now {
  display: flex;
  align-items: center;
  gap: 16px;
}

.now__cover {
  display: flex;
  align-items: center;
  justify-content: center;
  width: 68px;
  height: 68px;
  border-radius: 14px;
  background: #f4f4f5;
  color: #909399;
  flex-shrink: 0;
}

.now__cover--active {
  background: #ecf5ff;
  color: #409eff;
}

.now__info {
  min-width: 0;
}

.now__name {
  font-size: 20px;
  font-weight: 700;
  color: #303133;
  overflow: hidden;
  text-overflow: ellipsis;
  white-space: nowrap;
}

.now__sub {
  margin-top: 6px;
  font-size: 13px;
  color: #909399;
}

.progress {
  margin-top: 18px;
}

.progress__text {
  display: flex;
  justify-content: space-between;
  margin-top: 6px;
  font-size: 12.5px;
  color: #909399;
  font-variant-numeric: tabular-nums;
}

.ctrl {
  display: grid;
  grid-template-columns: repeat(2, 1fr);
  gap: 10px;
}

.ctrl .el-button {
  width: 100%;
  margin: 0;
}

/* 停止单独占一行，位置在最后，避免误点 */
.ctrl__stop {
  grid-column: span 2;
}

.volume {
  display: flex;
  align-items: center;
  gap: 14px;
}
.volume :deep(.el-slider) {
  flex: 1;
}

.volume__value {
  width: 40px;
  text-align: right;
  font-size: 18px;
  font-weight: 700;
  color: #303133;
  font-variant-numeric: tabular-nums;
}

.volume__value.bad {
  color: #f56c6c;
  font-size: 14px;
  font-weight: 400;
}

.row {
  display: flex;
  align-items: center;
  gap: 14px;
}

.row__label {
  font-size: 13px;
  color: #606266;
}

/* 最近命令结果：图标 + 文案，成功绿、失败红 */
.result {
  display: flex;
  align-items: center;
  gap: 10px;
  padding: 12px 14px;
  border: 1px solid #ebeef5;
  border-radius: 10px;
  font-size: 15px;
  font-weight: 600;
  color: #909399;
}

.result--good {
  border-color: #c2e7b0;
  background: #f0f9eb;
  color: #529b2e;
}

.result--bad {
  border-color: #fbc4c4;
  background: #fef0f0;
  color: #c45656;
}
</style>
