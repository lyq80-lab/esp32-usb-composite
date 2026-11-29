# LCD 组件

负责 ST7735 SPI 屏幕、LVGL 移植和播放器菜单界面。

## 文件职责

| 文件 | 作用 |
|---|---|
| `lcd_init.c` | SPI2/ST7735 底层 + LVGL 移植层（`lcd_init()`、`lvgl_init()`、`lcd_reinit()`、`LCDRESET` 恢复） |
| `include/lcd.h` | 分辨率、面板 API、LVGL 初始化/重绘 |
| `include/ui.h` | 对外接口 `ui_init()` / `ui_in_music_screen()` + 全部图标声明 |

### ui/ 子目录（按界面拆分）

| 文件 | 作用 | 行数 |
|---|---|---|
| `ui/ui.c` | 骨架：状态枚举、`g_ui_screen`、按键分发、50ms 定时器、`ui_init` | ~166 |
| `ui/ui_common.c` | 标题、5 行文本列表、加载动画、`ui_set_row` 等公共小工具 | ~174 |
| `ui/ui_standby.c` | 待机页 5 张卡片 + 上滑退场动画 | ~341 |
| `ui/ui_menu.c` | 功能选择（主菜单滚轮 + 出错回退） | ~173 |
| `ui/ui_settings.c` | 设置页 + 音量 | ~175 |
| `ui/ui_music.c` | 曲库扫描 / 歌曲列表 / 播放器 / 歌词 / 播放任务 | ~603 |
| `ui/ui_record.c` | 录音子菜单 / 录音中 / 文件列表 / 播放删除 | ~777 |
| `ui/ui_file.c` | 文件浏览器：浏览 TF 卡目录、按类型显示图标、点播音频 | ~430 |

模块之间只通过 `ui/ui_internal.h` 交互：

- `g_ui_screen` / `g_root_sel` / `g_settings_sel` 三个全局状态；
- 公共控件函数（`ui_set_row`、`ui_show_rows`、`ui_show_loading`…）；
- 各模块的 `ui_xxx_build()` / `ui_xxx_key()` / `ui_xxx_tick()` 入口。

`ui.c` 的 `ui_timer_cb` 每 50ms 依次调用 `ui_standby_tick()`、`ui_menu_tick()`、
`ui_music_tick()`、`ui_record_tick()`，各模块自己判断当前界面要不要刷新。

## 依赖关系

```text
LCD
 ├── lvgl / esp_lvgl_port / esp_lcd / esp_lcd_st7735 / driver
 ├── MP3          播放器、音量、耳机/扬声器、LRC 解析
 ├── key_button   按键队列、XL9555 功放/背光/LCD 控制
 ├── usb_storage  /udisk 挂载点切换
 ├── app_settings U盘模式 / 网卡模式 / 息屏时间（NVS）
 └── net_bridge   设置里开关 USB 网卡
```

> DHT11 传感器暂不可用，待机页不放温湿度（`main.c` 里的采集任务仍保持注释状态）。

## 界面状态机

```text
STANDBY（开机默认：信号 + USB/网卡状态，任意键进入）
 └── ROOT
      ├── 音乐 -> MUSIC -> PLAYER
      ├── 设置 -> SETTINGS -> VOLUME
      └── 录音 -> RECODER_MENU -> RECODER / RECORD_LIST -> RECORD_ACTION
```

- `STANDBY`：外边框 + 5 张圆角卡片
  - 温度卡 / 湿度卡（左上、右上）：图标 + 数值，单位在卡片右上角
  - 信号卡（中间整行）：信号格图标 + dBm
  - USB 卡 / 网卡卡（底部两张）：图标 + 名称 + **开=绿 / 关=红**
  - 数值统一按 **绿 / 黄 / 红** 三档着色（信号沿用 MQTT/web 的阈值：
    ≥-60 绿、-75~-61 黄、<-75 红）
  - 没有标题和操作提示；背景不透明，滑出时不会透出下面那页
- 任意键从 `STANDBY` 进入 `ROOT` 时，待机页**上滑退场**（320ms，`lv_anim`，ease-out）
- `ROOT` 里按「返回」直接回 `STANDBY`（不用干等超时）
- 无操作达到「息屏时间」先回这里，再一个周期后关背光

### 想调待机页的字号 / 图标大小

`ui.c` 顶部有一组宏：

```c
#define SB_ICO_ZOOM_TEMP   256      // 温度计
#define SB_ICO_ZOOM_HUMI   256      // 水滴
#define SB_ICO_ZOOM_SIG    256      // 信号格
#define SB_ICO_ZOOM_USB    256      // U 盘
#define SB_ICO_ZOOM_WIFI   256      // WiFi

#define SB_FONT_VALUE   (&lv_font_montserrat_20)   // 大数字
#define SB_FONT_UNIT    (&lv_font_cn_16)           // 符号 ℃ % dBm USB
#define SB_FONT_CN      (&lv_font_cn_12)           // 中文 网卡 开 关
```

图标源图是 **24×24** 位图，缩放值 = 倍数 × 256：
`128→12px / 192→18px / 256→24px（原尺寸）/ 320→30px / 384→36px`。

可用的字体：`lv_font_montserrat_14/20/28/32`、`lv_font_cjk_16`、`lv_font_cn_16`。

> ⚠ 不要直接改 `font/ui_icons.c` 里的 `.w / .h / .stride` —— 那只是元数据，
> LVGL 会按你写的尺寸去读后面那个字节数组，尺寸对不上就会读到越界数据（图标消失/花屏）。
> 要换分辨率请改 `tools/gen_icons.py` 的 `SZ` 后重新生成。

改完大小后如果位置偏了，再调 `ui_build_layout()` 里「待机页：5 张卡片」那段的
`ui_sb_icon()` / `ui_sb_label()` 坐标（卡片坐标在 `cards[5]` 表里）。
- `MUSIC`：扫描 `/udisk/MUSIC`，切换到 `MOUNT_APP`
- `PLAYER`：
  - 有 LRC：第 1~3 行显示歌词（上一句/当前句/下一句），第 4 行显示时间；
  - 无 LRC：显示歌名、总时长、当前时间（歌词功能自动忽略）
- `VOLUME`：KEY3/KEY1 调节音量，KEY0 返回
- `SETTINGS`：输出 / 音量 / USB模式 / 网卡模式 / 息屏（10→30→60→关）
- 离开音乐或录音模块时按 `usb_mode` 决定是否把 TF 卡交还电脑

## 息屏与待机

| 时间 | 动作 |
|---|---|
| 息屏时间到（默认 10s）且在功能页 | 回到 `STANDBY`，屏幕保持点亮 |
| 再过一个周期仍在 `STANDBY` | 关背光（`P1.0` 拉低） |
| 息屏期间按任意键 | 只唤醒背光，不触发导航；再按才进菜单 |

息屏时间可选 **5 / 10 / 30 秒 / 1 分钟**，存 NVS（`app_settings`）。

## 按键

| 按键 | XL9555 | 功能 |
|---|---|---|
| KEY3 | P1.4 | 上 / 上一首 / 音量+ |
| KEY1 | P1.6 | 下 / 下一首 / 音量- |
| KEY2 | P1.5 | 确认 |
| KEY0 | P1.7 | 返回 |

按键在 `button_task` 中消抖后写入 `ui_key_queue`，`ui_timer_cb`（LVGL 任务）
每 50ms 消费一次。所有 LVGL 操作都在 LVGL 锁内完成。


## 文件浏览器

主菜单第 4 项「文件」进入，浏览 TF 卡（/udisk）下的全部目录与文件。

| 项 | 说明 |
|---|---|
| 标题行 | 当前路径，如 /udisk/music |
| 每行 | 16px 类型图标 + 文件名（**含后缀**）+ 大小 |
| 类型图标 | 文件夹 / 音频(mp3 wav flac aac m4a) / 文本(txt log md c h cpp json csv) / 图片(jpg png bmp gif) / 其他 |
| 上限 | 单目录最多 64 项，目录优先、同类按名字升序 |
| 隐藏文件 | 跳过 .、.. 和以 . 开头的 |

| 按键 | 行为 |
|---|---|
| KEY3 / KEY1 | 上 / 下移动（自动翻页） |
| KEY2 | 目录→进入；音频→后台播放，界面停在浏览器；其它→标题显示「文件名 (大小)」 |
| KEY0 | 上一级；已在 /udisk 则退出浏览器并把卡按「U 盘模式」归还 |

细节：

- 进入时把 TF 卡切到 MOUNT_APP，退出时调 ui_give_card_back()；
- 空目录会显示一行「（空目录）」，卡没挂上也是同样的提示；
- 音频点播走 ui_music_play_path()：若正在放别的歌会先 stop，再由
  ui_music_tick() 启动新文件（避免播放任务重入）；
- 文本/图片的内容预览留到 v2。


## 语音按键（PTT）与倾听遮罩

utton.c 把 **KEY0（返回）** 做成双功能，按下去多久决定走哪条路：

| 操作 | 结果 |
|---|---|
| 短按 KEY0（< 1.2s） | 发 UI_KEY_BACK，还是原来的返回 |
| 长按 KEY0（≥ 1.2s） | 发 BTN_PTT_DOWN（UI 侧无事件），松开发 BTN_PTT_UP |

两条事件走两个独立队列（ui_key_get_queue() / ui_key_get_ptt_queue()），
UI 不需要知道 PTT 的存在。以后换按钮或加唤醒按钮，只改 utton.c 的映射。

长按期间 ui_voice.c 显示全屏遮罩：

- 半透明黑底（g_opa 180）；
- 三层青色同心圆，直径 36→84 循环扩散、边框渐隐，相邻相差 300ms；
- 文字「正在倾听…」，松开后变「识别中…」；
- 松开 1.2 秒后自动关闭（阶段 2 还没有识别结果）；
- 按住超过 10 秒兜底自动关闭，防止按键卡死挡屏。

遮罩显示期间：菜单按键被屏蔽、息屏计时清零，不会在遮罩后面乱翻页或熄屏。

## 中文字体

`font/lv_font_cjk_16.c` 由 `lv_font_conv` 从 SimHei 生成：

- **GB2312 一级常用字 3755 个** + ASCII + 常用中文标点；
- 覆盖“音乐、设置、耳机、扬声器”等菜单用字和常见歌词；
- 生成时必须加 `--no-compress`（当前 LVGL 未开启
  `CONFIG_LV_USE_FONT_COMPRESSED`，压缩位图会导致所有文字不显示）；
- 字体会让 app 变大，`partitions.csv` 的 factory 分区已扩到 **3MB**。

### 另外两套小资源

| 文件 | 内容 |
|---|---|
| `font/ui_icons.c` | 待机页 7 个 24×24 ARGB8888 图标（温度计 / 水滴 / 信号格×3 色 / U盘 / WiFi），共约 16KB；由 `tools/gen_icons.py` 生成 |
| `font/ui_file_icons.c` | 文件浏览器 5 个 16×16 类型图标（文件夹 / 音频 / 文本 / 图片 / 其他），共约 5KB；由 `tools/gen_file_icons.py` 生成 |
| `font/lv_font_cn_12.c` | 12px 中文小字库：ASCII + 「网卡开关」，约 28KB（待机页的中文） |
| `font/lv_font_cn_16.c` | 16px 符号字库：ASCII + `℃`，约 38KB（待机页的单位） |

### 两套小字库 `lv_font_cn_12` / `lv_font_cn_16`

待机页卡片只有 71px 宽：符号（℃，%，dBm，USB）用 16px 才清楚，
中文（网卡，开，关）必须用 12px 才放得下。LVGL 一个字库只有一个字号，
所以拆成两份，运行时按需选：

```c
#define SB_FONT_UNIT  (&lv_font_cn_16)   // 符号 16px
#define SB_FONT_CN    (&lv_font_cn_12)   // 中文 12px
```

重新生成：

```bash
# 12px 中文小字（网卡/开/关）
npx --yes lv_font_conv@1.5.3 \
  --font C:/Windows/Fonts/simhei.ttf --size 12 --bpp 4 \
  --format lvgl --lv-include lvgl.h --no-compress \
  --range 0x20-0x7F --symbols "网卡开关" \
  -o components/LCD/font/lv_font_cn_12.c --force

# 16px 符号（℃ 等）
npx --yes lv_font_conv@1.5.3 \
  --font C:/Windows/Fonts/simhei.ttf --size 16 --bpp 4 \
  --format lvgl --lv-include lvgl.h --no-compress \
  --range 0x20-0x7F --symbols "℃" \
  -o components/LCD/font/lv_font_cn_16.c --force
```

| 参数 | 说明 |
|---|---|
| `--size` | 字号。中文用 12（≈28KB），符号用 16（≈38KB） |
| `--range 0x20-0x7F` | 全部可见 ASCII（数字、字母、`%`、`.`） |
| `--symbols "..."` | 额外需要的汉字/符号，往里加即可（如 `网卡开关温度湿度`） |
| `--no-compress` | **必须加**：当前 LVGL 没开字体压缩，压缩位图会导致文字不显示 |
| `--force` | 覆盖已存在的输出文件 |

字体变量名跟着**文件名**走（`lv_font_cn_16.c` → `lv_font_cn_16`）。

> ⚠ 改字号时建议连文件名一起改，例如 `--size 14 -o .../lv_font_cn_14.c`，
> 然后改三处引用：`ui/ui_internal.h` 的 `LV_FONT_DECLARE(lv_font_cn_14)`、
> `ui/ui_standby.c` 的 `SB_FONT_CN`（或 `SB_FONT_UNIT`）、
> `components/LCD/CMakeLists.txt` 的 SRCS。

**为什么不和 `lv_font_cjk_16.c` 合并**

1. `lv_font_conv` 一次只能出一种 `--size`，16px 和 12px 必然是两份独立的位图数据；
2. 字符集差太多：16px 那份是 GB2312 一级 3755 字（约 1.2MB），12px 只有十几个字（28KB），
   合并等于把 1.2MB 的字体再复制一遍，白占 flash；
3. LVGL 没有"一个字库多字号"的概念——运行时换不同的 `lv_font_t*` 就行，现在就是这么做的。

生成方式：用 Python 枚举 GB2312 一级字（`0xB0A1..0xD7F9`），
加上菜单/标点字符后调用：

```bash
npx --yes lv_font_conv@1.5.2 \
  --font C:/Windows/Fonts/simhei.ttf --size 16 --bpp 4 \
  --format lvgl --lv-include lvgl.h --no-compress \
  --range 0x20-0x7E \
  --symbols "<3755个GB2312一级字 + 菜单用字 + 标点>" \
  -o components/LCD/font/lv_font_cjk_16.c
```

> 不要使用 `lv_font_source_han_sans_sc_16_cjk`：它是裁剪过的 1187 字子集，
> 缺少“乐、设”等常用字，会出现方框。

## LRC 歌词

- 解析代码在 `components/MP3/lrc.c`；
- 文件约定：`xxx.mp3` 同目录下的 `xxx.lrc` / `xxx.LRC`；
- 编码：UTF-8（可带 BOM）；
- 支持 `[mm:ss.xx]`、一行多个时间戳、`[offset:xxx]`；
- 没有配套 LRC 时不显示歌词，只显示歌曲信息；
- 歌词通过 `mp3_player_get_position_ms()` 与播放进度同步；
- LRC 全部加载到 PSRAM，加载后立即关闭文件，不跨播放持有 `FILE*`。

## 硬件注意

- LCD 的 RESET/背光/电源由 XL9555 P1.0~P1.3 控制，
  必须配置为输出并保持高电平（`key_button/button.c`）。
- 屏幕 SPI：SCLK=GPIO4、MOSI=GPIO5、CS=GPIO21、DC=GPIO40，20MHz。
- 白屏如果伴随 `rst:0x1 (POWERON)`，优先检查供电/EN，而不是 LVGL 优先级。
