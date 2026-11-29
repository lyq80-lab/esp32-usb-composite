# voice —— 离线语音命令识别

用 ESP-SR 的 **MultiNet7 中文模型**做固定命令词识别，PTT（按住键）触发，不依赖网络。

## 组成

| 文件 | 作用 |
|---|---|
| `voice.c` | 录音 → AFE 降噪 → MultiNet 识别 → 命令回调 |
| `include/voice.h` | `voice_init()` / `voice_start_listen()` / `voice_stop_listen()` / 回调类型 |

模型放在 flash 的 **`model` 分区**（3MB），由 esp-sr 的 `srmodels_bin` 在构建时打包并随 `idf.py flash` 烧入。

## 配置

```
CONFIG_MODEL_IN_FLASH=y
CONFIG_USE_AFE=y
CONFIG_USE_MULTINET=y
CONFIG_SR_MN_CN_MULTINET7_QUANT=y     # 中文 mn7_cn
# CONFIG_USE_WAKENET is not set       # PTT 方案不需要唤醒词
```

`partitions.csv`：

```csv
factory,  app,  factory, 0x10000,  0x400000,   # 4MB
model,    data, spiffs,  0x410000, 0x300000,   # 3MB
storage,  data, fat,     0x710000, 0x80000,
```

## 命令词表（19 条，改 `voice.c` 里的 `s_entries` 即可增删）

| 说法 | 拼音 | 动作 |
|---|---|---|
| 低音量 / 中音量 / 高音量 | di yin liang / zhong yin liang / gao yin liang | 音量 = 8 / 18 / 33 |
| 音量加大 / 音量减小 | yin liang jia da / yin liang jian xiao | ±3（0~33 截断） |
| 打开U盘 / 关闭U盘 | da kai you pan / guan bi you pan | U 盘模式开/关 |
| 打开网卡 / 关闭网卡 | da kai wang ka / guan bi wang ka | 网卡模式开/关 |
| 播放 / 暂停 / 停止播放 | bo fang / zan ting / ting zhi bo fang | 播放控制 |
| 下一首 / 上一首 | xia yi shou / shang yi shou | 切换曲目 |
| 打开音乐 / 设置 / 录音 / 文件 | da kai yin yue … | 界面跳转 |
| 待机 | dai ji | 回待机并熄屏 |

> 拼音**不带声调**，音节之间空格隔开，与 `esp-sr/tool/multinet_pinyin.py` 输出一致。

## 工作流程

```
按住 BACK ≥1.2s
   ↓ ui_voice.c 显示遮罩，暂停播放
voice_start_listen()  → I2S/ES8388 切 16kHz，录音到 PSRAM（最多 5s）
   ↓ 松开
voice_stop_listen()   → 停止录音，恢复 44.1kHz
   ↓ 语音任务
AFE feed → fetch → MultiNet detect（约 200~400ms）
   ↓ 命中
voice_handler_t  → main/app_cmd.c 执行动作
   ↓
ui_voice_toast("低音量") → 1.2s 后遮罩关闭、恢复播放
```

## 资源占用

| 项 | 数值 |
|---|---|
| model 分区 | 2.56MB / 3MB |
| app 分区 | 2.87MB / 4MB（剩余 39%） |
| 录音缓冲 | 160KB（PSRAM） |
| AFE + MultiNet 运行时 | 约 1.2MB PSRAM + 80KB 内部 RAM |

## 已知限制

- 一次最多录 **5 秒**；
- 录音期间会暂停播放（ES8388 只有一个 I2S 口，16k 与 44.1k 不能共存）；
- 置信度阈值 `VOICE_DET_THRESH = 0.40`，环境吵时可调到 0.5~0.6；
- 没有唤醒词，必须按键触发。
