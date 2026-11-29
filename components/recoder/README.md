# recoder 组件

录音 + MP3 压缩。

## 流程

```text
recoder_start()
  ├─ 创建 /udisk/RECORDER
  ├─ 生成 RECxxxxx.wav + 44 字节 WAV 头
  ├─ ES8388: ADC 开、DAC 关、MIC 通道 1、PGA/ALC
  ├─ I2S RX 使能
  └─ 创建录音任务（优先级 8）

录音任务
  ├─ i2s_channel_read(16KB) -> fwrite
  ├─ 更新时长/数据量
  └─ stop 后回写 WAV 头

压缩阶段（同一任务，优先级降到 4）
  ├─ 读取 WAV PCM
  ├─ Shine 编码为 128kbps MP3
  ├─ 默认删除 WAV（REC_KEEP_WAV=0）
  └─ 恢复 ES8388 DAC/输出/音量/功放
```

## 前提

- 调用前 TF 卡已挂载到 `/udisk`（`MOUNT_APP`）；
- 录音前必须停止 MP3 播放。

## 文件

```text
/udisk/RECORDER/REC00001.wav
/udisk/RECORDER/REC00001.mp3
```

## Shine

- 定点 MP3 编码器，LGPL 2.0，许可证见 `shine/COPYING`；
- 采样率 44.1kHz、立体声、16-bit PCM、128kbps；
- 编码不是实时任务，停止录音后再压缩，编码期间 UI 仍可响应。

## 注意

- 录音任务优先级 8，编码阶段降到 4，避免阻塞 LVGL；
- 编码器状态约 100KB，`calloc` 会落到 PSRAM；
- 录音期间 TF 卡保持 APP 模式，电脑上的 U 盘会消失；
- 录音目录目前不在音乐列表的扫描范围内（音乐列表只扫 `/udisk/MUSIC`）。
