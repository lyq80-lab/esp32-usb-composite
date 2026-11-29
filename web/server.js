#!/usr/bin/env node
/**
 * web/server.js —— OneNET 代理 + 静态页面服务
 *
 * 作用：浏览器不能直接调 iot-api.heclouds.com（自定义 Authorization 头会触发
 *       OPTIONS 预检，平台不实现预检；而且响应没有 CORS 头）。本服务做三件事：
 *         1. 自己生成 OneNET token（设备级、2018-10-31 算法）
 *         2. 代理 query-device-property / set-device-property 两个接口
 *         3. 把 index.html / app.js 发给浏览器（同源，天然没有 CORS 问题）
 *
 * 依赖：Node 18+（内置 fetch），无第三方包。
 * 用法：node web/server.js
 */

'use strict';

const http = require('http');
const fs = require('fs');
const path = require('path');
const os = require('os');

const { buildToken } = require('./lib/onenet-token');

const ROOT = __dirname;

/* 唯一的配置文件 devices.json（服务参数 + 设备列表）：
 *   {
 *     "server":  { "port": 8080, "web_pass": "" },
 *     "activeId": "dev1",
 *     "devices": [{ id, name, product_id, device_name, device_key, token, createdAt }]
 *   }
 * 可用环境变量 ONENET_DATA 指向另一份（测试用）。
 */
const DATA_PATH = process.env.ONENET_DATA
  ? path.resolve(process.env.ONENET_DATA)
  : path.join(ROOT, 'devices.json');

function saveStore() {
  try {
    fs.writeFileSync(DATA_PATH, JSON.stringify(store, null, 2));
  } catch (e) {
    console.error('保存 devices.json 失败：' + e.message);
  }
}

function loadStore() {
  let s = null;
  if (fs.existsSync(DATA_PATH)) {
    try {
      s = JSON.parse(fs.readFileSync(DATA_PATH, 'utf8').replace(/^\uFEFF/, ''));
    } catch (e) {
      console.error('devices.json 解析失败，将重建：' + e.message);
    }
  }
  if (!s || typeof s !== 'object') {
    s = {};
  }
  if (!s.server || typeof s.server !== 'object') {
    s.server = { port: 8080, web_pass: '' };
  }
  if (!Array.isArray(s.devices)) {
    s.devices = [];
  }
  if (!s.activeId && s.devices.length > 0) {
    s.activeId = s.devices[0].id;
  }
  return s;
}

let store = loadStore();
if (!fs.existsSync(DATA_PATH)) {
  saveStore();
}

const PORT = Number(store.server.port) || 8080;
const PASS = String(store.server.web_pass || '');

/** 当前选中的设备；没有设备时返回 null */
function activeDevice() {
  return store.devices.find((d) => d.id === store.activeId) || store.devices[0] || null;
}

/** 按 id 找设备；找不到返回 null */
function findDevice(id) {
  return store.devices.find((d) => d.id === id) || null;
}

/**
 * 对外返回设备信息。
 * 注意：device_key 是原样返回的——设备页要能查看/复制密钥。
 * 这个服务只应跑在可信局域网里；要暴露到公网务必设置 web_pass。
 */
function publicDevice(d) {
  return {
    id: d.id,
    name: d.name,
    product_id: d.product_id,
    device_name: d.device_name,
    device_key: d.device_key || '',
    has_key: !!d.device_key,
    has_token: !!d.token,
    createdAt: d.createdAt || 0,
    active: d.id === store.activeId,
  };
}

// ---------------------------------------------------------------- token

/** 当前设备的 token（每次调用重新签发，et 永远是 1 小时后） */
function makeToken() {
  const d = activeDevice();
  if (!d) {
    throw new Error('还没有添加设备');
  }
  if (!d.device_key) {
    throw new Error('当前设备没有填设备密钥，算不出 token');
  }
  return buildToken({
    productId: d.product_id,
    deviceName: d.device_name,
    keyBase64: d.device_key,
  });
}

// ---------------------------------------------------------------- OneNET 调用

const API_BASE = 'https://iot-api.heclouds.com';

async function oneNet(pathname, query, method = 'GET', body) {
  const url = `${API_BASE}${pathname}?${new URLSearchParams(query)}`;
  const r = await fetch(url, {
    method,
    headers: { Authorization: makeToken(), 'content-type': 'application/json' },
    body: body ? JSON.stringify(body) : undefined,
    signal: AbortSignal.timeout(10000),
  });
  const text = await r.text();
  let json;
  try {
    json = JSON.parse(text);
  } catch {
    throw new Error(`OneNET 返回非 JSON（HTTP ${r.status}）：${text.slice(0, 200)}`);
  }
  if (r.status !== 200) {
    throw new Error(`OneNET HTTP ${r.status}：${json.error || text.slice(0, 120)}`);
  }
  return json;
}

/** 平台不同接口的报错字段不统一（error / msg / message），统一取一个 */
function errText(j, fallback) {
  if (!j) return fallback;
  return j.error || j.msg || j.message
    || (j.errno !== undefined ? `errno ${j.errno}` : fallback);
}

/**
 * 成功判定。
 * 新版 iot-api 返回 {"code":0,"msg":"succ","data":...}（成功）/
 * {"code":10403,"msg":"authentication failed..."}（失败）——用的是 code。
 * 老文档里写作 errno，两个都认。
 */
function isOk(j) {
  return !!j && (j.code === 0 || j.errno === 0);
}

// set-device-property 的 params 有两种写法（平台不同版本/文档不一致），
// 这里自动探测：OneJSON 风格 {"vol":{"value":18}} 和简写 {"vol":18}，谁成功用谁。
let setFormat = null;

async function setProperties(params) {
  const d = activeDevice();
  if (!d) {
    throw new Error('还没有添加设备');
  }
  const forms = setFormat ? [setFormat] : ['onejson', 'simple'];
  let lastErr = null;

  for (const form of forms) {
    const payload = form === 'onejson'
      ? Object.fromEntries(Object.entries(params).map(([k, v]) => [k, { value: v }]))
      : params;

    const j = await oneNet('/thingmodel/set-device-property', {}, 'POST', {
      product_id: d.product_id,
      device_name: d.device_name,
      id: String(Date.now()),
      params: payload,
    });

    if (isOk(j)) {
      if (setFormat !== form) {
        setFormat = form;
        console.log(`[set] 使用 ${form} 形式的 params`);
      }
      return j;
    }
    lastErr = j;
  }
  const e = new Error(errText(lastErr, '未知错误'));
  e.errno = lastErr ? (lastErr.code !== undefined ? lastErr.code : lastErr.errno) : undefined;
  throw e;
}

// ---------------------------------------------------------------- HTTP 工具

const MIME = {
  '.html': 'text/html; charset=utf-8',
  '.js': 'application/javascript; charset=utf-8',
  '.css': 'text/css; charset=utf-8',
  '.json': 'application/json; charset=utf-8',
  '.svg': 'image/svg+xml',
  '.png': 'image/png',
  '.ico': 'image/x-icon',
};

function sendJson(res, code, obj) {
  const body = JSON.stringify(obj);
  res.writeHead(code, {
    'content-type': 'application/json; charset=utf-8',
    'cache-control': 'no-store',
  });
  res.end(body);
}

function readBody(req) {
  return new Promise((resolve, reject) => {
    let buf = '';
    req.on('data', (c) => {
      buf += c;
      if (buf.length > 8192) {
        reject(new Error('请求体过大'));
        req.destroy();
      }
    });
    req.on('end', () => {
      if (!buf) return resolve({});
      try {
        resolve(JSON.parse(buf));
      } catch {
        reject(new Error('请求体不是合法 JSON'));
      }
    });
    req.on('error', reject);
  });
}

/* 静态文件只从 dist/ 里取（npm run build 的产物）。
 * 不能用"排除法"——devices.json 就在上一级，里面是所有设备的密钥，
 * 一旦被当静态文件发出去就等于公开了（浏览器 /devices.json 直接能拿到）。
 * 这里用白名单目录 + 越界校验，保证 web/*.json 永远发不出去。 */
const DIST = path.join(ROOT, 'dist');

function sendFile(res, file) {
  fs.readFile(file, (err, buf) => {
    if (err) return sendJson(res, 404, { error: 'not found' });
    res.writeHead(200, {
      'content-type': MIME[path.extname(file)] || 'application/octet-stream',
      // index.html 不缓存，带 hash 的资源可以长缓存
      'cache-control': path.basename(file) === 'index.html' ? 'no-store' : 'max-age=86400',
    });
    res.end(buf);
  });
}

function serveStatic(req, res) {
  let p = decodeURIComponent(new URL(req.url, 'http://localhost').pathname);
  if (p === '/' || p === '') p = '/index.html';

  // 去掉可能的前导 ../，再拼到 dist 下，最后校验没有越界
  const rel = path.normalize(p).replace(/^([/\\])+/, '');
  const file = path.join(DIST, rel);
  if (!file.startsWith(DIST)) return sendJson(res, 403, { error: 'forbidden' });

  fs.stat(file, (err, st) => {
    if (!err && st.isFile()) return sendFile(res, file);

    // SPA 回退：前端路由（/workbench 之类）一律回 index.html
    const index = path.join(DIST, 'index.html');
    fs.stat(index, (e2, st2) => {
      if (e2 || !st2.isFile()) {
        res.writeHead(503, { 'content-type': 'text/html; charset=utf-8' });
        return res.end(
          '<h3>前端还没构建</h3><p>在 web 目录执行：</p>' +
          '<pre>npm install\nnpm run build</pre>' +
          '<p>然后刷新本页（开发阶段也可以用 <code>npm run dev</code>，访问 5173 端口）。</p>'
        );
      }
      sendFile(res, index);
    });
  });
}

/** 把 OneNET 的 [{identifier,value,time}] 摊平成 {identifier: value}，并算出最新时间 */
function normalizeState(j) {
  const props = {};
  const times = {};
  const list = Array.isArray(j.data) ? j.data : [];
  for (const it of list) {
    if (!it || !it.identifier) continue;
    // 设备从没上报过的属性，平台只回物模型定义（有 name/access_mode，没有 value）
    if (it.value === undefined) continue;
    props[it.identifier] = it.value;
    // 有的接口给毫秒时间戳，有的给秒，统一成毫秒
    const t = Number(it.time) || 0;
    times[it.identifier] = t < 1e12 ? t * 1000 : t;
  }
  const latest = Object.values(times).reduce((a, b) => (b > a ? b : a), 0);
  return { props, times, latest };
}

// ---------------------------------------------------------------- 路由

async function handleApi(req, res, pathname) {
  // 可选访问口令：devices.json 的 server.web_pass 填了才校验
  if (PASS && req.headers['x-pass'] !== PASS) {
    return sendJson(res, 401, { ok: false, error: '需要访问口令' });
  }

  if (pathname === '/api/state' && req.method === 'GET') {
    const d = activeDevice();
    if (!d) {
      return sendJson(res, 200, { ok: false, error: '还没有添加设备，请到「设备」页添加' });
    }
    const j = await oneNet('/thingmodel/query-device-property', {
      product_id: d.product_id,
      device_name: d.device_name,
    });
    if (!isOk(j)) {
      return sendJson(res, 200, {
        ok: false,
        errno: j.code !== undefined ? j.code : j.errno,
        error: errText(j, '查询失败'),
        raw: j,
      });
    }
    const { props, times, latest } = normalizeState(j);
    return sendJson(res, 200, { ok: true, props, times, latest });
  }

  if (pathname === '/api/set' && req.method === 'POST') {
    const body = await readBody(req);
    const params = body && body.params;
    if (!params || typeof params !== 'object' || !Object.keys(params).length) {
      return sendJson(res, 400, { ok: false, error: '缺少 params' });
    }
    try {
      const j = await setProperties(params);
      return sendJson(res, 200, { ok: true, set_format: setFormat });
    } catch (e) {
      return sendJson(res, 200, { ok: false, errno: e.errno, error: e.message });
    }
  }

  if (pathname === '/api/health') {
    const d = activeDevice();
    return sendJson(res, 200, {
      ok: true,
      product_id: d ? d.product_id : '',
      device_name: d ? d.device_name : '',
      device_id: d ? d.id : '',
      set_format: setFormat,
      web_pass: PASS ? 'on' : 'off',
    });
  }

  /* ---------------- 设备管理 ---------------- */

  if (pathname === '/api/devices' && req.method === 'GET') {
    return sendJson(res, 200, {
      ok: true,
      active: store.activeId,
      devices: store.devices.map(publicDevice),
    });
  }

  if (pathname === '/api/devices' && req.method === 'POST') {
    const b = await readBody(req);
    const pid = String(b.product_id || '').trim();
    const dn = String(b.device_name || '').trim();
    const key = String(b.device_key || '').replace(/\s+/g, '');
    const token = String(b.token || '').trim();

    if (!pid || !dn) {
      return sendJson(res, 400, { ok: false, error: 'product_id 和 device_name 必填' });
    }
    if (!key && !token) {
      return sendJson(res, 400, { ok: false, error: 'device_key 和 token 至少填一个' });
    }
    if (store.devices.some((x) => x.product_id === pid && x.device_name === dn)) {
      return sendJson(res, 409, { ok: false, error: '这台设备已经在列表里了' });
    }

    const dev = {
      id: 'd' + Date.now().toString(36),
      name: String(b.name || dn).trim(),
      product_id: pid,
      device_name: dn,
      device_key: key,
      token,
      createdAt: Date.now(),
    };
    store.devices.push(dev);
    store.activeId = dev.id;   /* 新加的设备直接切过去 */
    saveStore();
    return sendJson(res, 200, { ok: true, device: publicDevice(dev) });
  }

  /* 编辑设备：key/token 留空表示"不修改" */
  if (pathname === '/api/devices/update' && req.method === 'POST') {
    const b = await readBody(req);
    const dev = findDevice(b.id);
    if (!dev) return sendJson(res, 404, { ok: false, error: '设备不存在' });

    const pid = String(b.product_id || '').trim();
    const dn = String(b.device_name || '').trim();
    if (!pid || !dn) {
      return sendJson(res, 400, { ok: false, error: 'product_id 和 device_name 必填' });
    }
    if (store.devices.some((x) => x.id !== dev.id && x.product_id === pid && x.device_name === dn)) {
      return sendJson(res, 409, { ok: false, error: '这台设备已经在列表里了' });
    }

    dev.product_id = pid;
    dev.device_name = dn;
    dev.name = String(b.name || dn).trim();

    const key = String(b.device_key || '').replace(/\s+/g, '');
    if (key) dev.device_key = key;

    const token = String(b.token || '').trim();
    if (token) dev.token = token;

    if (!dev.device_key && !dev.token) {
      return sendJson(res, 400, { ok: false, error: 'device_key 和 token 至少填一个' });
    }

    saveStore();
    return sendJson(res, 200, { ok: true, device: publicDevice(dev) });
  }

  if (pathname === '/api/devices/active' && req.method === 'POST') {
    const b = await readBody(req);
    const dev = findDevice(b.id);
    if (!dev) return sendJson(res, 404, { ok: false, error: '设备不存在' });
    store.activeId = dev.id;
    saveStore();
    return sendJson(res, 200, { ok: true, device: publicDevice(dev) });
  }

  if (pathname === '/api/devices/remove' && req.method === 'POST') {
    const b = await readBody(req);
    if (store.devices.length <= 1) {
      return sendJson(res, 400, { ok: false, error: '至少要保留一台设备' });
    }
    const idx = store.devices.findIndex((x) => x.id === b.id);
    if (idx < 0) return sendJson(res, 404, { ok: false, error: '设备不存在' });
    store.devices.splice(idx, 1);
    if (store.activeId === b.id) store.activeId = store.devices[0].id;
    saveStore();
    return sendJson(res, 200, { ok: true, active: store.activeId });
  }

  return sendJson(res, 404, { ok: false, error: 'unknown api' });
}

const server = http.createServer(async (req, res) => {
  const pathname = new URL(req.url, 'http://localhost').pathname;
  try {
    if (pathname.startsWith('/api/')) {
      await handleApi(req, res, pathname);
    } else {
      serveStatic(req, res);
    }
  } catch (e) {
    console.error(`[${req.method} ${pathname}] ${e.message}`);
    if (!res.headersSent) sendJson(res, 502, { ok: false, error: e.message });
    else res.end();
  }
});

// ---------------------------------------------------------------- 启动

/**
 * 列出局域网地址。
 * 排除虚拟机网卡（VMware/VirtualBox/Hyper-V）、蓝牙、VPN 这类手机根本到不了的地址——
 * 之前把它们也打印出来，很容易照着第一个地址在手机上打不开。
 */
function lanAddresses() {
  const skip = /vmware|virtualbox|vethernet|hyper-?v|loopback|bluetooth|tailscale|zerotier|wsl/i;
  const out = [];
  for (const [name, list] of Object.entries(os.networkInterfaces())) {
    if (skip.test(name)) continue;
    for (const it of list || []) {
      if (it.family !== 'IPv4' || it.internal) continue;
      if (it.address.startsWith('169.254.')) continue;   // 没拿到 DHCP 的自分配地址
      out.push({ name, address: it.address });
    }
  }
  /* 无线网卡排前面 */
  out.sort((a, b) => (/wi-?fi|wlan|无线/i.test(b.name) ? 1 : 0) - (/wi-?fi|wlan|无线/i.test(a.name) ? 1 : 0));
  return out;
}

server.listen(PORT, '0.0.0.0', () => {
  const d = activeDevice();
  console.log('');
  console.log('  OneNET 中控台已启动');
  console.log(`  当前设备 : ${d ? `${d.product_id} / ${d.device_name}` : '（还没有设备，去网页"设备"页添加）'}`);
  console.log(`  设备总数 : ${store.devices.length}`);
  console.log(`  访问口令 : ${PASS ? '已开启' : '未开启（局域网自用可不管）'}`);
  console.log('');
  console.log(`  电脑打开: http://localhost:${PORT}`);
  const lan = lanAddresses();
  if (lan.length === 0) {
    console.log('  手机打开: 没找到可用的局域网地址（只看到虚拟网卡？）');
  }
  for (const it of lan) {
    console.log(`  手机打开: http://${it.address}:${PORT}      （${it.name}，需同一 WiFi）`);
  }
  console.log('');
  console.log('  按 Ctrl+C 停止');
  console.log('');
});

server.on('error', (e) => {
  if (e.code === 'EADDRINUSE') {
    console.error(`端口 ${PORT} 已被占用，改 devices.json 里的 server.port`);
  } else {
    console.error(e.message);
  }
  process.exit(1);
});
