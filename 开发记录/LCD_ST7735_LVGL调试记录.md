# ST7735 + LVGL 显示问题调试记录

> 硬件：正点原子 DNESP32S3 开发板 + 1.8" 128×160 ST7735 SPI 模块
> （模块丝印：`1.8"128x160 RGB TFT LCD`，背面 `DRIVER IC: ST7735 / NOMEN_TEC V2.0`）
> 软件：ESP-IDF v5.3.5 + esp_lvgl_port 2.9.0 + LVGL 9.5.0 + waveshare/esp_lcd_st7735 1.0.1
>
> **最终结果：显示完全正常。**
> 本文记录从"反复重启"到"颜色正确"的完整排查过程，共定位出 **5 个相互叠加的问题**。

---

## 0. 结论速览

### 0.1 最终正确配置

| 配置项 | 值 | 位置 |
|---|---|---|
| `color_space` | **`ESP_LCD_COLOR_SPACE_RGB`** | `lcd_init.c` |
| `bits_per_pixel` | `16` | `lcd_init.c` |
| `spi_mode` | **`0`** | `lcd_init.c` |
| SPI 时钟 | `20 MHz` | `lcd_init.c` |
| `esp_lcd_panel_mirror` | **`(false, true)`**（MY） | `lcd_init.c` |
| `esp_lcd_panel_set_gap` | **`(2, 1)`** | `lcd_init.c` |
| `swap_bytes` | **`true`** | `lvgl_init.c` |
| DMA 缓冲区对齐 | **4 字节** | 手动绘制时 |
| Gamma | GMCTRP1/GMCTRN1 | 驱动初始化序列自带 |

### 0.2 五个叠加问题

| # | 问题 | 典型表现 | 修复 |
|---|---|---|---|
| 1 | SPI DMA 缓冲区未 4 字节对齐 | 颜色随机错乱、同数据不同颜色 | `__attribute__((aligned(4)))` |
| 2 | MADCTL 缺 MY 位 | 图像上下颠倒 | `mirror(false, true)` |
| 3 | 缺 gamma 曲线 | 纯色偏暗/偏褐 | GMCTRP1/GMCTRN1 |
| 4 | GRAM 偏移未校准 | 左边绿线、下边红线 | `set_gap(2, 1)` |
| 5 | **字节序与 BGR 位组合错误** | 红→蓝、绿→红（像 G/B 互换） | **`swap_bytes=true` + `color_space=RGB`** |

> **最主要、最隐蔽的是第 5 条。** 见 §3.5。

---

## 1. 问题现象（按出现顺序）

### 1.1 反复重启

烧录后串口不断重启：

```
rst:0xc (RTC_SW_CPU_RST),boot:0xb (SPI_FAST_FLASH_BOOT)
assert failed: lvgl_port_add_disp esp_lvgl_port_disp.c:120 (disp_cfg->io_handle != NULL)
```

### 1.2 颜色错乱

重启问题解决后，画面位置正常，但颜色映射完全不对：

- 整屏红色 `0xF800` → 显示白色
- 整屏白色 `0xFFFF` → 显示绿色
- 4 色带（红绿蓝白）→ 显示成其他颜色组合

### 1.3 彩边 / 边缘杂色

文字边缘有彩色、屏幕左边出现绿线、下边出现红线。

---

## 2. 排查过程

### 2.1 反复重启 —— `io_handle` 未传

**根因**：esp_lvgl_port 2.9.0 的 `lvgl_port_add_disp()` 要求 `disp_cfg->io_handle` 非空：

```c
assert(disp_cfg->io_handle != NULL);   // esp_lvgl_port_disp.c:120
```

而 `lcd_init()` 把 `io_handle` 当成了局部变量，函数返回后就丢了。

**修复**：保存 `io_handle` 并暴露 getter：

```c
static esp_lcd_panel_io_handle_t s_io_handle = NULL;
...
esp_lcd_new_panel_io_spi(..., &s_io_handle);

esp_lcd_panel_io_handle_t lcd_get_io_handle(void) { return s_io_handle; }
```

`lvgl_init.c` 中：

```c
lvgl_port_display_cfg_t disp_cfg = {
    .io_handle    = lcd_get_io_handle(),   // 必填
    .panel_handle = panel,
    ...
};
```

### 2.2 顺带修复的线程安全问题

`lvgl_test_ui()` 从 `app_main` 直接操作 LVGL，而 `taskLVGL` 正在后台渲染。LVGL 不是线程安全的，必须加锁：

```c
if (!lvgl_port_lock(0)) return;
... 操作 LVGL ...
lvgl_port_unlock();
```

### 2.3 颜色问题：先排除了大量软件配置

逐项测试、逐项排除：

| 项目 | 试过 | 结果 |
|---|---|---|
| 位深 | 16-bit / 18-bit | 都错 |
| SPI 时钟 | 40 / 20 / 1 MHz | 都错 |
| SPI 模式 | Mode 0 / Mode 3 | 都错 |
| 颜色顺序 | RGB / BGR | 都错 |
| `swap_bytes` | true / false | 单独调都错 |
| 数据尺寸 | 满屏 / 小块 | 都错 |
| 命令常量 | CASET/RAMWR/MADCTL/COLMOD | 全部正确 |
| COLMOD 重发 | 手动发 0x05 | 无效 |

**结论：这些单独调都无效，说明问题不是单一配置项。**

### 2.4 决定性方法：裸 SPI 测试

写了一段**完全绕过 esp_lcd 和 LVGL** 的测试（`lcd_bare_test.c`）：

- 直接用 `driver/spi_master.h` + `driver/gpio.h`
- 手动控制 DC/CS
- 手动发送 ST7735 初始化命令
- 直接写 GRAM

**裸测试的意义**：把问题范围从"LVGL + esp_lcd + 驱动 + 硬件"缩小到"SPI + ST7735 + 硬件"。

裸测试第一版仍然颜色错，但位置正确 —— 这排除了坐标/命令问题。

---

## 3. 五个根因详解

### 3.1 SPI DMA 缓冲区未 4 字节对齐

**现象**：同样的数据，有时对、有时错。例如"上半屏白色显示深绿、下半屏白色显示白"——**相同的 `0xFFFF`、相同的发送字节，却显示不同颜色**。

**根因**：ESP32-S3 的 SPI DMA 要求发送缓冲区 4 字节对齐。`static uint16_t line[128]` 只有 2 字节对齐，DMA 可能读错。

**修复**：

```c
static uint16_t line[LCD_W] __attribute__((aligned(4)));
```

**修复后**：颜色映射立刻变得稳定、可预测（从"随机错误"变成"规律错误"）。

> 这也是为什么之前所有颜色测试的结果都不一致——DMA 对齐问题掩盖了真正的字节序问题。

### 3.2 MADCTL 缺 MY 位

**现象**：`y=0` 绘制的内容出现在屏幕**底部**。

**根因**：`madctl = 0x08` 只设置了 BGR 位，没有 MY（Y 轴镜像）。

ST7735 的 MADCTL 位定义：

| 位 | 名称 | 含义 |
|---|---|---|
| D7 | MY | Row Address Order（Y 方向） |
| D6 | MX | Column Address Order（X 方向） |
| D5 | MV | Row/Column Exchange |
| D3 | RGB | RGB/BGR Order |

**修复**：`madctl = 0x80`（仅 MY）或 `0x88`（MY + BGR，但见 §3.5）。

在 esp_lcd 中对应：

```c
esp_lcd_panel_mirror(s_panel, false, true);   // MX=false, MY=true
```

### 3.3 缺 gamma 曲线

**现象**：纯红 `0xF800` 显示成暗褐色/橙红色。

**根因**：裸测试只发了最简的 5 条命令（SWRESET/SLPOUT/COLMOD/MADCTL/DISPON），没有设置 gamma。ST7735 的默认 gamma 会让纯色偏暗。

**修复**：

```c
static const uint8_t gamma_p[] = {
    0x02, 0x1c, 0x07, 0x12, 0x37, 0x32, 0x29, 0x2d,
    0x29, 0x25, 0x2B, 0x39, 0x00, 0x01, 0x03, 0x10,
};
static const uint8_t gamma_n[] = {
    0x03, 0x1d, 0x07, 0x06, 0x2E, 0x2C, 0x29, 0x2D,
    0x2E, 0x2E, 0x37, 0x3F, 0x00, 0x00, 0x02, 0x10,
};
lcd_cmd_data(0xE0, gamma_p, sizeof(gamma_p));   // GMCTRP1
lcd_cmd_data(0xE1, gamma_n, sizeof(gamma_n));   // GMCTRN1
```

> 完整驱动 `esp_lcd_st7735` 的初始化序列已经包含这两条，所以正式路径不需要额外添加。

### 3.4 GRAM 偏移未校准

**现象**：绘制区域正确，但屏幕**左边出现一条绿线、下边出现一条红线**。

**根因**：ST7735 的 GRAM 实际是 **132×162**，而 128×160 面板只占其中一块。如果不设置偏移，`(0,0)` 对应的不是可见区域的左上角。

**修复**：

```c
esp_lcd_panel_set_gap(s_panel, 2, 1);   // x=2, y=1
```

裸测试里对应在 `lcd_set_window()` 中给坐标加偏移：

```c
#define X_OFFSET  2
#define Y_OFFSET  1
x0 += X_OFFSET; x1 += X_OFFSET;
y0 += Y_OFFSET; y1 += Y_OFFSET;
```

### 3.5 ★ 字节序与 BGR 位组合错误（核心问题）

这是**最隐蔽**的一个，表现为"红蓝绿通道互换"，看起来像硬件问题。

#### 数据证据

裸测试发送 `uint16_t` 数组，内存小端。SPI 逐字节发送，ST7735 按 **MSB first** 接收 16-bit 值：

| 代码值 | 内存字节 | ST7735 实际收到 | RGB565 解释 | 屏幕显示 |
|---|---|---|---|---|
| 红 `0xF800` | `00 F8` | `0x00F8` | R=0, G=7, B=24 | **蓝** |
| 绿 `0x07E0` | `E0 07` | `0xE007` | R=28, G=0, B=7 | **红** |
| 蓝 `0x001F` | `1F 00` | `0x1F00` | R=3, G=56, B=0 | **绿** |
| 白 `0xFFFF` | `FF FF` | `0xFFFF` | 白 | **白** |

实测结果与计算**完全一致**（`madctl = 0x80` 时：蓝、红、绿、白）。

#### 为什么之前没发现

`swap_bytes` 和 `color_space` 是**耦合**的，单独调一个会互相抵消一部分错误，产生假象：

| 组合 | 结果 |
|---|---|
| 不交换 + BGR | 红 `0x00F8` 按 BGR 解释成橙红——**看起来"红色正确"**，实际是假象 |
| 不交换 + RGB | 红→蓝，问题终于暴露 |
| **交换 + RGB** | **完全正确** |

之前测试 `swap_bytes=true` 时 `color_space` 还是 BGR，两者组合后仍不对，于是误判为"swap_bytes 无效"。

#### 正确配置

```c
// lcd_init.c
.color_space = ESP_LCD_COLOR_SPACE_RGB,   // MADCTL BGR 位 = 0

// lvgl_init.c
.flags = {
    .buff_dma   = true,
    .swap_bytes = true,                    // 交换字节序
},
```

**两者必须同时设置**。

#### 原理

- LVGL/CPU 以 **小端** 存储 RGB565（低字节在前）
- ST7735 通过 SPI 接收时按 **大端** 解释（高字节在前）
- 所以必须交换字节，让 ST7735 收到正确的 16-bit 值
- 同时 MADCTL 的 BGR 位必须为 0（RGB 顺序），否则 R/B 会再次被交换

---

## 4. 最终代码要点

### 4.1 `components/LCD/lcd_init.c`

```c
#define LCD_PIN_SCLK   GPIO_NUM_12
#define LCD_PIN_MOSI   GPIO_NUM_11
#define LCD_PIN_CS     GPIO_NUM_21
#define LCD_PIN_DC     GPIO_NUM_40
#define LCD_PIXEL_CLK  (20 * 1000 * 1000)

esp_lcd_panel_dev_config_t panel_config = {
    .reset_gpio_num = -1,                     // RES 接开发板 RESET
    .color_space    = ESP_LCD_COLOR_SPACE_RGB,
    .bits_per_pixel = 16,
};

esp_lcd_panel_mirror(s_panel, false, true);   // MY
esp_lcd_panel_set_gap(s_panel, 2, 1);
```

### 4.2 `components/LCD/lvgl_init.c`

```c
lvgl_port_display_cfg_t disp_cfg = {
    .io_handle    = lcd_get_io_handle(),
    .panel_handle = panel,
    .buffer_size  = LCD_H_RES * 20,
    .double_buffer = true,
    .hres = LCD_H_RES,
    .vres = LCD_V_RES,
    .monochrome = false,
    .rotation = {
        .swap_xy  = false,
        .mirror_x = true,
        .mirror_y = true,
    },
    .flags = {
        .buff_dma   = true,
        .swap_bytes = true,
    }
};
```

### 4.3 线程安全

```c
void lvgl_test_ui(void)
{
    if (!lvgl_port_lock(0)) return;
    ... 操作 LVGL 对象 ...
    lvgl_port_unlock();
}
```

---

## 5. 经验教训

### 5.1 用"裸测试"隔离问题层

当整条链路（LVGL → esp_lcd → 面板驱动 → SPI → 硬件）都可能是问题源时，**写一个绕过上层的最小测试**是最高效的手段。

本次 `lcd_bare_test.c` 只用了：
- `spi_master` + `gpio`
- 5 条 ST7735 命令
- 直接写 GRAM

它把问题范围从 5 层缩小到 2 层，并提供了可计算的精确数据（哪个值变成哪个颜色），从而反推出字节序问题。

### 5.2 区分"随机错误"和"规律错误"

- **随机/不稳定** → 时序、对齐、信号完整性（如 DMA 未对齐）
- **稳定可复现的映射错误** → 配置、数据格式（如字节序）

先修随机错误（对齐），再分析规律错误（字节序），否则数据会被噪声污染。

### 5.3 耦合配置必须联合调试

`swap_bytes` 和 `color_space` 是两个独立的开关，但它们共同决定最终的通道映射。**单独测试其中一个会得到误导性结论。**

正确做法：列出所有组合（2×2=4 种），逐一测试并记录，而不是单独调一个。

### 5.4 不要轻易归因于硬件

这次现象一度非常像"模块坏了"（稳定的通道错乱、不同数据不同结果）。但最终全部是软件配置问题。在得出"硬件坏了"的结论前，先完成：

1. 裸 SPI 测试
2. 4 字节对齐
3. 最小初始化序列
4. 已知正确的参考驱动

### 5.5 记录每次实验的精确数据

本次关键突破来自这张表：

| 输入 | 实际显示 |
|---|---|
| 红 `0xF800` | 蓝 |
| 绿 `0x07E0` | 红 |
| 蓝 `0x001F` | 绿 |
| 白 `0xFFFF` | 白 |

有了精确数据，才能通过计算反推出"字节交换"这个结论。模糊描述（"颜色不对"）无助于定位。

---

## 6. 遗留 / 可选清理

调试过程中新增了以下诊断代码，确认稳定后可以删除：

| 文件/函数 | 用途 |
|---|---|
| `components/LCD/lcd_bare_test.c` / `.h` | 裸 SPI 测试 |
| `lcd_draw_color_bars_direct()` | 绕过 LVGL 的直接绘制 |
| `lvgl_init.c` 中的 `#define LCD_BARE_TEST_ENABLE` | 裸测试开关 |
| `lvgl_test_ui()` 中的 4 色条测试块 | 颜色验证 |

**建议保留 `lcd_bare_test.c`**：它是一份独立于 LVGL/esp_lcd 的最小参考实现，将来换屏或排查硬件时可以直接复用。
