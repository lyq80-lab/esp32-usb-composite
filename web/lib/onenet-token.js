'use strict';

/**
 * OneNET 设备级 token 生成（2018-10-31 算法）。
 *
 *   StringForSignature = et \n method \n res \n version
 *   sign               = base64(HMAC-<method>(base64decode(key), StringForSignature))
 *   token              = version=2018-10-31&res=...&et=...&method=...&sign=...
 *
 * server.js / tools/token.js / tools/device-sim.js 共用这一份实现，
 * 免得三处各写一遍、改一处忘两处。
 */

const crypto = require('crypto');

const VERSION = '2018-10-31';
const SUPPORTED = ['md5', 'sha1', 'sha256'];

/**
 * @param {object} opt
 * @param {string} opt.productId   产品 ID
 * @param {string} opt.deviceName  设备名称
 * @param {string} opt.keyBase64   设备密钥（Base64 原文，允许带空格换行）
 * @param {number} [opt.et]        过期时间（Unix 秒），默认 1 小时后
 * @param {string} [opt.method]    md5 | sha1 | sha256，默认 sha1
 * @returns {string} 可直接当 MQTT 密码 / HTTP Authorization 用
 */
function buildToken({ productId, deviceName, keyBase64, et, method = 'sha1' }) {
  if (!productId || !deviceName) {
    throw new Error('productId / deviceName 不能为空');
  }
  if (!SUPPORTED.includes(method)) {
    throw new Error(`不支持的签名方式：${method}`);
  }

  const key = Buffer.from(String(keyBase64 || '').replace(/\s+/g, ''), 'base64');
  if (key.length < 8) {
    throw new Error('设备密钥看起来不是 Base64（解码后太短）');
  }

  const expires = Number(et) > 0 ? Number(et) : Math.floor(Date.now() / 1000) + 3600;
  const res = `products/${productId}/devices/${deviceName}`;
  const sfs = `${expires}\n${method}\n${res}\n${VERSION}`;
  const sign = crypto.createHmac(method, key).update(sfs, 'utf8').digest('base64');

  const enc = (s) => encodeURIComponent(s);
  return `version=${VERSION}&res=${enc(res)}&et=${expires}&method=${method}&sign=${enc(sign)}`;
}

/** 从 token 里取出 et（调试用） */
function tokenExpiry(token) {
  const m = /[?&]et=(\d+)/.exec(String(token || ''));
  return m ? Number(m[1]) : 0;
}

module.exports = { buildToken, tokenExpiry, VERSION };
