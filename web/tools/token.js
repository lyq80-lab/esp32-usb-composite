#!/usr/bin/env node
/**
 * web/tools/token.js —— 打印 MQTTX / 固件要用的连接参数
 *
 * 用法：
 *   node web/tools/token.js                      # 读 web/devices.json 的当前设备
 *   node web/tools/token.js D:\x\devices.json    # 读指定文件
 *   node web/tools/token.js --et 2070000000      # 指定过期时间（给固件的长期 token）
 *
 * 零依赖，只算 token，不联网。
 */
'use strict';

const fs = require('fs');
const path = require('path');
const { buildToken } = require('../lib/onenet-token');

/* 参数：--et <unix秒> 指定过期时间 */
const argv = process.argv.slice(2);
let dataArg = null;
let etArg = 0;
for (let i = 0; i < argv.length; i++) {
  if (argv[i] === '--et' && i + 1 < argv.length) {
    etArg = Number(argv[++i]) || 0;
  } else if (!argv[i].startsWith('--')) {
    dataArg = argv[i];
  }
}

const dataPath = dataArg || path.join(__dirname, '..', 'devices.json');
if (!fs.existsSync(dataPath)) {
  console.error('找不到数据文件：' + dataPath);
  process.exit(1);
}

const data = JSON.parse(fs.readFileSync(dataPath, 'utf8').replace(/^\uFEFF/, ''));
const dev = (data.devices || []).find((d) => d.id === data.activeId) || (data.devices || [])[0];

if (!dev || !dev.product_id || !dev.device_name || !dev.device_key) {
  console.error('devices.json 里没有可用设备（需要 product_id / device_name / device_key）');
  process.exit(1);
}

const PID = String(dev.product_id).trim();
const DEV = String(dev.device_name).trim();
const et = etArg > 0 ? etArg : Math.floor(Date.now() / 1000) + 3600;

let token;
try {
  token = buildToken({ productId: PID, deviceName: DEV, keyBase64: dev.device_key, et });
} catch (e) {
  console.error(e.message);
  process.exit(1);
}

const topic = (suffix) => `$sys/${PID}/${DEV}/${suffix}`;

console.log(`
OneNET MQTT 连接参数（MQTTX 调试 / 或写进固件）
════════════════════════════════════════════════════
 Host      : mqttstls.heclouds.com    ← TLS 加密（注意不是 mqtts.heclouds.com:8883）
 Port      : 8883
（明文备选：mqtts.heclouds.com:1883，同一套 token 也能连）
 Client ID : ${DEV}
 Username  : ${PID}
 Password  : ${token}
════════════════════════════════════════════════════
 token 到期 : ${new Date(et * 1000).toLocaleString('zh-CN', { hour12: false })}
             ${etArg > 0 ? '（--et 指定的长期 token）' : '（默认 1 小时，MQTTX 调试够用）'}
════════════════════════════════════════════════════
 给固件用：把上面 Password 整串粘到
   components/onenet_mqtt/include/onenet_app_cfg.h 的 ONENET_TOKEN
 并记得把过期时间设远一点，例如：
   node web/tools/token.js --et 2070000000     # 2035 年
════════════════════════════════════════════════════
 上报主题  : ${topic('thing/property/post')}

 订阅主题  : ${topic('thing/property/set')}
             ${topic('thing/property/post/reply')}
════════════════════════════════════════════════════
`);
