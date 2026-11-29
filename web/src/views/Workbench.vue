<template>
  <div class="page">
    <!-- 指标卡：全部只读 -->
    <el-row :gutter="16" class="mb-16">
      <el-col v-for="m in metrics" :key="m.label" :xs="12" :sm="6">
        <el-card
          shadow="never"
          class="metric"
          :class="[m.level ? `metric--${m.level}` : '', { abnormal: m.abnormal }]"
        >
          <div class="metric__icon" :class="`metric__icon--${m.color}`">
            <el-icon :size="18"><component :is="m.icon" /></el-icon>
          </div>
          <div class="metric__body">
            <div class="metric__value">
              <span v-if="m.bars !== undefined" class="bars">
                <i v-for="n in 4" :key="n" :class="{ on: n <= m.bars }"></i>
              </span>
              <span>{{ m.value }}</span>
            </div>
            <div class="metric__label">{{ m.label }}</div>
          </div>
        </el-card>
      </el-col>
    </el-row>

    <el-row :gutter="16">
      <el-col :xs="24" :lg="14">
        <el-card shadow="never" class="mb-16">
          <template #header>
            <span class="card-title">设备状态</span>
          </template>

          <el-row :gutter="16">
            <el-col :xs="24" :sm="12">
              <div class="state" :class="`state--${playerTone}`">
                <el-icon :size="26"><component :is="playerIcon" /></el-icon>
                <div class="state__body">
                  <div class="state__label">播放状态</div>
                  <div class="state__value">{{ playerText }}</div>
                </div>
              </div>
            </el-col>

            <el-col :xs="24" :sm="12">
              <div class="state state--gap" :class="`state--${recTone}`">
                <el-icon :size="26"><component :is="recIcon" /></el-icon>
                <div class="state__body">
                  <div class="state__label">录音状态</div>
                  <div class="state__value">{{ recText }}</div>
                </div>
              </div>
            </el-col>
          </el-row>
        </el-card>
      </el-col>

      <el-col :xs="24" :lg="10">
        <el-card shadow="never" class="mb-16">
          <template #header>
            <span class="card-title">环境</span>
          </template>
          <el-row :gutter="16">
            <el-col :span="12">
              <div class="env" :class="{ abnormal: temp === null }">
                <div class="env__label">温度</div>
                <div class="env__value">
                  {{ temp === null ? '异常' : temp.toFixed(1) }}
                  <small v-if="temp !== null">℃</small>
                </div>
              </div>
            </el-col>
            <el-col :span="12">
              <div class="env" :class="{ abnormal: humi === null }">
                <div class="env__label">湿度</div>
                <div class="env__value">
                  {{ humi === null ? '异常' : humi.toFixed(0) }}
                  <small v-if="humi !== null">%</small>
                </div>
              </div>
            </el-col>
          </el-row>
        </el-card>
      </el-col>
    </el-row>
  </div>
</template>

<script setup>
import { computed } from 'vue'
import { CircleCheck, Clock, Connection, Cpu } from '@element-plus/icons-vue'
import { device, liveNum, online } from '../store/device'
import { PLAYER_LABEL, REC_LABEL, labelOf } from '../store/labels'

const temp = computed(() => liveNum('temp'))
const humi = computed(() => liveNum('humi'))
const rssi = computed(() => liveNum('rssi'))
const fw = computed(() => {
  const v = device.props['fw']
  return v === undefined || v === '' ? '—' : String(v)
})

const stateNum = computed(() => liveNum('state'))
const recNum = computed(() => liveNum('rec'))

const playerText = computed(() => labelOf(PLAYER_LABEL, stateNum.value))

const recText = computed(() => labelOf(REC_LABEL, recNum.value))

/* 图标 + 配色：一眼看出状态，不用读字 */
const playerIcon = computed(() => (stateNum.value === 2 ? 'VideoPause' : 'VideoPlay'))
const playerTone = computed(() => {
  const v = stateNum.value
  if (v === 1) return 'good'
  if (v === 2) return 'warn'
  return 'idle'
})

const recIcon = computed(() => (recNum.value === 2 ? 'Loading' : 'Microphone'))
const recTone = computed(() => {
  const v = recNum.value
  if (v === 1) return 'bad'
  if (v === 2) return 'warn'
  return 'idle'
})

const updatedText = computed(() =>
  device.latest
    ? new Date(device.latest).toLocaleTimeString('zh-CN', { hour12: false })
    : '—'
)

/** RSSI 转 1~4 格信号强度 */
function barsOf(r) {
  if (r === null) return 0
  if (r >= -55) return 4
  if (r >= -65) return 3
  if (r >= -75) return 2
  return 1
}

/** 信号三档：>=-60 好（绿），>=-75 中（黄），更差红 */
function levelOf(r) {
  if (r === null) return ''
  if (r >= -60) return 'good'
  if (r >= -75) return 'fair'
  return 'poor'
}

const metrics = computed(() => [
  {
    label: '设备状态',
    value: online.value ? '在线' : '离线',
    icon: CircleCheck,
    color: online.value ? 'green' : 'gray',
    abnormal: false
  },
  {
    label: '信号强度',
    value: rssi.value === null ? '异常' : `${Math.round(rssi.value)} dBm`,
    bars: barsOf(rssi.value),
    level: levelOf(rssi.value),
    icon: Connection,
    color: 'blue',
    abnormal: rssi.value === null
  },
  {
    label: '固件版本',
    value: fw.value,
    icon: Cpu,
    color: 'orange',
    abnormal: false
  },
  {
    label: '最近上报',
    value: updatedText.value,
    icon: Clock,
    color: 'gray',
    abnormal: false
  }
])
</script>

<style scoped>
.metric {
  height: 76px;
}

.metric :deep(.el-card__body) {
  display: flex;
  align-items: center;
  gap: 12px;
  width: 100%;
  padding: 14px 16px;
}

.metric__icon {
  display: flex;
  align-items: center;
  justify-content: center;
  width: 40px;
  height: 40px;
  border-radius: 10px;
  flex-shrink: 0;
}

.metric__icon--green { background: #f0f9eb; color: #67c23a; }
.metric__icon--blue { background: #ecf5ff; color: #409eff; }
.metric__icon--orange { background: #fdf6ec; color: #e6a23c; }
.metric__icon--gray { background: #f4f4f5; color: #909399; }

.metric__value {
  font-size: 18px;
  font-weight: 700;
  line-height: 1.25;
  color: #303133;
  font-variant-numeric: tabular-nums;
  display: flex;
  align-items: center;
  gap: 6px;
}

/* 数字和单位必须同一行，手机上也不能断 */
.metric__value > span:last-child {
  white-space: nowrap;
}

.metric__label {
  margin-top: 2px;
  font-size: 12.5px;
  color: #909399;
}

/* 信号强度三档边框：绿 / 黄 / 红 */
.metric--good { border-color: #67c23a; }
.metric--fair { border-color: #e6a23c; }
.metric--poor { border-color: #f56c6c; }

/* 信号柱状图 */
.bars {
  display: inline-flex;
  align-items: flex-end;
  gap: 2px;
  height: 16px;
  flex-shrink: 0;
}

.bars i {
  display: block;
  width: 4px;
  border-radius: 1px;
  background: #dcdfe6;
}

.bars i:nth-child(1) { height: 6px; }
.bars i:nth-child(2) { height: 10px; }
.bars i:nth-child(3) { height: 13px; }
.bars i:nth-child(4) { height: 16px; }

.bars i.on { background: #409eff; }

.card-title {
  font-weight: 600;
  color: #303133;
}

/* 播放/录音状态块 */
.state {
  display: flex;
  align-items: center;
  gap: 14px;
  padding: 14px 16px;
  border: 1px solid #ebeef5;
  border-radius: 10px;
  color: #909399;
}

.state__label {
  font-size: 12.5px;
  color: #909399;
}

.state__value {
  margin-top: 2px;
  font-size: 17px;
  font-weight: 600;
  color: #303133;
}

.state--good { border-color: #c2e7b0; background: #f0f9eb; color: #67c23a; }
.state--good .state__value { color: #529b2e; }

.state--warn { border-color: #f5dab1; background: #fdf6ec; color: #e6a23c; }
.state--warn .state__value { color: #b88230; }

.state--bad { border-color: #fbc4c4; background: #fef0f0; color: #f56c6c; }
.state--bad .state__value { color: #c45656; }

.env {
  border: 1px dashed #e4e7ed;
  border-radius: 8px;
  padding: 14px 16px;
}

.env__label {
  font-size: 13px;
  color: #909399;
}

.env__value {
  margin-top: 6px;
  font-size: 26px;
  font-weight: 700;
  color: #303133;
  font-variant-numeric: tabular-nums;
}

.env__value small {
  font-size: 13px;
  font-weight: 400;
  color: #909399;
}

.env.abnormal .env__value {
  color: #f56c6c;
  font-size: 18px;
}

/* 手机：卡片更紧凑，避免"数字 / 单位"被挤成两行 */
@media (max-width: 768px) {
  .metric {
    height: 68px;
  }

  .metric :deep(.el-card__body) {
    padding: 10px 12px;
    gap: 8px;
  }

  .metric__icon {
    width: 34px;
    height: 34px;
  }

  .metric__value {
    font-size: 15px;
    gap: 4px;
  }

  .metric__label {
    font-size: 11.5px;
  }

  .bars {
    height: 13px;
    gap: 1.5px;
  }

  .bars i { width: 3px; }
  .bars i:nth-child(1) { height: 5px; }
  .bars i:nth-child(2) { height: 8px; }
  .bars i:nth-child(3) { height: 11px; }
  .bars i:nth-child(4) { height: 13px; }

  /* 手机两列会堆叠，第二个状态块要和上面拉开间距 */
  .state--gap {
    margin-top: 10px;
  }
}
</style>
