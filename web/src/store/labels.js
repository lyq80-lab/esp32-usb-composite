/**
 * 物模型枚举 → 中文。
 * 页面上原来各写一份（工作台/MP3/录音），改码表要改三处，统一放这里。
 */

export const PLAYER_LABEL = { 0: '空闲', 1: '播放中', 2: '暂停' }

export const REC_LABEL = { 0: '空闲', 1: '录音中', 2: '压缩中' }

export const OUTPUT_LABEL = { 0: '扬声器', 1: '耳机' }

/** cmd_result：设备执行完命令回写的结果码 */
export const RESULT_LABEL = {
  0: '成功',
  1: '参数错误',
  2: '设备忙',
  3: '不支持',
  4: '文件不存在',
  5: 'TF卡未挂载'
}

/** player_cmd 码表 */
export const CMD = { play: 1, stop: 2, next: 3, prev: 4, pause: 5 }

/** record_cmd 码表 */
export const REC_CMD = { start: 0, stop: 1 }

/** 取标签，未知值原样返回（方便发现物模型新增了枚举） */
export function labelOf(map, v) {
  if (v === null || v === undefined) return '未上报'
  return map[v] || String(v)
}
