import { computed, reactive } from 'vue'

/* 物模型 identifier 映射：控制台里改了名字，只改这张表 */
export const ID = {
  temp: 'temperature',
  humi: 'humidity',
  state: 'player_state',
  track: 'track_name',
  index: 'track_index',
  total: 'track_total',
  pos: 'track_pos',
  dur: 'track_dur',
  volume: 'volume',
  output: 'output',
  rec: 'rec_state',
  cmd: 'player_cmd',
  recCmd: 'record_cmd',
  seq: 'cmd_seq',
  result: 'cmd_result',
  rssi: 'rssi',
  fw: 'fw'
}

const POLL_MS = 2000
const OFFLINE_MS = 120000
const STALE_MS = 90000

export const device = reactive({
  info: { product_id: '', device_name: '' },
  props: {},
  times: {},
  latest: 0,
  now: Date.now(),
  error: '',
  loaded: false,
  devices: [],        // 已登记的设备（服务端脱敏，不含 key/token 本体）
  activeId: ''        // 当前选中的设备 id
})

/** 整机在线：最近一次上报在 2 分钟内 */
export const online = computed(
  () => device.latest > 0 && device.now - device.latest < OFFLINE_MS
)

/* ---------------- 访问口令（devices.json 的 server.web_pass 设了才需要） ---------------- */

function readPass() {
  const fromUrl = new URLSearchParams(location.search).get('pass')
  if (fromUrl) localStorage.setItem('webPass', fromUrl)
  return fromUrl || localStorage.getItem('webPass') || ''
}

const pass = readPass()

function headers(json) {
  const h = {}
  if (json) h['content-type'] = 'application/json'
  if (pass) h['x-pass'] = pass
  return h
}

/* ---------------- 读 ---------------- */

export async function fetchHealth() {
  try {
    const r = await fetch('/api/health', { headers: headers() })
    const j = await r.json()
    if (j.ok) device.info = { product_id: j.product_id, device_name: j.device_name }
  } catch {
    /* 忽略：健康检查失败不影响主流程 */
  }
}

export async function fetchState() {
  device.now = Date.now()
  try {
    const r = await fetch('/api/state', { headers: headers() })
    if (r.status === 401) {
      device.error = '需要访问口令：网址后面加 ?pass=你的口令'
      return
    }
    const j = await r.json()
    if (!j.ok) {
      device.error = j.error || `errno ${j.errno}`
      return
    }
    device.error = ''
    device.props = j.props || {}
    device.times = j.times || {}
    device.latest = j.latest || 0
    device.loaded = true
  } catch (e) {
    device.error = `连不上本地服务：${e.message}`
  }
}

/* ---------------- 写 ---------------- */

export async function setProps(params) {
  const r = await fetch('/api/set', {
    method: 'POST',
    headers: headers(true),
    body: JSON.stringify({ params })
  })
  const j = await r.json()
  if (!j.ok) throw new Error(j.error || `errno ${j.errno}`)
  return j
}

/**
 * 把平台报错翻译成人话。
 * 最常见的是物模型里没定义某个枚举值：平台会整条下发都拒掉，
 * 报错原文是 "identifier: xxx, error: enum not exist"，很难一眼看懂。
 */
export function friendlyError(e) {
  const msg = String((e && e.message) || e || '')
  if (/enum not exist/i.test(msg)) {
    const m = msg.match(/identifier:\s*([\w]+)/i)
    const field = m ? m[1] : '该属性'
    return `${msg}\n→ 物模型里 ${field} 缺少这个枚举值，去 OneNET 控制台补上后再试`
  }
  return msg
}

/* ---------------- 取值 ---------------- */

export function numOf(key) {
  const n = Number(device.props[ID[key]])
  return Number.isFinite(n) ? n : null
}

export function strOf(key) {
  const v = device.props[ID[key]]
  return v === undefined || v === '' ? null : String(v)
}

/**
 * 平台会保留属性的"最后值"，设备停报后旧值仍然在。
 * 所以必须按每个属性自己的时间戳判断新鲜度，不能只看值是否存在。
 */
export function fresh(key, maxAge = STALE_MS) {
  const t = device.times[ID[key]]
  return Number.isFinite(t) && Date.now() - t < maxAge
}

export function liveNum(key) {
  return fresh(key) ? numOf(key) : null
}

export function liveStr(key) {
  return fresh(key) ? strOf(key) : null
}

/** 命令序号：毫秒对数取模，保证每次不同且不溢出 int32 */
export function nextSeq() {
  return Date.now() % 1000000000
}

/* ---------------- 多设备 ---------------- */

/** 拉取设备列表（服务端脱敏，不含 key/token） */
export async function fetchDevices() {
  try {
    const r = await fetch('/api/devices', { headers: headers() })
    const j = await r.json()
    if (j.ok) {
      device.devices = j.devices || []
      device.activeId = j.active || ''
    }
  } catch {
    /* 忽略：列表拉不到不影响主页面 */
  }
}

async function devicePost(url, body) {
  const r = await fetch(url, {
    method: 'POST',
    headers: headers(true),
    body: JSON.stringify(body)
  })
  const j = await r.json()
  if (!j.ok) throw new Error(j.error || '操作失败')
  return j
}

function clearState() {
  device.props = {}
  device.times = {}
  device.latest = 0
  device.loaded = false
}

/** 切换当前设备：清掉旧设备的数据再重新拉 */
export async function selectDevice(id) {
  await devicePost('/api/devices/active', { id })
  clearState()
  await fetchDevices()
  await fetchHealth()
  await fetchState()
}

/** 添加设备（product_id / device_name / device_key / token） */
export async function addDevice(form) {
  const j = await devicePost('/api/devices', form)
  clearState()
  await fetchDevices()
  await fetchHealth()
  await fetchState()
  return j.device
}

/** 编辑设备（device_key / token 留空表示不修改） */
export async function updateDevice(form) {
  const j = await devicePost('/api/devices/update', form)
  await fetchDevices()
  await fetchHealth()
  await fetchState()
  return j.device
}

/** 删除设备（最后一台不能删） */
export async function removeDevice(id) {
  await devicePost('/api/devices/remove', { id })
  clearState()
  await fetchDevices()
  await fetchHealth()
  await fetchState()
}

/* ---------------- 轮询 ---------------- */

let timer = null

export function startPolling() {
  if (timer) return
  fetchHealth()
  fetchDevices()
  const tick = async () => {
    await fetchState()
    timer = setTimeout(tick, POLL_MS)
  }
  tick()
}
