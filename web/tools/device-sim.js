#!/usr/bin/env node
/**
 * web/tools/device-sim.js —— 在 PC 上模拟 ESP32 设备
 *
 * 用途：固件还没写的时候，先用它把「设备 → OneNET → 网页」整条链路跑通。
 *   1. 用设备的 clientId/username/token 连上 OneNET
 *   2. 每 5 秒上报一次假数据（温湿度、播放状态、曲目、音量…）
 *   3. 订阅下行属性设置，收到命令就"扮演"设备执行并回 set_reply
 *
 * 用法：
 *   cd web
 *   npm install                  # 只需一次（mqtt 已在 devDependencies）
 *   node tools/device-sim.js     # 读 ../devices.json 的当前设备
 *
 * 注意：设备名是排他的，模拟器开着时真机不能同时连（会互踢）。
 */
'use strict';

const fs = require('fs');
const path = require('path');
const { buildToken } = require('../lib/onenet-token');

let mqtt;
try {
  mqtt = require('mqtt');
} catch {
  console.error('缺少依赖，先在 web 目录执行：npm install');
  process.exit(1);
}

/* ---------------- 配置（读 devices.json 里当前选中的设备） ---------------- */

const dataPath = process.argv[2] || path.join(__dirname, '..', 'devices.json');
const data = JSON.parse(fs.readFileSync(dataPath, 'utf8').replace(/^\uFEFF/, ''));
const dev = (data.devices || []).find((d) => d.id === data.activeId) || (data.devices || [])[0];

if (!dev || !dev.product_id || !dev.device_name || !dev.device_key) {
  console.error(`devices.json 里没有可用设备：${dataPath}`);
  process.exit(1);
}

const PID = String(dev.product_id).trim();
const DEV = String(dev.device_name).trim();
const token = buildToken({ productId: PID, deviceName: DEV, keyBase64: dev.device_key });

const T = {
  post: `$sys/${PID}/${DEV}/thing/property/post`,
  postReply: `$sys/${PID}/${DEV}/thing/property/post/reply`,
  set: `$sys/${PID}/${DEV}/thing/property/set`,
  setReply: `$sys/${PID}/${DEV}/thing/property/set_reply`,
};

/* ---------------- 假设备状态（identifier 必须和物模型一致） ---------------- */

const TRACKS = ['稻香.mp3', '晴天.mp3', '夜曲.mp3', '七里香.mp3', '搁浅.mp3'];

const state = {
  temperature: 26.4,
  humidity: 58,
  player_state: 0,        // 0 空闲 / 1 播放中
  track_name: TRACKS[2],
  track_index: 3,
  track_total: TRACKS.length,
  volume: 18,
  output: 0,              // 0 扬声器 / 1 耳机
  rec_state: 0,
  cmd_result: 0,
  rssi: -58,
  fw: 'sim-0.1',
};

let lastSeq = 0;
let timer = null;

/* ---------------- 上报 ---------------- */

function buildPayload() {
  const params = {};
  for (const [k, v] of Object.entries(state)) params[k] = { value: v };
  return JSON.stringify({ id: String(Date.now()), version: '1.0', params });
}

function report(why) {
  if (!client.connected) return;
  client.publish(T.post, buildPayload(), { qos: 1 }, (err) => {
    if (err) console.error('上报失败:', err.message);
    else console.log(`→ 上报 ${why || ''}  vol=${state.volume} state=${state.player_state} track=${state.track_name}`);
  });
}

/* ---------------- 下行处理 ---------------- */

function getValue(params, key) {
  const v = params[key];
  if (v === undefined) return undefined;
  return v && typeof v === 'object' && 'value' in v ? v.value : v;
}

function handleSet(raw, topic) {
  let msg;
  try {
    msg = JSON.parse(raw);
  } catch {
    console.error('收到的下行不是 JSON:', raw);
    return;
  }

  const id = msg.id;
  const params = msg.params || {};
  console.log(`← 下发 [${topic}] ${JSON.stringify(params)}`);

  // 命令去重：cmd_seq 没变大就只回执、不重复执行
  const seq = Number(getValue(params, 'cmd_seq'));
  const cmd = Number(getValue(params, 'player_cmd'));
  const fresh = !Number.isFinite(seq) || seq > lastSeq;
  if (Number.isFinite(seq)) lastSeq = seq;

  if (fresh) {
    const vol = Number(getValue(params, 'volume'));
    if (Number.isFinite(vol)) state.volume = Math.max(0, Math.min(33, vol));

    const out = Number(getValue(params, 'output'));
    if (Number.isFinite(out) && (out === 0 || out === 1)) state.output = out;

    switch (cmd) {
      case 1:
        state.player_state = 1;
        break;
      case 2:
        state.player_state = 0;
        break;
      case 3: {
        const n = state.track_total || 1;
        state.track_index = (state.track_index % n) + 1;
        state.track_name = TRACKS[state.track_index - 1] || state.track_name;
        state.player_state = 1;
        break;
      }
      case 4: {
        const n = state.track_total || 1;
        state.track_index = ((state.track_index - 2 + n) % n) + 1;
        state.track_name = TRACKS[state.track_index - 1] || state.track_name;
        state.player_state = 1;
        break;
      }
      default:
        break;
    }
    state.cmd_result = 0;
    report('(命令后)');
  } else {
    console.log(`  cmd_seq=${seq} 不大于上次 ${lastSeq}，判为重复，跳过执行`);
  }

  // 必须回 set_reply，否则平台侧显示下发超时
  client.publish(T.setReply, JSON.stringify({ id, code: 200, msg: 'ok' }), { qos: 1 });
}

/* ---------------- 连接 ---------------- */

const client = mqtt.connect('mqtts://mqttstls.heclouds.com:8883', {
  clientId: DEV,
  username: PID,
  password: token,
  keepalive: 60,
  connectTimeout: 10000,
  reconnectPeriod: 5000,
  // 加密入口是 mqttstls.heclouds.com:8883（注意不是 mqtts.heclouds.com:8883，
  // 那个是另一套服务，会一直报 Bad username or password）。
  // 明文入口是 mqtts.heclouds.com:1883，同一套 token 也能连。
  // 证书是自签的（C=CN, O=CMIOT, CN=OneNET MQTTS，2019→2049），Node 默认不信任。
  rejectUnauthorized: false,
});

client.on('connect', () => {
  console.log(`✔ 已连接 OneNET（设备名 ${DEV}）`);
  client.subscribe([T.set, T.postReply], { qos: 1 }, (err) => {
    if (err) console.error('订阅失败:', err.message);
    else console.log('✔ 已订阅下行主题，网页上的操作会出现在这里');
  });
  report('(上线)');
  clearInterval(timer);
  timer = setInterval(() => {
    state.temperature = +(25 + Math.random() * 3).toFixed(1);
    state.humidity = Math.round(55 + Math.random() * 10);
    state.rssi = -50 - Math.round(Math.random() * 20);
    report();
  }, 5000);
});

client.on('message', (topic, payload) => {
  const text = payload.toString();
  if (topic === T.postReply) {
    console.log(`  平台回执: ${text}`);
    return;
  }
  if (topic === T.set) handleSet(text, topic);
});

client.on('error', (e) => console.error('MQTT 错误:', e.message));
client.on('close', () => console.log('连接断开，5 秒后重连…'));

process.on('SIGINT', () => {
  console.log('\n退出模拟器');
  clearInterval(timer);
  client.end(true, () => process.exit(0));
});
