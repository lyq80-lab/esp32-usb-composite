# USB 网卡（NCM）实现 —— 编译错误与修复日志

> 目标芯片 ESP32-S3，ESP-IDF v5.3.5，esp_tinyusb 2.2.1。
> 记录从「编译通过」到「真的能上网」的全过程，含踩坑、误判与最终结论。
> 配套阅读：《USB_NCM函数调用关系与流程图.md》（函数/流程图）。

---

## 0. 改动了哪些文件

| 文件 | 改动 |
|---|---|
| `components/usb_ncm_bridge/*` | **新增**（组件主体） |
| `components/usb_ncm_bridge/CMakeLists.txt` | `esp_mac` → `esp_hw_support`（错误 1） |
| `components/usb_ncm_bridge/usb_ncm_bridge.c` | DHCP 顺序、NAPT 方向、背压、日志降噪（§2/§3/§10） |
| `components/wifi_manager/wifi_manager.c` | 事件源改为 IDF 标准事件（错误 3/4/5） |
| `main/main.c`、`main/CMakeLists.txt` | 初始化顺序编排、加依赖 |
| `sdkconfig` | NCM / IP_FORWARD / IPV4_NAPT；NTB 大小（§4/§10） |

---

## 1. 构建环境（Git Bash + EIM 装的 IDF）

**关键坑**：`idf.py` 检测到环境变量 `MSYSTEM` 时，**只打印一句警告就退出，不执行构建**
（`idf.py` 第 837 行）。所以「命令返回成功但什么都没编译」时，第一件事就是查 `MSYSTEM`。

可用的调用方式（Git Bash 里包一层 PowerShell，关键是 `Remove-Item Env:MSYSTEM`）：

```bash
powershell.exe -ExecutionPolicy Bypass -NoProfile -Command "
. 'C:\Espressif\tools\Microsoft.v5.3.5.PowerShell_profile.ps1' | Out-Null;
Remove-Item Env:MSYSTEM -ErrorAction SilentlyContinue;
cd 'D:\Study\MCNProject\esp32\sample_project'; idf.py build"
```

另注：本机 `IDF_TOOLS_PATH = C:\Espressif\tools`（不是 `~/.espressif`）。
IDF 默认开 `-Werror=all`，**任何 warning 都会中断构建**（下方错误 2、3 属此类）。

---

## 2. 编译错误清单

### 错误 1 —— 组件名 `esp_mac` 不存在

`Failed to resolve component 'esp_mac'`。`esp_mac.h`（提供 `esp_read_mac` / `MACSTR`）
属于 **`esp_hw_support`** 组件，不是独立组件。

```diff
     PRIV_REQUIRES
         esp_event
-        esp_mac
+        esp_hw_support
```

### 错误 2 —— JSON 缓冲可能被截断（我写的代码）

`-Werror=format-truncation`：`char json[224]` 配 `char safe_ssid[200]`，
SSID 转义后最长 199 字节，加上 state/ip/rssi 和 JSON 框架最坏约 269 字节。

```diff
-    char json[224];
+    char json[320];   /* 最坏约 270 字节，开小了会触发 -Werror=format-truncation */
```

### 错误 3 —— 数组地址恒为真 `-Werror=address`（**既有代码**）

`if (info && info->ssid)` —— `ssid` 是 `char[33]`，数组地址永远非 NULL，是死代码。

```diff
-    if (info && info->ssid) {
+    if (info && info->ssid[0] != '\0') {
```

### 错误 4 —— 事件宏名不存在（**既有代码**）

```
error: 'WIFI_CFG_EVENT' undeclared; did you mean 'WIFI_EVENT'?
error: 'WIFI_CFG_EVENT_CONNECTED' undeclared; did you mean 'WIFI_CFG_EVT_CONNECTED'?
```

`esp_wifi_config.h` 里**没有** `WIFI_CFG_EVENT` 这个 esp_event base。真实存在的
`WIFI_CFG_EVT_CONNECTED` 是 **esp_bus 用的字符串事件名**（配合 `WIFI_EVT()` 宏拼成
`"wifi:connected"`），**不是** esp_event 的 base/id 对。
（`WIFI_CFG_EVENT` 与 `WIFI_CFG_EVENT_CONNECTED` 只差一个下划线，这种命名混淆正是编译不过的原因。）

**修复**：改用 **IDF 标准 `WIFI_EVENT` / `IP_EVENT`** —— 由 IDF 自身保证发出，
不依赖第三方库的事件命名：

```diff
-    esp_event_handler_register(WIFI_CFG_EVENT, WIFI_CFG_EVENT_CONNECTED,    on_wifi_connected, NULL);
-    esp_event_handler_register(WIFI_CFG_EVENT, WIFI_CFG_EVENT_GOT_IP,       on_got_ip, NULL);
-    esp_event_handler_register(WIFI_CFG_EVENT, WIFI_CFG_EVENT_DISCONNECTED, on_wifi_disconnected, NULL);
+    esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_CONNECTED,    on_wifi_connected, NULL);
+    esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, on_wifi_disconnected, NULL);
+    esp_event_handler_register(IP_EVENT,   IP_EVENT_STA_GOT_IP,         on_got_ip, NULL);
```

回调的数据结构随之变化（`wifi_connected_t` → `wifi_event_sta_connected_t`），
且要注意 **`ssid` 不以 `'\0'` 结尾**，长度看 `ssid_len`；RSSI 需另查
`esp_wifi_sta_get_ap_info()`。

**同时修正一处能编过、但运行时会打印垃圾值的错误**：
`IP_EVENT_STA_GOT_IP` 的数据是 `ip_event_got_ip_t *`，**不是** `esp_netif_ip_info_t *`：

```diff
-    const esp_netif_ip_info_t *ip = (const esp_netif_ip_info_t *)data;
-    ESP_LOGI(TAG, "Got IP: " IPSTR, IP2STR(&ip->ip));
+    ip_event_got_ip_t *e = (ip_event_got_ip_t *)data;
+    ESP_LOGI(TAG, "Got IP: " IPSTR, IP2STR(&e->ip_info.ip));
```

另外把 `s_connected = true` 与回调触发从「连上 AP」挪到「拿到 IP」，
以符合 `wifi_manager.h` 中 `wifi_manager_is_connected()` 的说明（*已连接且获得 IP*）。

### 错误 5 —— 配置结构体没有 `ap_ssid_prefix` 成员（**既有代码**）

`wifi_cfg_config_t` 里没有这个字段，AP 的 SSID 要用 `default_ap` 设置：

```diff
     wifi_cfg_config_t cfg = {
         .enable_ap = true,
-        .ap_ssid_prefix = "ESP32",
+        .default_ap = { .ssid = "ESP32" },
     };
```

---

## 3. 顺带修正的设计错误（对照原《USB_NCM网卡实现方案.md》）

这三处**不报编译错**，但会导致功能不通：

| # | 原文档写法 | 实际情况 | 依据 |
|---|---|---|---|
| 1 | `esp_netif_napt_enable(wifi_netif)`，称"对 WAN 侧使能" | **方向反了**：NAPT 应开在 **LAN 侧（USB 网卡）**；同时要把 Wi-Fi 设为 `default netif` | IDF 官方 `examples/wifi/softap_sta` |
| 2 | `ESP_NETIF_DHCPS_LEASE_START/_END/_DNS_SERVER` | 这三个名字**在 IDF 里不存在**。地址池要用 `ESP_NETIF_REQUESTED_IP_ADDRESS` + `dhcps_lease_t`；DNS 地址要用 `esp_netif_set_dns_info()`；`ESP_NETIF_DOMAIN_NAME_SERVER` 只是布尔开关 | `esp_netif_lwip.c` |
| 3 | DHCP 配置应在 `action_start()` **之前** | 必须**之后**：`esp_netif->dhcps` 句柄是在 `action_start` 内部的 `esp_netif_lwip_add()` 里才创建的，提前调用只会得到 `ESP_ERR_ESP_NETIF_IF_NOT_READY`。正确顺序：start → stop → 改配置 → start | `esp_netif_lwip.c:779` |

另外 netif 的 `flags` 必须是 `ESP_NETIF_DHCP_SERVER | ESP_NETIF_FLAG_AUTOUP`，
不能用 `ESP_NETIF_INHERENT_DEFAULT_ETH()` 默认的 `ESP_NETIF_DHCP_CLIENT`
（在 CLIENT 类 netif 上调 DHCP 服务器 API 会被判为非法参数）。

---

## 4. 配置项

```
CONFIG_TINYUSB_NET_MODE_NCM=y
CONFIG_LWIP_IP_FORWARD=y
CONFIG_LWIP_IPV4_NAPT=y
```

> ⚠️ **`sdkconfig` 里已有的值优先于 `sdkconfig.defaults`** —— 只改 defaults
> 而不重新生成 sdkconfig 是**不生效**的。本次直接改 `sdkconfig`（等效 menuconfig）。
> 配置后来整理成三份模式文件，见《配置模式说明.txt》。

配置已整理为模式文件管理（`sdkconfig.mode-msc-ncm` 等），临时 `.bak` 已清理。

---

## 5. 验证结果 —— 实机 5/5 通过

| # | 验证项 | 结果 |
|---|---|---|
| 1 | 识别成 NCM 网卡 | ✅ `以太网 3 / Espressif Systems USB net`，Up |
| 2 | DHCP 分配 IP | ✅ 电脑拿到 `192.168.7.2/24` |
| 3 | 回环 ping 网关 | ✅ `ping 192.168.7.1` → 4/4，0% 丢包 |
| 4 | 配网网页 | ✅ `http://192.168.7.1` → HTTP 200 |
| 5 | 上网（NAT 转发到 Wi-Fi） | ✅ 见 **§10**（根因不在 NAPT，而在 USB 事件队列） |
| — | U盘（MSC） | ✅ 挂载为 `E:`，1.68 MB |

网关 `192.168.7.1`、DNS `8.8.8.8`（下发的兜底值）均已确认。

> 提示：纯 USB 网卡插入后 Windows **不会**自动弹浏览器，
> 需手动输入 `http://192.168.7.1`。

---

## 6. 烧录失败 —— CH340 的 UART 回读通路损坏（**已绕过**）

**结论**：芯片和固件从头到尾都是好的，问题在 **CH340 ↔ ESP32-S3 之间的 UART 回读通路**。

**定位依据**：走原生 USB 口时设备管理器出现 `VID_303A&PID_4003` 的复合设备，
序列号 `123456` 正是 `CONFIG_TINYUSB_DESC_SERIAL_STRING` 的值 —— 证明**芯片在正常运行、
USB-OTG 通路完全正常**；按 BOOT+RST 后能枚举出 `USB-Serial-JTAG`，证明**能正常进下载模式**。
既然芯片在下载模式里等着、UART 却握不上手，断的只能是 **ESP32 TX → CH340 RX** 这一段。

（esptool 的握手是**双向**的：发同步包、等芯片回固定应答。应答传不回来就报
`Failed to connect ... Serial data stream stopped`，**看起来像芯片没响应**，实际是回读断了。）

**已排除**（均有实测依据）：固件问题、USB 端点耗尽、IRAM 不足、Anaconda/MinGW 干扰 PATH
（A/B 对照实验报错字节级相同）、串口被占用、波特率（115200/460800/9600 全试过）、
`--no-stub`、串口号错误。

**解决方案 —— 改用 USB-Serial-JTAG 烧录**：

```
1. USB 线插到板子的【原生 USB / JTAG】口
2. 按住 BOOT → 点一下 RST → 松开 BOOT
3. idf.py -p COM6 flash
```

> ⚠️ USB-Serial-JTAG 与 USB-OTG **共用 D+/D-**，只在芯片处于 ROM/下载模式时出现
> （应用一跑起来 TinyUSB 接管 USB PHY，JTAG 口就消失了）。

**遗留**：CH340 通路的硬件原因未最终定位（走线开路 / 焊点 / 跳线），但**不影响开发**。
若将来要修，检查 CH340 的 RX（← ESP32 GPIO43/TX）这一路。

**两个附带教训**（换端口、清进程时容易再踩）：

- 诊断中板子**重新枚举**过，串口号 COM3 → COM4 变过，而 `.vscode/settings.json`
  里 `idf.port` 写死的是已不存在的 COM3。
- VS Code 的 ESP-IDF 扩展会**循环探测**串口（不断新生 `esptool --port COMx chip_id`
  进程），芯片不响应时它们会挂住并**独占串口**。清理时若用
  `Where-Object { $_.CommandLine -match 'esptool.*COM3' }` 筛选，
  **会把执行这条命令的 PowerShell 自己也算进去并杀掉**（它的命令行里就含这段文本），
  表现为 exit 255 且输出截断 —— 必须加 `$_.Name -match 'python'` 并排除 `$PID`。

---

## 7. 「IRAM 99.99%」是**虚警**

`idf.py size` 显示 `IRAM 16383 / 99.99%`，曾据此判断"再加代码就溢出"。**这个判断是错的。**

`16384` 来自 `components/heap/port/esp32s3/memory_layout.c:86`：

```c
{ 0x40374000, 0x4000, SOC_MEMORY_TYPE_IRAM, 0, false},  // 0x4000 = 16384
```

它只是一个 **16KB 的纯指令子块**，不是 IRAM 总量。链接脚本里真正的 IRAM 区是：

```
iram0_0_seg   0x40374000   0x57700   →  357,632 字节 = 349 KB
```

| 项目 | 数值 |
|---|---|
| IRAM 区总容量（链接器限制） | **349 KB** |
| 实际使用 | **约 75 KB（21%）** |
| 剩余 | **约 282 KB** |

**IRAM 没有任何压力。** 那 16KB 子块被填满，只是因为链接器**优先**把 `.iram0.text`
的前 15,356 字节放在了那里（1027 + 15356 = 16383）。

**教训**：ESP32-S3 上 `idf.py size` 的 IRAM 行**会误导人** —— 它只统计
`soc_memory_regions[]` 中 `secondary_addr == 0` 的纯 IRAM 部分，其余归 DIRAM。
判断是否真快满了，应看 **map 文件里的 `iram0_0_seg` 长度**和 objdump 的实际地址范围。

**顺带验证**：关掉 `CONFIG_ESP_WIFI_IRAM_OPT` / `RX_IRAM_OPT` 后 DIRAM 降了 23.5 KB，
但 **IRAM 数值纹丝不动** —— 说明 Wi-Fi 的 IRAM 代码实际落在 DIRAM。
该改动**没解决任何真实问题**却降低了 Wi-Fi 吞吐，对一台 Wi-Fi NAT 路由器是净亏损，
**已回退**。

---

## 8. USB 端点预算 —— 「三合一」为何不可用

ESP32-S3 的 USB 控制器在 TinyUSB 里的描述（`dwc2_esp32.h`）：

```c
#define DWC2_EP_MAX        7
{ .ep_count = 7, .ep_in_count = 5, .otg_dfifo_depth = 256 }
```

**关键：`ep_in_count = 5` 里的 1 个名额被 EP0 占用**（`dcd_dwc2.c` 的
`dfifo_device_init()` 先给 EP0 分配一次，且每次分配 IN 端点都会 `allocated_epin_count++`）。
所以**应用实际可用 IN 端点 = 4 个**。

各类需求：MSC 1 个、CDC ACM **2 个**（notify 中断 + bulk）、NCM **2 个**。

| 组合 | IN | +EP0 | ≤5 ? | 实测 |
|---|---|---|---|---|
| 单纯网卡（NCM） | 2 | 3 | ✓ | ✅ 通过 |
| **U盘 + 网卡**（MSC+NCM） | 3 | 4 | ✓ | ✅ **通过** |
| U盘 + 串口（MSC+CDC） | 3 | 4 | ✓ | ✅ 通过 |
| **U盘 + 串口 + 网卡** | **5** | **6** | ✗ | ❌ **失败** |

**超预算时的现象**：设备管理器里复合设备 `Status: Error`、
`Problem: CM_PROB_FAILED_START`（ProblemCode 10），且**全部子接口一个都不出现**，
也不生成网络适配器。原因是某个类在 `dcd_edpt_open()` 时拿不到 IN 端点，
导致 SetConfiguration 不通过。

**结论**：三合一**在 ESP32-S3 上做不到**（硬件限制，非代码问题）。
实际使用 **U盘 + 网卡**（`sdkconfig.mode-msc-ncm`），串口按需单独切换。

---

## 9. 遗留事项

- `wifi_manager.c` 原作者意图走 thorrak 的 `esp_bus` 事件，本次改为 IDF 标准事件
  以降耦合。若后续需要 `esp_bus` 的多网段优先级、`wifi_var_t` 等高级特性，可再评估切回。
- 配置由三份模式文件管理，用法见《配置模式说明.txt》。

---

## 10. ESP→PC 方向断流排查 —— **已解决**（§5 第 5 项的补测）

> §5 第 5 项「上网」最初记为未测。本章是补测过程 —— 途中挖出了一个
> **比 NAPT 深得多**的问题。**最终结果：局域网 + 外网 NAT 全部打通。**

### 10.1 症状与最初的误判

| 观察 | 说明 |
|---|---|
| `ping 192.168.7.1` 通、配网页能开 | USB 网卡与 TCP 双向都正常 |
| 连上 Wi-Fi 后**上不了外网** | 外网出不去 |

**误判**：看到"只能 ping 通网关"，第一反应是 **NAPT / 默认网卡配错了**，
为此写了状态快照函数 `usb_ncm_bridge_dump_state()`（打印 LAN/WAN 的
ip·up·link·**napt 标志**、**默认网卡 if_key**、收发计数）。
**这个方向是错的**，但那个 dump 函数留了下来 —— 它确实有用。

### 10.2 决定性证据

```
W (32277) tusb_net: Packet cannot be accepted on USB interface, dropping
...
queue_event 431: ASSERT FAILED
```

1. **`Packet cannot be accepted...dropping`**（来自 `esp_tinyusb/tinyusb_net.c`
   的 `do_send_async()`）：**包在 ESP 内部就被 NCM 丢弃，根本没上 USB** ——
   NAPT、路由、default netif 全都轮不到上场。
2. **`queue_event 431: ASSERT FAILED`**（来自 TinyUSB `device/usbd.c`）：
   **设备事件队列溢出**。

### 10.3 根因链（每环都在源码里验证过）

```
USB 中断产生事件 ──→ _usbd_q（设备事件队列）
                     深度 CFG_TUD_TASK_QUEUE_SZ = 16（TinyUSB 默认，esp_tinyusb 未覆盖）
                          ↑
                          │  tinyusb_net_send_async() 内部是 usbd_defer_func()，
                          │  它和 USB 中断事件**共用同一个队列**
                          │
   NCM 发送缓冲(NTB)一满 → lwip 因 TCP 重传持续 transmit
                          → 每次往那个 16 槽队列塞一个「延迟函数调用」事件
                          → 队列被占满
                          ↓
   USB 中断撞上满队列 → ISR 里入队是**非阻塞**的，满了直接失败
                          → TU_ASSERT 失败（就是那句 ASSERT FAILED）
                          → 「传输完成」事件被**丢弃**
                          ↓
   NCM 靠这个事件把 xmit NTB 还回空闲链表 → 丢一次 = **永久泄漏一个 NTB**
                          ↓
   6 个 NTB 漏光 → tud_network_can_xmit() 永远返回 false
                          → ESP→PC 彻底瘫痪，**且不可恢复**（直到 USB 重新枚举）
```

**两处关键源码**（都在 TinyUSB 内部，第三方代码）：

```c
// src/osal/osal_freertos.h —— 任务上下文与 ISR 上下文的语义完全不同
static inline bool osal_queue_send(osal_queue_t qhdl, void const *data, bool in_isr) {
  if (!in_isr) {
    return xQueueSendToBack(qhdl, data, OSAL_TIMEOUT_WAIT_FOREVER) != 0;  // 任务：会阻塞等待
  } else {
    BaseType_t res = xQueueSendToBackFromISR(qhdl, data, &xHigherPriorityTaskWoken);
    return res != 0;                                                       // ISR：不阻塞，满则失败
  }
}

// src/device/usbd.c —— 断言就在这一行
static inline bool queue_event(dcd_event_t const * event, bool in_isr) {
  TU_ASSERT(osal_queue_send(_usbd_q, event, in_isr));   // ← 第 431 行
  ...
}
```

**为什么 ping 网关仍然通？** OUT 方向用的是**独立的 recv NTB**，
和 xmit NTB 是两套缓冲，所以 TX 全废不影响 RX。
**为什么"用一会儿才废"？** NTB 是一个个漏的，漏满 6 个才彻底死。

### 10.4 修复

| # | 位置 | 改动 | 作用 |
|---|---|---|---|
| 1 | `usb_ncm_bridge.c` | **发送背压**：在飞包数上限 `USB_NCM_TX_INFLIGHT_MAX = 8` | **切断正反馈**：堵住时直接丢包，不再往事件队列灌事件 → 队列不溢出 → 不再丢「传输完成」事件 → **杜绝不可恢复的死锁** |
| 2 | `usb_storage.c` | USB 任务优先级 `5 → 7` | 默认 5 比应用的 `led_breath_task`(6) 还低，会被抢占 |
| 3 | `sdkconfig` | NTB 大小 `3200 → 6400` | 缓冲加深（每 NTB 由装 2 个满帧变为 4 个）。**数量 6 已是 Kconfig 上限，只能改大小** |
| 4 | `usb_ncm_bridge.c` | `esp_log_level_set("tusb_net", ESP_LOG_ERROR)` | 抑制背压日志刷屏（见 §10.6） |

> 修复 1 的计数**必须用原子操作**：`transmit` 跑在 lwip 任务、`free_tx_buffer` 跑在
> USB 任务，两者都要改这个计数；一旦算错，背压要么失效要么永久卡死。

### 10.5 验证结果

| 项目 | 结果 |
|---|---|
| `queue_event 431: ASSERT FAILED` | ✅ **消失** —— 永久死锁已根治 |
| 外网访问 | ✅ **打通** —— §5 第 5 项由 ⏳ 变为通过 |
| `tusb_net: ... dropping` | ⚠️ 仍在，但属**正常背压**（见 §10.6） |

### 10.6 残留丢包 —— 正常背压，**不是故障**

USB Full-Speed(12Mbps) 的发送速度跟不上 lwip 的发包速度时，NCM 发送缓冲被填满而丢包，
由 **TCP 重传兜底**，网络功能不受影响。已按「接受丢包、只降噪」处理：

```c
esp_log_level_set("tusb_net", ESP_LOG_ERROR);
```

三个设计考虑：

- **用 `ESP_LOG_ERROR` 而非 `ESP_LOG_NONE`**：只屏蔽 WARN（dropping 就是 WARN），
  保留真正的错误日志（如 `Failed to allocate packet to send`）。
- **不改第三方组件**：日志在 `managed_components/` 里，改它会被组件管理器覆盖。
- **关掉它对性能也有好处**：这条日志从 **USB 任务**里打，而 UART 输出是**阻塞**的。
  刷屏会拖慢 USB 任务、让它更来不及取数据 —— **越丢越刷、越刷越丢**。

**若日后想进一步减少丢包**（非必需）：继续加大 NTB 到 8192/10240
（`CONFIG_TINYUSB_NCM_IN_NTB_BUFF_MAX_SIZE`，上限 10240），或降低 lwip 的 MTU。

### 10.7 过程中的判断错误（记录以免重蹈）

1. **误判为 NAPT / 默认网卡问题**。教训：`ping 通网关 + 上不了外网`这个组合有二义性 ——
   既可能是转发配置错，也可能是**发送方向整体不通**。`dropping` 一出现就该立刻转向 TX 链路。
2. **想靠加大 NTB「数量」来加大缓冲** —— Kconfig 的 range 上限就是 6，当时**已经是最大值**。
3. **一度把 TinyUSB 日志级别开到 3** 看内部流程 —— 那条日志是在**中断上下文**里用
   `esp_rom_printf` 输出的，本身会阻塞中断、**加剧丢事件**，反而干扰复现。已改回 1。
4. 排查期间一直没能区分「主机不读 IN」与「事件队列溢出」，直到抓到 `ASSERT FAILED` 才定位。
   教训：**第三方库的内部断言日志往往比业务日志更接近真相**，先看它。
