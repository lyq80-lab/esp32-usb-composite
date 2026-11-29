# ESP32-S3 多功能 USB 复合设备

基于 **ESP32-S3** 的多功能桌面终端：一块 1.8 寸屏 + 四个按键 + 麦克风 + 喇叭，
既是 **USB 复合设备**（U 盘 / 虚拟串口 / 免驱网卡），也是一台能放歌、能录音、
能离线语音控制、能接入 OneNET 云端的小设备。

> 硬件：正点原子 DNESP32S3（ESP32-S3，16 MB Flash / 8 MB Octal PSRAM）
> 框架：ESP-IDF **v5.3.5** + LVGL **9.5** + esp-sr **1.9.5**

---

## 功能一览

| 模块 | 说明 |
|---|---|
| **USB 复合设备** | 一次枚举出三个接口：**MSC**（TF 卡变 U 盘）、**CDC**（虚拟串口）、**NCM**（免驱网卡，带 NAT） |
| **图形界面** | ST7735 160×128 + LVGL 9.5，全中文：待机页 / 主菜单 / 设置 / 音乐 / 录音 / 文件浏览器 |
| **待机页** | 5 张卡片：温度、湿度、WiFi 信号、U 盘状态、网卡状态，超时自动回待机并息屏 |
| **MP3 播放** | ES8388 + I2S，Helix 解码，支持 TF 卡曲库、进度/曲目显示、音量 0~33、喇叭/耳机切换 |
| **录音** | 44.1 kHz WAV 录制，结束后自动用 shine 编码成 MP3，存到 `/udisk/RECORDER` |
| **离线语音** | esp-sr MultiNet7 中文模型，**19 条命令词**，长按 BACK 1.2 秒说话即可（不联网） |
| **OneNET 云端** | MQTT over TLS：上报设备状态/播放进度，云端下发播放控制 |
| **网页控制台** | Vue3 + Element Plus 中控台，多设备切换，见 [`web/README.md`](web/README.md) |
| **文件浏览器** | 浏览 TF 卡目录，音频文件确认后直接播放 |
| **串口命令** | LED / MP3 / LCD 调试命令，见下文 |
| **呼吸灯** | IO0 PWM 呼吸效果，速度可调 |

---

## 硬件连接

| 外设 | 引脚 / 说明 |
|---|---|
| LCD ST7735 | SPI：CS=IO21、SCK=IO12、SDA=IO11、DC=IO40；RST/PWR 经 XL9555（IO1_2 / IO1_3） |
| ES8388 Codec | I2C0（SDA=IO41、SCL=IO42）；I2S：MCLK=IO3、BCLK=IO46、WS=IO9、DOUT=IO10、DIN=IO14 |
| TF 卡 | SDSPI：CS=IO2、SCK=IO12、MOSI=IO11、MISO=IO13 |
| 按键 ×4 | XL9555 IO 扩展：KEY0=IO1_7（返回/语音）、KEY1=IO1_6（下）、KEY2=IO1_5（确认）、KEY3=IO1_4（上） |
| LED | IO0（PWM 呼吸灯） |
| 麦克风 / 喇叭 | 板载 MIC 接 ES8388 差分输入；喇叭经 MD8002A 功放（XL9555 控制使能） |

---

## 快速开始

### 1. 环境

- [ESP-IDF v5.3.5](https://docs.espressif.com/projects/esp-idf/en/v5.3.5/)（`idf.py` 可用）
- 依赖由 IDF Component Manager 自动拉取（见 `main/idf_component.yml`），
  其中 **esp-sr 1.9.5** 会下载 MultiNet7 中文模型，构建时打包进 `model` 分区。

### 2. 配置本机凭据（只用本地功能可跳过）

OneNET 的真实凭据不入库，第一次使用先复制模板再填写：

```powershell
Copy-Item components/onenet_mqtt/include/onenet_secret.example.h `
          components/onenet_mqtt/include/onenet_secret.h
# 然后编辑 onenet_secret.h，填入产品ID / 设备名 / 设备 token
```

`onenet_secret.h` 已在 `.gitignore` 中，不会上传。

### 3. 编译与烧录

```powershell
idf.py set-target esp32s3     # 首次
idf.py build
idf.py -p COM3 -b 460800 flash
idf.py -p COM3 monitor        # 可选，看日志
```

> 首次编译会下载 esp-sr 模型，耗时较长；`sdkconfig.defaults` 里已配好
> USB 复合设备、NCM、PSRAM、FATFS 中文长文件名、分区表等关键选项。

### 4. WiFi 配网

上电后若没有保存的 WiFi：

1. 设备进入 AP 配网模式，连接热点 **`ESP_xxxx`**（开放网络）；
2. 浏览器打开 **http://192.168.4.1**（SoftAP）或 **http://192.168.7.1**（USB 网卡模式）；
3. 选择 SSID、输入密码，保存后自动重启连接。

凭据保存在 NVS，之后上电自动连接。

---

## 使用说明

### 按键

| 操作 | 效果 |
|---|---|
| KEY3 / KEY1 | 上移 / 下移 |
| KEY2 | 确认 |
| KEY0 短按 | 返回上一级 |
| **KEY0 长按 ≥1.2 秒** | **语音命令**：出现倾听遮罩 → 说话 → 松手识别 |

### 语音命令词（19 条）

| 类别 | 说法 |
|---|---|
| 音量 | 低音量 / 中音量 / 高音量 / 音量加大 / 音量减小 |
| 模式 | 打开U盘 / 关闭U盘 / 打开网卡 / 关闭网卡 |
| 播放 | 播放 / 暂停 / 停止播放 / 下一首 / 上一首 |
| 界面 | 打开音乐 / 打开设置 / 打开录音 / 打开文件 |
| 系统 | 待机 |

识别过程显示「正在倾听…」→「识别中…」→ 具体指令；失败显示「未识别，请再说一次」。

### 串口命令（115200）

```
LED: START / STOP / FAST / SLOW / STATUS
MP3: MP3PLAY /udisk/xxx.mp3
     MP3STOP / MP3STATUS / AUDIORESET
LCD: LCDRESET          # 白屏后重新初始化面板
```

### 网页控制台

见 [`web/README.md`](web/README.md)。简要流程：

```powershell
cd web
npm install
npm run build
cd ..
node web/server.js     # 浏览器打开 http://127.0.0.1:8080
```

---

## 目录结构

```
.
├── main/                    入口：初始化顺序、任务创建、内存快照
│   ├── main.c
│   └── app_cmd.c            语音/网页命令 → 设备动作
├── components/
│   ├── LCD/                 ST7735 + LVGL；ui/ 下按界面分模块
│   │   ├── ui/ui.c          状态机 + 按键分发
│   │   ├── ui/ui_standby.c  待机页（5 卡片）
│   │   ├── ui/ui_menu.c     主菜单
│   │   ├── ui/ui_settings.c 设置页
│   │   ├── ui/ui_music.c    音乐页
│   │   ├── ui/ui_record.c   录音页
│   │   ├── ui/ui_file.c     文件浏览器
│   │   ├── ui/ui_voice.c    语音倾听遮罩
│   │   └── font/            中文 16px 字库 + 图标
│   ├── MP3/                 ES8388 + I2S + MP3 播放
│   ├── recoder/             WAV 录音 + shine MP3 编码
│   ├── voice/               esp-sr MultiNet7 离线命令词
│   ├── usb_core/            TinyUSB 复合设备（MSC + CDC + NCM）
│   ├── usb_storage/         TF 卡挂载与"主人"切换（电脑 / 应用）
│   ├── net_bridge/          WiFi 管理 + 配网页 + NCM NAT 转发
│   ├── onenet_mqtt/         OneNET MQTT 上报与云端播放控制
│   ├── key_button/          XL9555 按键扫描（含 PTT 长按）
│   ├── uart_cmd/            串口命令
│   ├── led_breath/          呼吸灯
│   ├── app_settings/        设置项持久化（NVS）
│   └── temp_humi/           DHT11（当前未启用）
├── web/                     网页控制台（Vue3 + Node 代理）
├── tools/                   图标/设计图生成脚本、单文件编译检查
├── 开发记录/                各模块的开发与排错记录、设计图
├── partitions.csv           分区表
├── sdkconfig.defaults       关键配置项
└── dependencies.lock        依赖版本锁定
```

## 分区表（16 MB Flash）

| 分区 | 偏移 | 大小 | 用途 |
|---|---|---|---|
| `nvs` | 0x9000 | 24 KB | WiFi 凭据、设置项 |
| `phy_init` | 0xF000 | 4 KB | RF 校准 |
| `factory` | 0x10000 | **4 MB** | 应用（含 esp-sr 代码与字库） |
| `model` | 0x410000 | **3 MB** | MultiNet7 中文模型 |
| `storage` | 0x710000 | 512 KB | TF 卡不可用时的后备存储 |

---

## 文档

| 文档 | 内容 |
|---|---|
| [`开发记录/00-开发总记录.md`](开发记录/00-开发总记录.md) | 总览与阶段记录 |
| [`开发记录/USB_MSC开发记录.md`](开发记录/USB_MSC开发记录.md) | U 盘功能 |
| [`开发记录/USB_NCM网卡实现方案.md`](开发记录/USB_NCM网卡实现方案.md) | USB 网卡 + NAT |
| [`开发记录/USB_NCM编译错误与修复日志.md`](开发记录/USB_NCM编译错误与修复日志.md) | 编译踩坑记录 |
| [`开发记录/USB_NCM函数调用关系与流程图.md`](开发记录/USB_NCM函数调用关系与流程图.md) | 调用链与流程图 |
| [`开发记录/MP3播放器开发与问题排查记录.md`](开发记录/MP3播放器开发与问题排查记录.md) | 音频与 I2S |
| [`开发记录/LCD_ST7735_LVGL调试记录.md`](开发记录/LCD_ST7735_LVGL调试记录.md) | 屏幕与 UI |
| [`开发记录/MQTT-OneNET接入方案.md`](开发记录/MQTT-OneNET接入方案.md) | 云端接入 |
| [`开发记录/配置模式说明.txt`](开发记录/配置模式说明.txt) | 各文件/组件职责 |
| [`开发记录/图片/说明.md`](开发记录/图片/说明.md) | 设计图与流程图索引 |
| [`components/LCD/README.md`](components/LCD/README.md) | UI 模块划分与字体说明 |
| [`components/voice/README.md`](components/voice/README.md) | 语音识别实现 |
| [`web/README.md`](web/README.md) | 网页控制台 |

---

## 已知限制

- **温湿度**：DHT11 硬件待排查（官方例程也读不到），`temp_humi` 组件暂未启用，
  待机页显示 `--`；
- **语音识别**：命令词表与判定阈值仍在实测调优，安静环境下效果最好；
- **TF 卡"主人"**：同一时间只能被电脑（U 盘）或设备（播放/录音）一方占用，
  切换时界面会显示"加载中"；
- **内部 RAM 紧张**：WiFi + USB + LVGL + esp-sr 同时开启后仅剩约 30 KB，
  新增功能前先看 `main.c` 启动时打印的内存快照日志。

---

## License

个人毕业设计项目，仅供学习参考。第三方组件（LVGL、esp-sr、Helix、shine 等）遵循各自许可证。
