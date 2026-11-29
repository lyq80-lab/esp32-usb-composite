# MP3 播放器开发与问题排查记录

> 记录从“MP3 解码内存不足”到“菜单 UI、中文显示、耳机/扬声器互斥、LCD 白屏”的完整过程。
> 平台：ESP32-S3（16MB Flash / 8MB Octal PSRAM），ESP-IDF v5.3.5
> 最终结果：中文菜单、歌名/进度显示、音量调节、耳机与扬声器两种输出均已验证正常。
>
> 第 1~10 节是最初的 MP3 解码内存问题；第 11~18 节是后续音频输出、菜单 UI、字库和 LCD 的实现与排查。

---

## 1. 结论速览

| 项目 | 内容 |
|---|---|
| 直接原因 | `MP3InitDecoder()` 与 PCM 缓冲 `malloc` 失败 |
| 根本原因 | 内部 RAM 被 WiFi / USB NCM / LVGL / HTTP 等占满，只剩 **12KB**，最大连续块 **7.6KB** |
| 关键矛盾 | Helix 解码器需要约 **24KB**，其中 **SubbandInfo 单块约 8.5KB**，超过最大连续块 |
| 深层原因 | 板子有 8MB PSRAM，但 `CONFIG_SPIRAM` 一直未启用，所有 `malloc` 都挤在内部 RAM |
| 修复 | 开启 Octal PSRAM @ 80MHz，并把大于 4KB 的 `malloc` 分流到 PSRAM |
| 验证结果 | PSRAM 8MB 加入堆；空闲堆 8.38MB；48kHz 立体声正常播放，扬声器与耳机均有声 |

---

## 2. 现场日志

第一次失败时的串口输出：

```text
I (4429) MP3: 准备播放: /udisk/SOVIET.MP3
I (4439) usb_storage: 挂载点已切换为: APP(/udisk)
I (4449) MP3: 解码前空闲堆: 12336 字节，最大连续块: 7680 字节
E (4459) MP3: 解码缓冲分配失败: dec=0x0 inbuf=0x600fe180 pcm=0x0，
              剩余堆 8236 字节，最大连续块 3968 字节
[MP3] 播放失败: ESP_ERR_NO_MEM
```

从日志可以直接读出三件事：

1. **文件已经打开、挂载点切换成功** —— 问题不在 FATFS，也不在路径。
2. `inbuf`（4KB）分配成功了，但 `dec`（解码器）和 `pcm` 都返回 `NULL`。
3. 内存本来就只有 **12,336 字节**，解码器分配失败后进一步降到 8,236 字节。

也就是说：**不是代码 bug，是系统真的没有内存了。**

---

## 3. 内存被谁占用了？

板子标称 512KB SRAM，但真正能作为堆使用的只有一部分。当前工程同时开启了：

| 模块 | 说明 |
|---|---|
| WiFi STA + lwIP | 协议栈、收发缓冲、WiFi 固件 |
| USB NCM 网卡 | TinyUSB Net + DHCP Server + NAPT |
| USB MSC U 盘 | TF 卡存储实例、FATFS、磨损均衡 |
| LVGL + ST7735 | 双缓冲绘图（160×20×2 ×2 ≈ 13KB） |
| HTTP 配网服务 | httpd 任务与缓冲 |
| 多个 FreeRTOS 任务 | LED、按键、UART、LVGL、USB 等任务栈 |

这些模块全部初始化完成后，内部堆只剩约 12KB，最大连续块只有 7.6KB。
**注意：碎片化之后，“总空闲”并不等于“能分配出连续块”。**

---

## 4. Helix 解码器到底要多少内存？

`AllocateBuffers()`（`libhelix-mp3/real/buffers.c`）并不是一次性分配一大块，
而是分 7 次 `malloc`：

| 缓冲区 | 计算方式 | 约大小 |
|---|---|---|
| `MP3DecInfo` | `mainBuf[1940]` + 若干指针/字段 | ≈ 2.0KB |
| `FrameHeader` / `SideInfo` / `ScaleFactorInfo` | 小型结构体 | < 1KB |
| `HuffmanInfo` | `int[2][576]` | ≈ 4.6KB |
| `DequantInfo` | `workBuf[198]` + `cbi[2]` | ≈ 1KB |
| `IMDCTInfo` | `int[2][18][32]` + `overBuf[2][288]` | ≈ 6.9KB |
| `SubbandInfo` | `int[2 × 1088]`（`17×2×32`） | **≈ 8.5KB** |
| **合计** | | **≈ 24KB** |

关键点：

- 总量约 24KB，而当时总空闲只有 12KB；
- 最大的单块 `SubbandInfo` 约 **8.5KB**，而最大连续块只有 **7.6KB**；
- 即使总空闲勉强够，**单块超过最大连续块也一定会失败**。

所以 `MP3InitDecoder()` 返回 `NULL`，随后 `pcm` 分配也失败。

---

## 5. 为什么 PSRAM 没有起作用？

开发板是 **ESP32-S3-WROOM-1-N16R8**：16MB Flash + **8MB Octal PSRAM**。
但项目 `sdkconfig` 中一直是：

```text
# CONFIG_SPIRAM is not set
```

也就是说，虽然芯片上有 8MB 外部内存，**ESP-IDF 根本没有初始化它，malloc 完全不会使用它**。

还有第二个容易忽略的点：
即使打开了 PSRAM，IDF 的默认策略是
`CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=16384`（16KB）：

> 小于 16KB 的 `malloc` **优先放内部 RAM**。

而 Helix 的每一块都小于 16KB（最大 8.5KB），所以按默认配置，
它们仍然会全部挤进已经只剩 12KB 的内部 RAM —— **照样失败**。

---

## 6. 修复方案

### 6.1 开启 PSRAM（sdkconfig）

```text
CONFIG_SPIRAM=y
CONFIG_SPIRAM_MODE_OCT=y              # N16R8 使用 Octal PSRAM
CONFIG_SPIRAM_TYPE_AUTO=y
CONFIG_SPIRAM_SPEED_80M=y
CONFIG_SPIRAM_USE_MALLOC=y            # 让 malloc 也能使用 PSRAM
CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=4096
CONFIG_SPIRAM_MALLOC_RESERVE_INTERNAL=32768
CONFIG_SPIRAM_BOOT_INIT=y
CONFIG_SPIRAM_MEMTEST=y
CONFIG_SPIRAM_IGNORE_NOTFOUND=y       # 万一没识别到 PSRAM，也能正常启动
```

各参数的作用：

- **`MODE_OCT` + `SPEED_80M`**：匹配 N16R8 的 8MB Octal PSRAM。
- **`USE_MALLOC`**：把 PSRAM 接入标准 `malloc()`，Helix 不需要改代码。
- **`ALWAYSINTERNAL=4096`**：大于 4KB 的分配优先走 PSRAM。
  - `SubbandInfo` 8.5KB → PSRAM
  - `IMDCTInfo` 6.9KB → PSRAM
  - `HuffmanInfo` 4.6KB → PSRAM
  - 小型结构体（<4KB）仍留在内部 RAM，访问更快
- **`RESERVE_INTERNAL=32768`**：预留 32KB 内部 RAM 给 DMA、任务栈等
  必须位于内部 RAM 的分配。
- **`IGNORE_NOTFOUND`**：防止 PSRAM 未识别时直接 panic。
  副作用是 WiFi/lwIP 会按“无 PSRAM”的默认值配置缓冲区（本工程可接受）。

同样的配置也写入了 `sdkconfig.defaults`，避免以后删除 `sdkconfig`
重新生成时丢失。

### 6.2 `mp3_player.c` 的配套调整

| 调整 | 原因 |
|---|---|
| 输入缓冲 `8KB → 4KB` | MP3 单帧最大约 1.5KB，4KB 足够；少占内部 RAM |
| 先分配解码器，再分配输入/PCM 缓冲 | 大块先分配，降低碎片导致失败的概率 |
| 增加空闲堆/最大连续块日志 | 以后再遇到内存问题可以直接定位 |

---

## 7. 修复后的验证

启动日志：

```text
I (944) esp_psram: SPI SRAM memory test OK
I (1028) esp_psram: Adding pool of 8192K of PSRAM memory to heap allocator
I (1080) esp_psram: Reserving pool of 32K of internal memory for DMA/internal allocations
```

播放日志：

```text
I (4980) usb_storage: 挂载点已切换为: APP(/udisk)
I (4990) MP3: 解码前空闲堆: 8388971 字节，最大连续块: 8257536 字节
I (5010) MP3: 采样率: 48000 Hz, 声道: 2
```

结果：

- 空闲堆从 **12KB → 8.38MB**
- 最大连续块从 **7.6KB → 8.25MB**
- 48kHz 立体声持续播放，20 秒内无解码错误
- **扬声器与耳机均正常出声**，整条链路验证通过

---

## 8. 顺带发现的另一个坑：中文长文件名

原文件位于：

```text
E:\MUSIC\【苏维埃进行曲】...（Av55203164,P1).mp3
```

但当前配置是：

```text
CONFIG_FATFS_LFN_NONE=y
```

ESP 侧的 FATFS **只支持 8.3 短文件名**。而这个文件自动生成的短名
`【苏维~1.MP3` 里还含有 GBK 字节，在 `CONFIG_FATFS_CODEPAGE_437`
下同样无法正确匹配。

因此测试时在卡上复制了一份纯 ASCII 短名文件：

```text
E:\SOVIET.MP3
```

原文件未做任何修改。

如果以后要直接播放中文长文件名，需要：

1. 开启 `CONFIG_FATFS_LFN_HEAP`（或 `STACK`）；
2. 配置合适的中文 codepage（如 GBK/936）或使用 UTF-8 相关选项；
3. 同时注意 UART 命令行长限制（`UART_LINE_MAX = 64`），
   过长的路径需要扩容或改用其它选歌方式。

---

## 9. 涉及文件

| 文件 | 修改内容 |
|---|---|
| `sdkconfig` | 开启 PSRAM 与 malloc 分流阈值 |
| `sdkconfig.defaults` | 固化 PSRAM 配置，防止重新生成时丢失 |
| `components/MP3/mp3_player.c` | 输入缓冲 4KB、分配顺序、内存诊断日志、单声道转立体声、EOF 处理 |
| `components/uart_cmd/uart_cmd.c` | `MP3PLAY` / `MP3STOP` / `MP3STATUS` 命令 |
| `components/uart_cmd/CMakeLists.txt` | 增加 `MP3` 依赖 |
| `main/main.c` | 启动 `uart_cmd_task` |

---

## 10. 经验总结

1. **ESP32-S3 同时跑 WiFi + USB + LVGL 时，内部 RAM 非常紧张**，
   12KB 空闲是常见状态，不要假设“还有几百 KB”。
2. **音频/编解码器这类几十 KB 的工作缓冲应优先放 PSRAM**；
   DMA 缓冲和任务栈仍应留在内部 RAM。
3. **“总空闲够”不等于“能分配成功”**，要同时看最大连续块。
4. 开启 PSRAM 后还要调 `SPIRAM_MALLOC_ALWAYSINTERNAL`，
   否则小于 16KB 的分配仍会占用内部 RAM。
5. 排查内存问题最有效的手段：在分配点打印
   `heap_caps_get_free_size()` 与 `heap_caps_get_largest_free_block()`，
   再对照各组件的单块需求。

---

# 第二阶段：音频输出、菜单 UI 与 LCD

## 11. 音频输出链路终版（耳机 / 扬声器互斥）

### 11.1 硬件连接

| 信号 | 引脚 / 器件 | 说明 |
|---|---|---|
| ES8388 OUT1 | LOUT1/ROUT1 | 耳机输出 |
| ES8388 OUT2 | LOUT2/ROUT2 | MD8002A 功放输入 |
| SPK_EN | XL9555 P0.2 | 低电平使能功放 |
| I2S | MCLK=3, BCLK=46, WS=9, DOUT=10, DIN=14 | 与官方 `30_music` 例程一致 |

### 11.2 最终配置

| 设置 | ES8388 `output_cfg` | reg04 | SPK_EN | 结果 |
|---|---|---|---|---|
| 耳机 | `(1, 0)` | `0x30` | 高（关） | 耳机响，喇叭静音 |
| 扬声器 | `(0, 1)` | `0x0C` | 低（开） | 喇叭响，耳机静音 |

代码：

```c
static void apply_output_config(void)
{
    if (s_output == MP3_OUTPUT_SPEAKER) {
        es8388_output_cfg(0, 1);   /* OUT2 -> 功放 */
    } else {
        es8388_output_cfg(1, 0);   /* OUT1 -> 耳机 */
    }
}

static void apply_output_mode(void)
{
    xl9555_spk_enable(s_output == MP3_OUTPUT_SPEAKER);
}
```

切换输出时先软复位 ES8388：

```c
if (old != out) {
    es8388_reinit();          /* 清除可能残留的保护状态 */
}
apply_output_config();
es8388_hpvol_set(s_volume);
es8388_spkvol_set(s_volume);
apply_output_mode();
```

输出方式和音量保存在 NVS：

```text
namespace = "mp3"
key "out" = 0（耳机）/ 1（扬声器）
key "vol" = 0~33
```

### 11.3 验证日志

切换时可通过串口确认：

```text
SPK_EN: on=0, P0=0xFF (bit2=1)      # 耳机模式，功放关
MP3: 输出切换为: 耳机，reg04=0x30

SPK_EN: on=1, P0=0xFB (bit2=0)      # 扬声器模式，功放开
MP3: 输出切换为: 扬声器，reg04=0x0C
```

最终经用户实测：**耳机模式和扬声器模式都能正常出声**。

---

## 12. ES8388 保护状态与冷启动（本次最关键的坑）

### 12.1 现象

调试互斥输出时出现过：

1. 把 ES8388 输出改成 `(1, 1)`（OUT1+OUT2）后，**两个输出都完全没声**；
2. 再切回 `(1, 0)` 或 `(0, 1)`，仍然没声；
3. 烧录、按复位、`EN` 拉低都无法恢复；
4. **只有把 USB 完全拔掉再插回（真正断电）才恢复。**

### 12.2 原因

- ES8388 由板子的 3.3V 独立供电；
- 烧录/复位只复位 ESP32（拉低 EN），**不会给 ES8388 断电**；
- 同时使能 OUT1+OUT2，或 OUT2 在异常状态下工作，会让 ES8388 进入保护/锁存状态；
- 这个状态在 EN 复位后仍然保留，所以后续无论写什么输出配置都没声；
- 冷启动（VBUS 断电）才会让 ES8388 真正复位。

### 12.3 处理

- 最终方案不再使用 `(1, 1)`，改为 **OUT1 与 OUT2 互斥**；
- 切换输出时调用 `es8388_reinit()` 做软复位；
- 增加串口命令 `AUDIORESET`，不拔 USB 也能重新初始化 ES8388；
- 如果已经进入保护状态，**断电 5 秒**是最可靠的恢复方式。

> 这也解释了为什么“代码看起来没改错，但怎么都没声”——问题不在解码，
> 而在 ES8388 一直停留在上一次异常配置留下的保护状态。

---

## 13. 菜单 UI

### 13.1 组件归属

UI 已合并进 LCD 组件（它本质属于显示层）：

```text
components/LCD/
├── lcd_init.c              # ST7735 底层 + LVGL 移植层
├── ui.c                    # 菜单/播放器/LRC 歌词/加载动画
├── include/ui.h
├── font/lv_font_cjk_16.c   # GB2312 一级常用字 + ASCII
└── CMakeLists.txt          # ui.c / 字体 / MP3 / key_button / usb_storage 依赖
```

原来的 `components/ui/` 已删除。

### 13.2 界面结构

```text
主菜单
  音乐
  设置

音乐列表（/udisk/MUSIC，最多 32 首）
  → 播放器

播放器
  歌名
  总长: mm:ss
  当前: mm:ss
  KEY3=上一首  KEY1=下一首  KEY0=返回

设置
  耳机 *
  扬声器
  音量: N
  → 音量页：KEY3 增大 / KEY1 减小 / KEY0 返回
```

- 底部按键提示已按需求隐藏；
- 当前时间每秒刷新；
- 总时长按文件大小和首帧码率估算；
- 播放任务优先级 8，避免被 LVGL/USB/WiFi 抢占导致 I2S 断流；
- LVGL 任务优先级从 4 提升到 6；
- UI 定时器 50ms 消费按键队列，所有 LVGL 操作都在锁内完成。

### 13.3 按键

| 按键 | XL9555 | 菜单 | 播放器 | 音量页 |
|---|---|---|---|---|
| KEY3 | P1.4 | 上 | 上一首 | 增大 |
| KEY1 | P1.6 | 下 | 下一首 | 减小 |
| KEY2 | P1.5 | 确认 | — | — |
| KEY0 | P1.7 | 返回 | 返回列表 | 返回设置 |

按键采用“连续两次采样一致 + 100ms 事件间隔”消抖，避免一次按下触发多次。

### 13.4 挂载点

- 进入音乐页：切换到 `MOUNT_APP`，`/udisk/MUSIC` 可读，电脑 E: 盘消失；
- 离开音乐页：切回 `MOUNT_USB`，E: 盘恢复；
- 播放器使用 `mp3_player_play_file_mounted()`，播放结束不抢先切回 USB；
- UART `MP3PLAY` 在音乐界面占用 TF 卡时会被拒绝。

### 13.5 LRC 歌词

- 文件约定：`xxx.mp3` 同目录下的 `xxx.lrc` / `xxx.LRC`；
- 编码：UTF-8（可带 BOM）；
- 解析模块：`components/MP3/lrc.c` / `include/lrc.h`；
- 支持 `[mm:ss]`、`[mm:ss.xx]`、`[mm:ss.xxx]`、一行多个时间戳、`[offset:xxx]`；
- 进入播放器时同步读取，全部放入 PSRAM（最多 512 行 × 128 字节），读取后立即 `fclose`；
- 同步：`ui_timer_cb` 每 50ms 用 `mp3_player_get_position_ms()` 推进歌词索引；
- 布局：有 LRC 时第 1~3 行显示上一句/当前句（蓝底高亮）/下一句，第 4 行显示时间；没有 LRC 时自动回到歌名/总长/当前时间布局；
- 没有配套 LRC 时 `lrc_load_for_mp3()` 返回 `ESP_ERR_NOT_FOUND`，UI 直接忽略。

---

## 14. 中文字体（GB2312 常用字）

### 14.1 内置 CJK 字体不够用

最初启用的是 LVGL 自带的：

```text
CONFIG_LV_FONT_SOURCE_HAN_SANS_SC_16_CJK=y
```

但实测“乐”“设”不显示。检查字体的 `unicode_list` 后发现它只有
**1187 个字形**，是裁剪过的子集，不是完整常用字库，因此不能直接用于中文菜单和歌词。

### 14.2 最终方案：GB2312 一级常用字

从 `simhei.ttf` 生成 **GB2312 一级常用字 3755 个 + ASCII + 常用中文标点**：

```text
输出：components/LCD/font/lv_font_cjk_16.c
符号：lv_font_cjk_16
格式：bitmap_format = 0（必须 --no-compress）
```

生成方式：用 Python 枚举 GB2312 一级字（`0xB0A1..0xD7F9`），
再加上菜单用字和中文标点，然后调用：

```bash
npx --yes lv_font_conv@1.5.2 \
  --font C:/Windows/Fonts/simhei.ttf --size 16 --bpp 4 \
  --format lvgl --lv-include lvgl.h --no-compress \
  --range 0x20-0x7E \
  --symbols "<3755个GB2312一级字 + 菜单用字 + 标点>" \
  -o components/LCD/font/lv_font_cjk_16.c
```

结果：

```text
固件约 2.07MB
3MB factory 分区剩余 31%
```

### 14.3 压缩位图坑（之前所有文字都不显示）

第一次生成子集字体后**所有文字**都看不到，原因不是缺字，而是：

```text
lv_font_conv 默认生成压缩位图：bitmap_format = 1
sdkconfig 中 CONFIG_LV_USE_FONT_COMPRESSED is not set
```

LVGL 无法解码压缩位图，整份字体都渲染不出来。

修复：生成时加 `--no-compress`，并确认生成文件里是：

```text
.bitmap_format = 0,
```

注意：GB2312 一级字覆盖常用菜单和歌词；如果歌词出现一级字以外的生僻字，
仍会显示方框，需要扩展字符集（GB2312 二级字或 GBK 常用字）后重新生成。

---

## 15. FATFS 长文件名 + UTF-8

为了直接播放中文歌名，FATFS 配置改为：

```text
CONFIG_FATFS_LFN_HEAP=y
CONFIG_FATFS_MAX_LFN=255
CONFIG_FATFS_CODEPAGE_936=y
CONFIG_FATFS_API_ENCODING_UTF_8=y
```

效果：

- `opendir/readdir` 返回 UTF-8 长文件名；
- `fopen("/udisk/MUSIC/中文名.mp3")` 可以直接打开；
- 播放时使用 `readdir` 返回的 `d_name`，不要自己拼长名。

UI 中歌曲列表显示真实文件名，超长时用 `...` 截断。

---

## 16. LCD 白屏与 POWERON 复位

### 16.1 XL9555 的 LCD 控制脚

正点原子 DNESP32S3 上：

| XL9555 | 功能 |
|---|---|
| P1.0 | LCD_BL 背光 |
| P1.1 | CT_RST |
| P1.2 | SLCD_RST |
| P1.3 | SLCD_PWR |
| P1.4~P1.7 | KEY3~KEY0 |

P1.0~P1.3 必须配置为**输出并保持高电平**：

```c
XL9555_write(0x03, out1 | 0x0F);   /* 输出锁存先置高 */
XL9555_write(0x07, 0xF0);          /* 低4位输出，高4位输入 */
```

早期代码把整个 P1 口写成 `0xFF`（全输入），会让 LCD 背光/复位/电源变成高阻，
显示几秒后电平漂移，出现白屏。

### 16.2 POWERON 复位

白屏日志多次出现：

```text
rst:0x1 (POWERON),boot:0xb (SPI_FAST_FLASH_BOOT)
```

`POWERON` 表示 EN/供电被拉低，是整板复位，不是：

- LVGL 优先级太低；
- 软件崩溃 / 看门狗；
- 内部 Brownout（那会是 `rst:0xb`）。

LVGL 优先级从 4 提到 6 只能改善重绘响应，**不能阻止这种复位**。
根本方向是供电：

1. 使用带电源的 USB HUB 或 5V/2A 电源；
2. 使用短而粗的 USB 线；
3. 检查 USB 座、喇叭功放供电；
4. 需要恢复 ES8388 时，彻底断电 5 秒。

### 16.3 面板单独白屏（UI 仍在运行）

后来出现了一种不同的现象：

- 屏幕白屏；
- 但按键仍有效，可以播放、切歌、调音量；
- 串口没有 `rst:`，ESP32 没有复位。

这说明是 **ST7735 面板被单独复位/掉电**，不是整板复位。处理方式：

- XL9555 看门狗每秒检查 P1 配置/输出寄存器；
- 状态丢失时重新配置 P1.0~P1.3，并置位 `s_lcd_reinit_request`；
- UI 定时器读取请求后重新初始化 LCD 并重绘。

### 16.4 恢复后左右镜像

`lcd_init.c` 中 `lvgl_init()` 的显示配置是：

```c
.rotation = {
    .swap_xy  = false,
    .mirror_x = true,
    .mirror_y = true,
},
```

`lvgl_port_add_disp()` 会据此调用：

```c
esp_lcd_panel_mirror(panel, true, true);
```

但早期 `lcd_reinit()` 写的是 `(false, true)`，所以白屏恢复后画面左右翻转。
修复：

```c
esp_lcd_panel_swap_xy(s_panel, false);
esp_lcd_panel_mirror(s_panel, true, true);
esp_lcd_panel_set_gap(s_panel, 2, 1);
esp_lcd_panel_disp_on_off(s_panel, true);
```

### 16.5 加载动画与“白屏闪一下”

- 进入/退出音乐前先显示 LVGL spinner：
  - `正在加载`
  - `正在返回`
  - `正在停止`
- 调用 `lv_refr_now()` 强制先渲染一帧，再执行耗时的挂载/目录扫描；
- **不要在每次挂载切换后都调用 `lcd_reinit()`**：
  ST7735 的完整初始化会复位控制器并清空 GRAM，本身就会产生一次白屏；
- 现在只有 XL9555 真正丢状态时才重新初始化 LCD；
- 如果面板确实被复位且一直白屏：
  - 串口发送 `LCDRESET` 恢复；
  - 或彻底断电重启；
  - 频繁发生时可考虑开机固定 `MOUNT_APP`、正常使用期间不切换挂载点，
    代价是电脑上的 U 盘需要单独的“U 盘模式”。

---

## 17. 诊断命令

### 17.1 TONE（已移除）

测试用 1kHz 正弦波、`TONE` 命令及其任务已在最终代码清理中删除。
音频链路自检改为直接播放实际歌曲。

### 17.2 AUDIORESET

```text
AUDIORESET
```

- 对 ES8388 执行一次完整的软复位和初始化；
- 重新应用当前输出模式、音量和功放状态；
- 用于从保护状态恢复，避免每次都拔 USB。

### 17.3 寄存器读回

初始化时会打印：

```text
ES8388 reg02=0x0A          # DAC 开、ADC 关
ES8388 reg04(OUT)=0x30     # 耳机模式：OUT1
ES8388 reg27=0xB8          # DAC 混音
ES8388 reg2A=0xB8
ES8388 reg2E(HP_L)=...     # 耳机音量
ES8388 reg30(SPK_L)=...    # 喇叭音量
SPK_EN: on=0/1, P0=0xXX    # 功放实际输出状态
```

这些读回值可以快速判断是 I2C 写失败、输出通道没开，还是功放没使能。

### 17.4 LCDRESET

```text
LCDRESET
```

- 重新初始化 ST7735，并让 LVGL 重绘当前界面；
- 用于面板单独复位后的恢复；
- 相关日志：
  - `XL9555 state lost: ...`
  - `UI: XL9555 状态丢失，重新初始化 LCD`
  - `LCD: LCD re-initialized`

---

## 18. 最终文件与验证

### 18.1 主要文件

| 文件 | 内容 |
|---|---|
| `components/LCD/lcd_init.c` | ST7735 底层 + LVGL 9 移植层（`lcd_init` / `lvgl_init` / `lcd_reinit`） |
| `components/LCD/ui.c` | 菜单状态机、音乐列表、播放器（LRC 歌词）、音量页、加载动画 |
| `components/LCD/include/ui.h` | UI 对外接口 |
| `components/LCD/font/lv_font_cjk_16.c` | GB2312 一级常用字（3755）+ ASCII，不压缩 |
| `components/LCD/CMakeLists.txt` | UI/字体/MP3/key_button/usb_storage 依赖 |
| `components/MP3/mp3_player.c` | 解码、进度/时长、音量、输出模式、NVS、功放控制 |
| `components/MP3/include/mp3_player.h` | 播放器 API |
| `components/MP3/lrc.c` / `include/lrc.h` | LRC 解析、按时间查找 |
| `components/MP3/es8388.c/.h` | 音频编解码器、`es8388_reinit()` |
| `components/key_button/button.c/.h` | 四键扫描、`ui_key_queue`、`xl9555_spk_enable()`、XL9555 看门狗 |
| `components/uart_cmd/uart_cmd.c` | `MP3PLAY/MP3STOP/MP3STATUS/AUDIORESET/LCDRESET` |
| `main/main.c` | 创建按键队列、启动 UI 与任务 |
| `partitions.csv` | factory 分区扩到 3MB |
| `sdkconfig` / `sdkconfig.defaults` | PSRAM、FATFS LFN/UTF-8、字体/分区配置 |

### 18.2 最终验证

- 中文主菜单“音乐 / 设置”正常显示（GB2312 字体覆盖“乐/设”）；
- `/udisk/MUSIC` 中的中文长文件名可列出并播放；
- 播放器显示歌名、总时长、当前进度，上一首/下一首可用；
- LRC 解析与歌词界面已实现，测试 LRC 已放到卡上（与 MP3 同名）；
- 设置中音量可在 0~33 调节；
- **耳机模式与扬声器模式均已实测出声**；
- 扬声器模式对供电更敏感，建议使用带电源的 USB HUB 或 5V/2A 电源；
- 固件约 **2.07MB**，3MB factory 分区剩余 31%。

### 18.3 经验总结

1. **音频代码没问题但完全无声时，先看 ES8388 是否处于保护状态**；
   EN 复位不会给编解码器断电，必要时必须冷启动。
2. **不要随意同时使能 OUT1/OUT2**；按板子的实际走线做互斥。
3. **字库要覆盖实际文本**：LVGL 自带的 `lv_font_source_han_sans_sc_16_cjk` 只有 1187 字，
   缺“乐/设”等常用字；最终使用 GB2312 一级字 3755 + ASCII 生成字体。
   生成时未开 `LV_USE_FONT_COMPRESSED` 必须加 `--no-compress`。
4. **I2S 播放任务优先级要足够高**，否则 LVGL/USB/WiFi 抢占会导致 DMA 断流成无声。
5. **白屏先看复位原因**：`POWERON` 是供电/EN 问题，不是 UI 或 LVGL 问题。
6. **面板恢复要同步 LVGL 的旋转配置**：LVGL 会执行
   `esp_lcd_panel_mirror(panel, true, true)`，`lcd_reinit()` 必须使用相同值，
   否则恢复后左右镜像。
7. **不要每次挂载切换后都重初始化 LCD**：ST7735 完整初始化会清空 GRAM，
   本身就是一次白屏；只在 XL9555 真正丢状态时恢复。
