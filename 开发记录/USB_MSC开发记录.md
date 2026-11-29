# USB MSC（虚拟 U 盘）开发记录

- 芯片：ESP32-S3（16MB Flash / 8MB PSRAM）
- ESP-IDF：v5.3.5
- 关键组件：`espressif/esp_tinyusb` 2.2.1 + `espressif/tinyusb` 0.21.0~2
- 相关源码：`components/usb_storage/usb_storage.c`

> **关于文档沿革**：本文原题《USB Composite（MSC U盘 + CDC 虚拟串口）调试记录与
> SD 卡迁移指南》。项目后来**固定为「U盘(MSC) + USB网卡(NCM)」**，CDC 虚拟串口已
> 完全移除（端点预算不够，见《USB_NCM编译错误与修复日志.md》§8）。
>
> 因此文中第一部分关于 **CDC 的历史记录保留原样**（那是当时的真实踩坑，有参考价值），
> 但组件名已从 `usb_composite` 改为 **`usb_storage`**，阅读时请对照当前目录结构。

---

## 第一部分：本次构建失败的三个问题

这三个问题是**依次暴露**的：修好前一个才会看到下一个。它们的共同点是——**代码没问题，全是配置问题**。

### 问题 1：链接失败，MSC 符号未定义

**现象**

```
undefined reference to `tinyusb_msc_new_storage_spiflash'
```

编译能过（`usb_composite.c.obj` 已生成），但**不生成 `.elf`**。

**原因**

`sdkconfig` 里 `CONFIG_TINYUSB_MSC_ENABLED` 没有打开：

```
# CONFIG_TINYUSB_MSC_ENABLED is not set
```

而 esp_tinyusb 的 `CMakeLists.txt` 是**条件编译**：

```cmake
if(CONFIG_TINYUSB_MSC_ENABLED)
    list(APPEND srcs "tinyusb_msc.c" "storage_spiflash.c")
endif()
```

**关键理解**：`tinyusb_msc.h` 里的函数**声明**是无条件存在的，所以 `#include` 和调用都能编译通过；但函数**实现**根本没被编进 `libespressif__esp_tinyusb.a`，于是链接阶段才炸。这是一个典型的"头文件有、库里没有"的链接错误。

**验证方法**：看构建产物里有没有 MSC 的目标文件。

```bash
ls build/esp-idf/espressif__esp_tinyusb/CMakeFiles/__idf_espressif__esp_tinyusb.dir/
# 缺 tinyusb_msc.c.obj / storage_spiflash.c.obj 就是这个原因
```

**修复**

```
CONFIG_TINYUSB_MSC_ENABLED=y
```

> 注意：esp_tinyusb **2.x** 把 MSC 从默认开启改成了**默认关闭**的独立开关。网上大量 1.x 时代的教程没有这一步，照抄会直接卡在这里。

---

### 问题 2：运行时找不到 FATFS 分区

**现象**

```
E (341) usb_composite: Failed to find FATFS partition. Check the partition table.
ESP_ERROR_CHECK failed: esp_err_t 0x105 (ESP_ERR_NOT_FOUND)
expression: storage_init_spiflash(&wl_handle)
```

**原因**

启动日志里的分区表是这样的：

```
## Label     Usage         Type ST Offset   Length
0 nvs       WiFi data     01 02 00009000 00006000
1 phy_init  RF data       01 01 0000f000 00001000
2 factory   factory app   00 00 00010000 00100000     ← 只有 1MB
End of partition table
```

**根本没有 `storage`（fat 类型）分区**——项目里的 `partitions.csv` 被完全忽略了。

`partitions.csv` 本身是对的：

```csv
# Name,   Type, SubType, Offset,  Size, Flags
nvs,      data, nvs,     0x9000,  0x6000,
phy_init, data, phy,     0xf000,  0x1000,
factory,  app,  factory, 0x10000, 0x200000,
storage,  data, fat,     0x210000, 0x1E0000,     ← 代码要找的就是它
```

问题出在**选择器没指过去**：

| 配置项 | 错误值 | 含义 |
|---|---|---|
| `CONFIG_PARTITION_TABLE_CUSTOM` | `not set` | 没用自定义表 |
| `CONFIG_PARTITION_TABLE_SINGLE_APP` | `y` | 用的是默认单 app 表 |
| `CONFIG_PARTITION_TABLE_FILENAME` | `partitions_singleapp.csv` | 实际烧的是这个 |

注意 `CONFIG_PARTITION_TABLE_CUSTOM_FILENAME` 其实**已经是** `"partitions.csv"` 了——这很容易造成误解，以为配置好了。但只要 `CONFIG_PARTITION_TABLE_CUSTOM` 没选上，这个文件名就是个摆设。

**附带的第二个坑：Flash 容量配小了**

```
CONFIG_ESPTOOLPY_FLASHSIZE="2MB"
```

芯片实际是 16MB（启动日志 `Detected size(16384k)`）。而自定义分区表最大到 `0x210000 + 0x1E0000 = 0x3F0000`（≈3.94MB），**2MB 根本装不下**，即使选对了表也会失败。

**修复**

```
CONFIG_PARTITION_TABLE_CUSTOM=y
CONFIG_PARTITION_TABLE_FILENAME="partitions.csv"
CONFIG_ESPTOOLPY_FLASHSIZE_16MB=y
CONFIG_ESPTOOLPY_FLASHSIZE="16MB"
```

改完后启动日志应该能看到：

```
I (xx) boot:  3 storage          fat data     01 02 00210000 001e0000
```

---

### 问题 3：MSC 缓冲区小于磨损均衡扇区

**现象**（修好前两个之后才会遇到）

```
E (xxx) tinyusb_msc: TinyUSB buffer size (512) must be at least the size of
Wear Levelling sector size (4096), please reconfigure the project.
ESP_ERROR_CHECK failed: esp_err_t 0x106 (ESP_ERR_NOT_SUPPORTED)
```

**原因**

`tinyusb_msc.c` 里的硬性断言：

```c
ESP_RETURN_ON_FALSE(CONFIG_TINYUSB_MSC_BUFSIZE >= CONFIG_WL_SECTOR_SIZE,
                    ESP_ERR_NOT_SUPPORTED, ...);
```

你的配置：`TINYUSB_MSC_BUFSIZE=512`，`WL_SECTOR_SIZE=4096` → `512 >= 4096` 不成立。

**关键理解**：这两个数字来自不同的 Kconfig 菜单，平时看不出关联，只有跑起来才报错。IDF 默认 `WL_SECTOR_SIZE=4096`（为了减少擦写次数），而 esp_tinyusb 在 S3 上 MSC FIFO 默认只有 512。

**修复**

```
CONFIG_TINYUSB_MSC_BUFSIZE=4096
```

（S3 上取值范围是 64~8192，4096 合法；且必须能被 `MSC_STORAGE_MEM_ALIGN` 整除。）

---

### 为什么这个问题会"反复"出现

项目里原本**没有 `sdkconfig.defaults`**。

`idf.py` 的配置优先级是：`sdkconfig.defaults` → `sdkconfig`。当 `sdkconfig` 被删除（`fullclean`、换 target、删 build 目录、重新克隆）时，所有值会回落到 Kconfig 的默认值——而上述三个开关的默认值**全是错的**，于是同一个错误反复出现。

**根治办法**：新建 `sdkconfig.defaults`，把关键配置固化进去。

当前项目的 `sdkconfig.defaults`：

```ini
# USB Composite (MSC U盘 + CDC 虚拟串口) 需要同时开启 MSC 和 CDC
CONFIG_TINYUSB_MSC_ENABLED=y
CONFIG_TINYUSB_CDC_ENABLED=y
# MSC FIFO 必须 >= wear_levelling 扇区大小(4096)
CONFIG_TINYUSB_MSC_BUFSIZE=4096

# 使用自定义分区表（含 storage fat 分区），芯片实际为 16MB Flash
CONFIG_PARTITION_TABLE_CUSTOM=y
CONFIG_PARTITION_TABLE_CUSTOM_FILENAME="partitions.csv"
CONFIG_ESPTOOLPY_FLASHSIZE_16MB=y
CONFIG_ESPTOOLPY_FLASHSIZE="16MB"
```

> 改 `sdkconfig` 后**直接点构建即可**，CMake 会自动重新配置并读取新值，不需要 `fullclean`。

---

### 配置速查表

| 配置项 | 默认/错误值 | 正确值 | 不配的后果 |
|---|---|---|---|
| `CONFIG_TINYUSB_MSC_ENABLED` | `n` | `y` | 链接失败，MSC 符号未定义 |
| `CONFIG_TINYUSB_CDC_ENABLED` | `n` | `y` | 编译报错（头文件里 `#error`） |
| `CONFIG_TINYUSB_MSC_BUFSIZE` | `512` | `4096` | 运行时 `ESP_ERR_NOT_SUPPORTED` |
| `CONFIG_PARTITION_TABLE_CUSTOM` | `n` | `y` | 找不到 FATFS 分区 |
| `CONFIG_PARTITION_TABLE_FILENAME` | `partitions_singleapp.csv` | `partitions.csv` | 同上 |
| `CONFIG_ESPTOOLPY_FLASHSIZE` | `2MB` | `16MB` | 自定义分区表放不下 |

---

## 第二部分：改成 SD 卡（microSD via SDMMC）

ESP32-S3 支持 SDMMC 主机，esp_tinyusb 已经内置了 SD 卡介质支持（`storage_sdmmc.c`），**不需要自己写 USB 大容量存储协议**。

### 一、引脚规划（重要，先做这步）

ESP32-S3 的 **SDMMC 引脚走 GPIO matrix，没有固定 IOMUX**，可以自由选脚。

IDF 给的默认值（`SDMMC_SLOT_CONFIG_DEFAULT()`，见 `sdmmc_default_configs.h`）：

| 信号 | 默认 GPIO | 4-bit 模式必需 |
|---|---|---|
| CLK | 14 | ✅ |
| CMD | 15 | ✅ |
| D0 | 2 | ✅ |
| D1 | 4 | 仅 4-bit |
| D2 | 12 | 仅 4-bit |
| D3 | 13 | 仅 4-bit |

**本项目已占用的 GPIO**：

| 用途 | GPIO |
|---|---|
| LED（led_breath） | 1 |
| I2C SCL（button） | 42 |
| I2C SDA（button） | 41 |
| UART0 控制台 | 43 / 44 |
| USB OTG D- / D+ | 19 / 20 |

**结论：默认的 SDMMC 引脚与现有外设无冲突，可直接用。**

> ⚠️ USB 的 GPIO19/20 是**绝对不能动**的。如果你以后要自定义 SD 引脚，务必避开 19/20，否则 USB 功能直接失效。

### 二、硬件注意

1. **供电**：SD 卡瞬态电流可达 100mA 以上。3.3V 电源要加去耦电容（建议 100nF + 10µF 就近放置），否则卡初始化时容易 brownout 复位。
2. **上拉电阻**：SD 规范要求 CMD 和 DAT 线上拉。IDF 可用内部上拉（`SDMMC_SLOT_FLAG_INTERNAL_PULLUP`），但**外部 10kΩ 上拉更稳**，尤其是飞线连接时。
3. **走线**：CLK 尽量短，避免与高频信号并行走线。
4. **卡座**：建议选带**卡检测（CD）**脚的卡座，方便实现热插拔检测。

### 三、代码修改

#### 1. 修改 `components/usb_composite/CMakeLists.txt`

加上 `esp_driver_sdmmc`（`tinyusb_msc.h` 里 `#include "driver/sdmmc_host.h"` 需要它）：

```cmake
idf_component_register(
    SRCS
       "usb_composite.c"
    INCLUDE_DIRS
        "include"
    PRIV_REQUIRES
        fatfs wear_levelling esp_partition esp_tinyusb esp_driver_sdmmc
)
```

> 顺便建议删掉 `REQUIRES driver led_breath`：`driver` 在 IDF 5.3 已是兼容保留组件，`led_breath` 在本文件里根本没用到。

#### 2. 新增 SD 卡初始化函数

把 `usb_composite.c` 里的 `storage_init_spiflash()` 替换/补充为：

```c
#include "driver/sdmmc_host.h"
#include "sdmmc_cmd.h"

/**
 * @brief 初始化 SD 卡（SDMMC 4-bit 模式）
 * @return sdmmc_card_t 句柄，失败返回 NULL
 */
static sdmmc_card_t *storage_init_sdmmc(void)
{
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();          // S3 默认 slot 1，20MHz
    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();

    slot.width = 4;                                     // 4-bit 总线，速度更快
    slot.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;      // 内部上拉；有外部上拉可去掉

    // 如需自定义引脚（避开 USB 19/20）：
    // slot.clk = GPIO_NUM_x;  slot.cmd = GPIO_NUM_x;
    // slot.d0  = GPIO_NUM_x;  slot.d1  = GPIO_NUM_x;
    // slot.d2  = GPIO_NUM_x;  slot.d3  = GPIO_NUM_x;

    ESP_ERROR_CHECK(sdmmc_host_init());
    ESP_ERROR_CHECK(sdmmc_host_init_slot(host.slot, &slot));

    sdmmc_card_t *card = malloc(sizeof(sdmmc_card_t));
    if (card == NULL) {
        ESP_LOGE(TAG, "Failed to allocate card structure");
        return NULL;
    }
    esp_err_t ret = sdmmc_card_init(&host, card);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "sdmmc_card_init failed: %s", esp_err_to_name(ret));
        free(card);
        return NULL;
    }
    sdmmc_card_print_info(stdout, card);
    return card;
}
```

#### 3. 替换存储创建部分

原代码：

```c
    static wl_handle_t wl_handle = WL_INVALID_HANDLE;
    ESP_ERROR_CHECK(storage_init_spiflash(&wl_handle));

    tinyusb_msc_storage_handle_t storage_hdl = NULL;
    const tinyusb_msc_storage_config_t storage_cfg = {
        .mount_point = TINYUSB_MSC_STORAGE_MOUNT_APP,
        .medium.wl_handle = wl_handle,
        .fat_fs = { .base_path = BASE_PATH },
    };
    ESP_ERROR_CHECK(tinyusb_msc_new_storage_spiflash(&storage_cfg, &storage_hdl));
```

改为：

```c
    sdmmc_card_t *card = storage_init_sdmmc();
    if (card == NULL) {
        ESP_LOGE(TAG, "SD card init failed");
        return;
    }

    tinyusb_msc_storage_handle_t storage_hdl = NULL;
    const tinyusb_msc_storage_config_t storage_cfg = {
        .mount_point   = TINYUSB_MSC_STORAGE_MOUNT_APP,
        .medium.card   = card,                    // ← 换成 card
        .fat_fs = {
            .base_path    = BASE_PATH,            // 仍为 "/usb"
            .do_not_format = true,                // ← 关键！见下方警告
        },
    };
    ESP_ERROR_CHECK(tinyusb_msc_new_storage_sdmmc(&storage_cfg, &storage_hdl));
```

改动就三处：`medium.wl_handle` → `medium.card`、`new_storage_spiflash` → `new_storage_sdmmc`、加 `do_not_format = true`。

#### 4. Kconfig 调整（可选）

如果**只用 SD 卡，不再用内部 Flash**，可以放宽：

```ini
# SD 卡扇区通常是 512，此检查只对 spiflash 路径生效
CONFIG_TINYUSB_MSC_BUFSIZE=4096
```

`MSC_BUFSIZE >= WL_SECTOR_SIZE` 这个断言只在 `tinyusb_msc_new_storage_spiflash()` 里（`tinyusb_msc.c:821`），SD 路径没有。所以：

- **纯 SD 卡**：512 也能跑
- **Flash + SD 双 LUN**：必须保持 4096

保持 4096 最省心，性能也更好。

### 四、注意事项（重点）

#### ⚠️ 1. `do_not_format` 默认是 false —— 会**格式化你的 SD 卡**

这是最容易造成数据损失的一点。

esp_tinyusb 挂载时若发现介质上没有可用 FAT 文件系统，会**自动执行格式化**（`tinyusb_msc.c:511-524`）：

```c
ret = vfs_fat_mount(drv, fs, true);
if (ret == ESP_ERR_NOT_FOUND) {
    if (storage->fat_fs.do_not_format) { ... }   // 只有这里才会保护
    ESP_LOGW(TAG, "Mount failed, trying to format the drive");
    ...vfs_fat_format...
}
```

默认 `do_not_format = false`，意味着：**插入一张 exFAT/NTFS/空白的卡，会被直接格式化成 FAT 并清空**。

- 对内部 SPI Flash 分区无所谓（本来就是专用分区）
- 对 SD 卡**非常危险**（用户的照片、文件都在里面）

**务必设置 `.fat_fs.do_not_format = true`。**

设了之后的行为是：挂载失败 → 触发 `TINYUSB_MSC_EVENT_FORMAT_REQUIRED` 事件 → LUN 仍然映射为裸设备 → 电脑端仍可识别并要求格式化。既不丢数据，又保留了恢复能力。

#### ⚠️ 2. ESP32 和电脑**不能同时**访问文件系统

FAT 文件系统不支持多主机并发访问。规则是：

- 存储"挂到 APP"（`TINYUSB_MSC_STORAGE_MOUNT_APP`）→ ESP32 可以读写，电脑端看不到内容
- 存储"挂到 USB"（`TINYUSB_MSC_STORAGE_MOUNT_USB`）→ 电脑可以读写，ESP32 的 `fopen("/usb/...")` 会失败

esp_tinyusb 会在 USB 连接/断开时**自动切换**挂载点（除非设置了 `auto_mount_off`）。所以：

- 你在 `file_operations()` 里对 `/usb/...` 的读写，必须在**电脑没有挂载该盘**的时候做
- 初始化时先挂 APP、写完演示文件、再让 USB 接管，这个顺序是合理的

如果需要在 USB 已连接时由 ESP32 抢回控制权，用：

```c
tinyusb_msc_set_storage_mount_point(storage_hdl, TINYUSB_MSC_STORAGE_MOUNT_APP);
// ...操作文件...
tinyusb_msc_set_storage_mount_point(storage_hdl, TINYUSB_MSC_STORAGE_MOUNT_USB);
```

#### ⚠️ 3. 热插拔风险

**绝对不要在 USB 传输过程中拔出 SD 卡**，会导致：
- ESP32 侧崩溃（对已消失的卡发命令）
- 文件系统损坏

正确做法：
- 让用户先在电脑上"安全弹出"
- 用卡座的 **CD（Card Detect）脚**检测插拔，收到事件后先卸载再处理
- 或者干脆要求**上电前插好卡**，不做热插拔

#### 4. 初始化顺序

SD 卡（MSC 介质）必须在 `tinyusb_driver_install()` **之前**初始化完成：

```
usb_storage_init()            ← 先有卡、注册 LUN（不装驱动）
  → usb_core_init()           ← 再装 USB 驱动，枚举时才看得到 LUN
  → usb_ncm_bridge_init()     ← 最后注册 NCM（MAC 描述符必须在驱动后设置）
```

顺序反了的话，USB 枚举时还没有 LUN，电脑端看不到盘。

> 注：`usb_core_init()` 是后来从 `usb_storage_init()` 里抽出来的公共驱动安装入口，
> 职责划分与顺序约束见 §4.7。

#### 5. 双 LUN（Flash + SD 同时用）

可以两个都注册，电脑端会看到**两个可移动磁盘**。注意每次都要用**独立的 handle**：

```c
tinyusb_msc_storage_handle_t hdl_flash = NULL, hdl_sd = NULL;
tinyusb_msc_new_storage_spiflash(&cfg_flash, &hdl_flash);
tinyusb_msc_new_storage_sdmmc(&cfg_sd, &hdl_sd);
```

> esp_tinyusb 的 README 里 "Dual Storage" 示例复用了同一个 `storage_hdl` 变量，那是文档笔误，不要照抄。

#### 6. 性能

README 给出的 ESP32-S3 数据（MSC FIFO 大小影响明显）：

| FIFO | 读 | 写 |
|---|---|---|
| 512 B | 0.566 MB/s | 0.236 MB/s |
| 4096 B | 明显更高 | 明显更高 |

SD 卡本身比内部 SPI Flash 快很多（Flash 受磨损均衡层拖累），但**仍远低于 USB 2.0 全速的理论值**——瓶颈在单缓冲区架构，不在卡。

想提速：调大 `CONFIG_TINYUSB_MSC_BUFSIZE`（S3 最大 8192），或在 `SDMMC_HOST_DEFAULT()` 后把 `host.max_freq_khz` 提到 `SDMMC_FREQ_HIGHSPEED`（40MHz）。

#### 7. 卡容量与文件系统

- 32GB 以下 → 通常 FAT32，兼容性最好
- 64GB 以上 → 出厂多为 exFAT，**ESP-IDF 默认不支持 exFAT**
  - 要么在电脑上格式化成 FAT32
  - 要么在 menuconfig 里开启 `CONFIG_FATFS_LFN_HEAP` + exFAT 支持

建议优先用 **≤32GB 的 FAT32 卡**，最省事。

---

## 第三部分：验证清单

烧录后打开监视器，依次确认：

| # | 检查点 | 期望输出 |
|---|---|---|
| 1 | 分区表含 storage | `I (xx) boot: 3 storage  fat data  01 02 00210000 001e0000` |
| 2 | 无 Flash 容量告警 | 不再出现 `Detected size(16384k) larger than ... (2048k)` |
| 3 | 卡初始化成功 | `sdmmc_card_print_info` 输出卡容量、厂商（SD 方案） |
| 4 | 首次挂载自动格式化 | `W (xxx) tinyusb_msc: Mount failed, trying to format the drive` → `Format completed, FAT mounted successfully`（仅 Flash 方案；SD 设了 `do_not_format` 则不会有） |
| 5 | 文件读写演示 | `Read from file: 'Hello World!'` |
| 6 | USB 初始化完成 | `=== USB Composite 初始化完成 ===` |
| 7 | 电脑端枚举 | 出现一个可移动磁盘 + 一个虚拟串口 |

---

## 附：本次改动文件清单

| 文件 | 改动 |
|---|---|
| `sdkconfig.defaults` | **新建**，固化 MSC/CDC/分区表/Flash 容量配置 |
| `sdkconfig` | 开启 `TINYUSB_MSC_ENABLED`，`MSC_BUFSIZE=4096`，自定义分区表，Flash 16MB |
| `partitions.csv` | 无需改动（本身正确，之前只是没被选用） |

> 迁移 SD 卡时只需改 `components/usb_composite/usb_composite.c` 和 `components/usb_composite/CMakeLists.txt`；分区表和 Flash 容量的配置可以保留不动。

---

## 第四部分：U 盘「有盘符但打不开 / 要等一会儿」—— 根因与修复

> SDMMC 迁移完成后的又一轮排查。
> **结论：`mount_point` 配错了，而 esp_tinyusb 的「自动切换」是有代价的。**

### 4.1 现象

- 电脑上**盘符出现了**，但**不显示可用空间、打不开**
- **过一会儿又会自己恢复**，能正常打开
- 整体感觉"初始化 U 盘很慢"

### 4.2 先排除的：不是 ESP 初始化慢

实测启动日志，`usb_storage_init()` 全程只用了 **270ms**：

```
I (483) usb_storage: === USB 初始化开始 ===
I (483) usb_storage: 初始化 TF 卡 (SDMMC 1-bit): CLK=12 CMD=11 D0=13
Name: SD64G → Size: 60906MB          ← TF 卡识别正常（64GB）
I (563) usb_storage: 安装 TinyUSB 驱动      ← TF 卡初始化只花 80ms
I (753) TinyUSB: TinyUSB Driver installed on port 0
I (753) usb_storage: === USB 初始化完成 ===  ← 总共 270ms
```

**ESP 侧一点都不慢。** 所以问题在别处。

### 4.3 根因：`mount_point` 配成了 `MOUNT_APP`

原代码：

```c
.mount_point = TINYUSB_MSC_STORAGE_MOUNT_APP,   // 初始挂载到应用
```

**关键在于：这不等于"U 盘会一直不可用"。** esp_tinyusb 有**自动切换**机制
（`tinyusb.c:54 / :77` 调用，由 `tinyusb_msc_driver_config_t.user_flags.auto_mount_off`
控制，**默认关闭**即自动切换开启）：

```c
// USB 连接时
msc_storage_mount_to_usb();  →  msc_storage_unmount()  →  mount_point 变 USB
// USB 断开时
msc_storage_mount_to_app();  →  msc_storage_mount()    →  mount_point 变 APP
```

**问题出在代价上**：

1. **创建存储时**因为配了 `MOUNT_APP`，会立刻执行 `msc_storage_mount()`
   —— **挂载 FATFS**。这一步若介质上文件系统不干净，还会**触发格式化**
   （`do_not_format` 默认 `false`），对 64GB 卡来说可能是几十秒。
2. **主机连上后**，`msc_storage_mount_to_usb()` 又要把 FATFS **卸载**
   （`storage->medium->unmount()` + `esp_vfs_fat_unregister_path()`）。
3. **在这套"挂了又卸"完成之前**，主机发的 `Test Unit Ready` 拿到的是
   `SCSI_SENSE_NOT_READY / MEDIUM_NOT_PRESENT`（因为
   `tud_msc_test_unit_ready_cb()` 只在 `mount_point == MOUNT_USB` 时才回"就绪"）
   —— 于是"有盘符、无容量、打不开"；**等切换完成，就"过一会儿自己好了"**。

> **所以症状的根源不是"永久不可用"，而是"挂载点切换需要时间"。**
> 之前误判为"`MOUNT_APP` 会导致永久不可用"——不对，本文档 §⚠️2 里
> "会自动切换"的说法才是对的，只是**没说明这个切换是有延迟的**。

### 4.4 修复

直接把挂载点配成 `MOUNT_USB`（即该字段的默认值），**跳过这一整套挂载/卸载**：

```c
.mount_point = TINYUSB_MSC_STORAGE_MOUNT_USB,   // 暴露给电脑
```

两处都要改：**TF 卡分支** + **SPI Flash 后备分支**。

改完后 `msc_storage_mount_to_usb()` 里的 `msc_storage_unmount()` 会命中
"已经是 USB"的短路判断（`if (storage->mount_point == MOUNT_USB) return ESP_OK;`）
直接返回，**零开销**。

**实测效果：容量和盘符现在一起出现了**（改之前是"有盘符没容量"）。

### 4.5 将来的注意：MP3 与 U 盘共用 TF 卡

挂载点是**互斥**的：

| 挂载点 | ESP 侧 | 电脑侧 |
|---|---|---|
| `MOUNT_USB` | `fopen("/udisk/...")` 会失败 | 可读写 |
| `MOUNT_APP` | 可读写 | 看不到内容 |

做 MP3 播放时需要在两者间切换（这也是毕设待办里"MP3 与 MSC 共享 TF 卡的挂载点切换"那一条）：

```c
tinyusb_msc_set_storage_mount_point(hdl, TINYUSB_MSC_STORAGE_MOUNT_APP);  // 交给 ESP
// ... 读音频文件 ...
tinyusb_msc_set_storage_mount_point(hdl, TINYUSB_MSC_STORAGE_MOUNT_USB);  // 还给电脑
```

**切换本身有开销**（挂载/卸载 FATFS），别频繁切。

### 4.6 残留的「十几秒」—— 与 ESP 无关，不用管

改完 `MOUNT_USB` 后，盘符和容量能一起出现了，但**整体仍要等十几秒**。

**做了一个决定性的拔插测试**：把 USB 线拔掉再插回（**ESP 不重启、不断电**）——
**依然要等十几秒**。说明这十几秒**不在 ESP 侧**，而是 **Windows 挂载这张 64GB 卡的固有耗时**。

**原因**：`1-bit @ 20MHz` 的 SDMMC 带宽只有约 **2.5 MB/s**（板子只引出
CLK/CMD/D0 三根线，用不了 4-bit 模式）。Windows 挂载 64GB 卷要读 MBR、分区表、
FAT 表 / exFAT 分配位图，元数据可能有几十 MB，按这个速度读下来就是十几秒。

> **为什么以前"快"？** 早期记录的"挂载为 `E:`，1.68MB"说明那次**根本没走 TF 卡**
> （卡没插好或跳线没接对，退到了 SPI Flash 后备分区）。**现在这次是第一次真正把
> 64GB 卡挂给电脑**。一句话：**卡越大越慢，这是硬件接线限制，不是代码问题。**

**可选优化**（非必需）：把 `host.max_freq_khz` 从 `SDMMC_FREQ_DEFAULT`(20MHz)
提到 `SDMMC_FREQ_HIGHSPEED`(40MHz)，理论快一倍；但 **1-bit 模式下 40MHz 对信号
完整性要求较高，可能不稳**（读写出错、掉卡），需实测确认后再采用。

### 4.7 初始化顺序（含公共驱动抽离）

`main/main.c` 的最终顺序：

```c
esp_netif_init();                    // 0) 协议栈基础设施（幂等）
esp_event_loop_create_default();

usb_storage_init();                  // 1) 准备 MSC 存储（创建 LUN，不装驱动）
usb_core_init();                     // 2) 装 TinyUSB 驱动，启动枚举（MSC/NCM 共用）
usb_ncm_bridge_init(NULL);           // 3) 注册 NCM + netif/DHCP/NAPT
wifi_manager_init();                 // 4) Wi-Fi（最慢的一步，放最后）
```

**为什么把驱动安装单独抽成 `usb_core`：**

以前 `tinyusb_driver_install()` 放在 `usb_storage_init()` 里，导致三个问题：

1. `usb_storage` 承担了不属于它的职责；
2. `usb_ncm_bridge` **隐式依赖** `usb_storage` 先被调用（否则 `tinyusb_net_init()` 失败）；
3. 只想用 NCM 时也必须调 `usb_storage_init()`。

抽出来后三个组件职责清晰：`usb_core` 只装驱动、`usb_storage` 只管 MSC、
`usb_ncm_bridge` 只管 NCM，依赖关系在 `main()` 里显式可见。

**两条硬约束**（都写进了 `usb_core.h` 的注释）：

1. `usb_core_init()` 必须在 `usb_storage_init()` **之后** —— 主机枚举时会来问
   MSC 容量，LUN 必须已经注册；
2. `usb_core_init()` 必须在 `usb_ncm_bridge_init()` **之前** ——
   `tinyusb_descriptors_set()` 会 `memcpy` **覆盖整个字符串描述符数组**
   （NCM 的 MAC 默认是空串 `""`），所以 `tinyusb_net_init()` 只能在驱动安装之后跑。

**把 Wi-Fi 放到最后的理由**（与 §4.6 的"十几秒"无关，是另一个优化）：
Wi-Fi 初始化最慢，放最后可以缩短"驱动已装、NCM 的 MAC 还没填"的空窗口。

> ⚠️ 关于 MAC 空窗口这条**是基于推断的优化**，实测只带来"快了一些"的改善，
> **不是本次问题的主因**（主因是 §4.3 的挂载点）。保留它是因为本身合理。

### 4.8 本节小结

| # | 问题 | 原因 | 处理 |
|---|---|---|---|
| 1 | 有盘符、无容量、打不开 | `mount_point = MOUNT_APP`，主机要等 FATFS 卸载完成才可见 | 改为 `MOUNT_USB` ✅ |
| 2 | 整体仍等十几秒 | Windows 挂载 64GB 卡的固有耗时（1-bit 20MHz 带宽限制） | **不处理**（与 ESP 无关，拔插测试已证实） |
| 3 | （顺带）NCM 的 MAC 描述符空窗口 | `tinyusb_net_init()` 调用偏晚 | 调整初始化顺序，Wi-Fi 后置 |
