# ESP32-S3 USB 网卡（NCM）实现方案

> 本文档为**实现方案**，供下次开工时直接照做。内容基于对当前工程与
> **ESP-IDF v5.3.5**（`D:\Study\.espressif\v5.3.5\esp-idf`）、
> **esp_tinyusb ≈2.2.0**、**thorrak/esp_wifi_config** 源码的逐项核对。
> 目标芯片：**ESP32-S3**。

---

## 1. 目标

1. 让电脑通过 USB 把 ESP32-S3 识别为**网卡（NCM 模式，免驱）**，回显为真实网卡接口。
2. 电脑插上后自动从 ESP 侧 DHCP 获得 `192.168.7.2 ~ .11` 的 IP。
3. **ESP 未连接 Wi-Fi 时**，电脑访问 `http://192.168.7.1` 弹出**配网网页**（选择/输入 SSID、密码）。
4. 配网成功后，ESP 作为 **NAT 路由器**，让电脑通过 ESP 的 Wi-Fi 连接真实 AP 上网。
5. 维持现有 `usb_composite`（虚拟U盘 MSC + 虚拟串口 CDC）功能不变。

---

## 2. 总体架构与数据流

```
┌─────────────── 电脑（Host） ───────────────┐
│  浏览器打开 http://192.168.7.1  → 配网页     │
└───────────────┬───────────────────────────┘
                │ USB (NCM)
┌───────────────▼───────────────────────────┐
│              ESP32-S3 (Device)              │
│                                              │
│  USB-NCM ─(tinyusb_net 裸收发包)──┐          │
│        │                          │          │
│  手写 esp_netif 驱动 glue          │          │
│   (esp_netif_transmit/receive)    │          │
│        │                          │          │
│  [USB netif] 192.168.7.1/24       │          │
│   ├─ DHCP server → 给电脑发 7.2~11│          │
│   └─ httpd :80 → 配网页面         │          │
│        │                          │          │
│   lwip IP 转发 + NAPT (NAT)       │          │
│        │                          │          │
│  [Wi-Fi netif] STA ←连真实 AP 获取 IP         │
└───────────────▲───────────────────────────┘
                │
           真实 AP → 互联网
```

**核心思路**：
- **不采用** 旧的 `esp_wifi_internal_tx / reg_rxcb` 裸帧二层桥接（STA 模式下 802.11 链路不支持，网络不通）。
- 采用 **L3 转发 + NAT（NAPT）**：USB 网段（192.168.7.x）是 LAN 侧，Wi-Fi（STA）是 WAN 侧，ESP 在其间用 lwip 转发并以 `esp_netif_napt_enable` 做 SNAT。
- USB 侧用 `tinyusb_net` 裸收发包 + **手写 esp_netif 驱动 glue**（官方没有现成适配，必须自己写，结构仿照 `esp_eth_netif_glue.c`）。

---

## 3. 组件划分

新建独立组件 **`usb_ncm_bridge`**，与现有组件职责分离：

| 组件 | 职责 | 是否修改 |
|------|------|---------|
| `usb_composite` | MSC(虚拟U盘) + CDC(虚拟串口) | **几乎不改**（只补依赖） |
| **`usb_ncm_bridge`（新增）** | USB 网卡 glue + netif + DHCP + NAT + 配网 HTTP | 新建 |
| `wifi_manager` | 封装 `thorrak/esp_wifi_config`，管配网/连接 | 如需暴露连接接口，小幅扩展 |
| `main` | 初始化顺序编排 | 修改 |

### 文件结构（建议）

```
components/usb_ncm_bridge/
├── CMakeLists.txt
├── include/
│   └── usb_ncm_bridge.h
├── usb_ncm_bridge.c         # netif glue + tinyusb_net + DHCP + NAT
└── usb_ncm_bridge_web.c     # 配网 httpd（页面 + /connect POST）
```

---

## 4. 已核实的依赖 API（v5.3.5 / esp_tinyusb 2.2.0）

> 这些签名已逐字核对，写代码时按此使用，避免再翻源码。

### 4.1 tinyusb_net（`esp_tinyusb/include/tinyusb_net.h`）

**重要**：整份头文件被 `#if (CONFIG_TINYUSB_NET_MODE_NONE != 1)` 包裹。
**必须先选定 NCM/RNDIS 模式**，否则这些函数在头文件与 `.c` 里都不存在，编译/链接必失败。

```c
typedef struct {
    uint8_t mac_addr[6];            // 必须提供，无默认值（全 0 会被主机拒绝）
    tusb_net_rx_cb_t    on_recv_callback;   // USB 收包回调
    tusb_net_free_tx_cb_t free_tx_buffer;   // 异步发送后释放回调
    tusb_net_init_cb_t  on_init_callback;
    void *user_context;
} tinyusb_net_config_t;

esp_err_t tinyusb_net_init(const tinyusb_net_config_t *cfg);
esp_err_t tinyusb_net_send_sync(void *buffer, uint16_t len, void *buff_free_arg, TickType_t timeout);
esp_err_t tinyusb_net_send_async(void *buffer, uint16_t len, void *buff_free_arg);
```

- `on_recv_callback` 签名：`esp_err_t (*)(void *buffer, uint16_t len, void *ctx)`
- `tinyusb_net_send_async` 的 `buffer` 必须保持有效直到 `free_tx_buffer` 被回调（它内部是拷贝，但先要保证 source 在 `tud_network_xmit_cb` 前有效）。
- **内部机理**（`tinyusb_net.c`）：`tud_network_recv_cb` 传入的 `src` 指针在回调返回后即被复用，**处理时必须拷贝**。

### 4.2 esp_netif 驱动接口（`esp_netif_types.h` / `esp_netif_net_stack.h`）

```c
typedef struct esp_netif_driver_base_s {
    esp_err_t (*post_attach)(esp_netif_t *netif, esp_netif_iodriver_handle h);
    esp_netif_t *netif;
} esp_netif_driver_base_t;

struct esp_netif_driver_ifconfig {
    esp_netif_iodriver_handle handle;                 // = 我们的 glue 对象
    esp_err_t (*transmit)(void *h, void *buffer, size_t len);
    esp_err_t (*transmit_wrap)(void *h, void *buffer, size_t len, void *netstack_buffer);
    void (*driver_free_rx_buffer)(void *h, void *buffer);
};
```

- `esp_netif_transmit(netif, data, len)`：lwip 要发包时回调驱动 `transmit`，`data` 为连续以太网帧（可直接给 tinyusb_net_send_async）。
- `esp_netif_receive(netif, buffer, len, eb)`：驱动把收到的帧喂给 lwip。
- 驱动注册流程（仿 esp_eth glue）：
  1. `esp_netif_new(&cfg)` 创建 netif（此时 `cfg.driver` 可为空）；
  2. `esp_netif_attach(esp_netif, glue)` → 触发 `glue->base.post_attach(netif, glue)`；
  3. 在 `post_attach` 内 `esp_netif_set_driver_config(netif, &driver_ifconfig)` + `esp_netif_set_mac()`。

### 4.3 netif / DHCP / NAT 相关（`esp_netif.h`）

```c
esp_netif_config_t cfg = ESP_NETIF_DEFAULT_ETH();     // 提供 lwip eth stack 配置
// 覆盖基础配置:
esp_netif_inherent_config_t base = ESP_NETIF_INHERENT_DEFAULT_ETH();
base.if_key = "USB_NCM"; base.if_desc = "usb_ncm";
cfg.base = &base;

esp_netif_t *usb_netif = esp_netif_new(&cfg);
esp_netif_attach(usb_netif, glue);

// 静态地址（去掉默认 dhcp client 并设静态 IP）
esp_netif_dhcps_stop(usb_netif);            // 对 ethernet 类默认是 dhcpc，先停掉避免冲突
esp_netif_set_ip_info(usb_netif, &ip_info); // 192.168.7.1 / 255.255.255.0 / gw=7.1

// 配置 DHCP server 租约 + DNS（给电脑）
esp_netif_dhcps_option_t opt = ESP_NETIF_OP_SET;
esp_netif_ip4_addr_t ip2 = { .addr = ESP_IP4TOADDR(192,168,7,2)  };
esp_netif_dhcps_option(usb_netif, opt, ESP_NETIF_DHCPS_LEASE_START, &ip2, sizeof(ip2));
esp_netif_ip4_addr_t ip11 = { .addr = ESP_IP4TOADDR(192,168,7,11) };
esp_netif_dhcps_option(usb_netif, opt, ESP_NETIF_DHCPS_LEASE_END,   &ip11, sizeof(ip11));
esp_netif_ip4_addr_t dns  = { .addr = ESP_IP4TOADDR(8,8,8,8) };     // 公共 DNS，可改为 114.114.114.114
esp_netif_dhcps_option(usb_netif, opt, ESP_NETIF_DHCPS_DNS_SERVER, &dns, sizeof(dns));
esp_netif_dhcps_start(usb_netif);

// NAT：对 WAN 侧(Wi-Fi)使能，**只能对一个接口使能**
esp_netif_napt_enable(wifi_netif);
```

### 4.4 获取 Wi-Fi netif 句柄（WAN 侧）

`thorrak/esp_wifi_config` 内部会 `esp_netif_init()` + 创建 `WIFI_STA_DEF` 接口。
用标准方式取回：

```c
esp_netif_t *wifi_netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
```

### 4.5 配网依赖（`thorrak/esp_wifi_config/include/esp_wifi_config.h`）

```c
esp_err_t wifi_cfg_add_network(const wifi_network_t *network);  // {ssid,password,priority}
esp_err_t wifi_cfg_connect(const char *ssid);                   // NULL=按优先级自动连
esp_err_t wifi_cfg_scan(wifi_scan_result_t *results, size_t max_count, size_t *count);
esp_err_t wifi_cfg_get_status(wifi_status_t *status);
httpd_handle_t wifi_cfg_get_httpd(void);                        // 复用其 httpd 或自建
```

`wifi_network_t { char ssid[33]; char password[64]; uint8_t priority; }`

---

## 5. sdkconfig 改动（必须，缺一编译/功能不生效）

用 `idf.py menuconfig` 或直接改 `sdkconfig`/`sdkconfig.defaults`：

| 条目 | 值 | 作用 |
|------|----|------|
| `CONFIG_TINYUSB_NET_MODE_NONE` | `n` | 关闭 None |
| `CONFIG_TINYUSB_NET_MODE_NCM` | `y` | **开启 NCM（电脑免驱识别为网卡）** |
| `CONFIG_LWIP_IP_FORWARD` | `y` | 允许 lwip 跨接口转发 |
| `CONFIG_LWIP_IPV4_NAPT` | `y` | 启用 NAT，`esp_netif_napt_enable` 依赖它 |

> Kconfig 来源：`esp_tinyusb/Kconfig` 的 `TINYUSB_NET_MODE` choice；IDF `lwip/Kconfig` 的
> `LWIP_IP_FORWARD`（~L250）、`LWIP_IPV4_NAPT`（~L256）。
> 注意：NAT 选项在 v5.3.5 为 `LWIP_IPV4_NAPT`（**不是** `LWIP_IPV4_NAT`）。

选择 NCM 时，建议关注其 NTB 内存参数（`TINYUSB_NCM_OUT_NTB_BUFFS_COUNT` 等，默认即可）。

---

## 6. 组件 CMakeLists

### `components/usb_ncm_bridge/CMakeLists.txt`

```cmake
idf_component_register(
    SRCS "usb_ncm_bridge.c" "usb_ncm_bridge_web.c"
    INCLUDE_DIRS "include"
    REQUIRES
        esp_netif
        esp_tinyusb
        esp_wifi
        esp_http_server
        lwip
    PRIV_REQUIRES
        esp_event
        esp_mac
        esp_wifi_config
)
```

### `components/usb_composite/CMakeLists.txt`（补依赖）

`usb_composite` 仍会调用 `tinyusb_driver_install()`，只要它不碰网络就不需要 `esp_wifi`；
但它的 `PRIV_REQUIRES` 里 `esp_netif`/`lwip` 若无网络代码可保留（无害）。

### `main/CMakeLists.txt`

在 `REQUIRES` 追加 `usb_ncm_bridge`。

---

## 7. 关键实现细节（代码骨架，供下次参考）

### 7.1 USB 网卡驱动 glue（`usb_ncm_bridge.c`）

```c
typedef struct {
    esp_netif_driver_base_t base;   // 必须第一个字段，netif 驱动基类
    esp_netif_t *esp_netif;
} usb_ncm_glue_t;

// 发送：lwip 要发包到电脑（data 为连续以太网帧）
static esp_err_t usb_ncm_transmit(void *h, void *data, size_t len) {
    // 拷贝到堆上，缓冲生命周期交给 tinyusb_net，发送完成由 free_tx_buffer 释放
    void *frame = malloc(len);
    memcpy(frame, data, len);
    // free_tx_buffer 会 free(frame)
    return tinyusb_net_send_async(frame, len, frame);
}

// 释放收到的缓冲
static void usb_ncm_free_rx_buffer(void *h, void *buffer) { free(buffer); }

// USB 收包回调：tinyusb 的 src 生命周期短，必须拷贝
static esp_err_t usb_ncm_rx_cb(void *buffer, uint16_t len, void *ctx) {
    void *dup = malloc(len);
    memcpy(dup, buffer, len);
    usb_ncm_glue_t *g = (usb_ncm_glue_t *)ctx;
    return esp_netif_receive(g->esp_netif, dup, len, NULL);   // free 交给 driver_free_rx_buffer
}

// attach 后绑定驱动配置
static esp_err_t usb_ncm_post_attach(esp_netif_t *netif, void *args) {
    usb_ncm_glue_t *g = args;
    g->base.netif = netif;
    esp_netif_driver_ifconfig_t drv = {
        .handle = g,
        .transmit = usb_ncm_transmit,
        .driver_free_rx_buffer = usb_ncm_free_rx_buffer,
    };
    esp_netif_set_driver_config(netif, &drv);
    esp_netif_set_mac(netif, g->mac);
    return ESP_OK;
}
```

### 7.2 初始化流程

```c
esp_err_t usb_ncm_bridge_init(const usb_ncm_bridge_config_t *cfg) {
    // 1) tinyusb_net（必须在 tinyusb_driver_install() 之后调用）
    tinyusb_net_config_t net = { .mac_addr=cfg->mac, .on_recv_callback=usb_ncm_rx_cb, ... };
    tinyusb_net_init(&net);

    // 2) 建 netif 并 attach
    usb_ncm_glue_t *glue = calloc(1,sizeof(*glue));
    glue->base.post_attach = usb_ncm_post_attach;
    esp_netif_inherent_config_t base = ESP_NETIF_INHERENT_DEFAULT_ETH();
    base.if_key="USB_NCM"; base.if_desc="usb_ncm";
    esp_netif_config_t cfg2 = ESP_NETIF_DEFAULT_ETH();
    cfg2.base = &base;
    esp_netif_t *usb_netif = esp_netif_new(&cfg2);
    glue->esp_netif = usb_netif;
    esp_netif_attach(usb_netif, glue);

    // 3) 静态 IP + DHCP server（见 4.3）
    // 4) 取 Wi-Fi netif，esp_netif_napt_enable(wifi_netif)
    // 5) 启动配网 httpd（192.168.7.1:80）
}
```

**MAC 地址**：用 `esp_read_mac(mac, ESP_MAC_WIFI_STA)` 读 eFuse 基础 MAC 再置本地管理位，
避免全 0 或与其它设备冲突。也可直接复用 Wi-Fi 的 MAC。

### 7.3 配网页面（`usb_ncm_bridge_web.c`）

- 若 `wifi_cfg_get_httpd()` 返回的有效 server 绑定的是 `INADDR_ANY`，可直接复用，在 `/` 注册配网页；
- 否则**自建一个 httpd** 绑定 `192.168.7.1:80`：

```c
httpd_config_t http_cfg = HTTPD_DEFAULT_CONFIG();
http_cfg.server_port = 80;
httpd_handle_t httpd = httpd_start(&http_cfg);
// 绑定到 USB netif（httpd_register_uri_handler 后，访问 192.168.7.1 即可命中）
```

页面路由：
- `GET /`：返回配网 HTML（含 SSID 扫描结果 + 密码输入）。
- `POST /connect`：解析 `ssid/password` → `wifi_cfg_add_network()` + `wifi_cfg_connect(ssid)` → 返回`{"ok":true,"result":"connecting"}`。
- `GET /status`：`wifi_cfg_get_status()` 返回 JSON（前端轮询状态，连接成功可提示刷新）。

> 配网页要用 `wifi_cfg_scan()` 预填附近 SSID；提交后前端轮询 `/status`，
> 状态变为 `WIFI_STATE_CONNECTED` 即提示已联网（此时可继续访问外网）。

---

## 8. 「未联网自动弹出网页」的如实说明

- **纯 USB 网卡（NCM）插入电脑后，Windows 会自动识别网卡并 DHCP，但不会自动打开浏览器**。
  浏览器的自动弹出依赖系统门户检测（NLA/WISPr、hmmhmm 探测），USB 网卡上极难触发。
- 可靠做法：配网页醒目提示**「请在浏览器输入 http://192.168.7.1」**。电脑拿到 IP 后，网关就是
  192.168.7.1，用户输入即可。
- 可选增强（非必须，供后续考虑）：
  - 让 DHCP 下发网关/DNS 均指向 192.168.7.1（默认即网关），个别系统可能显示"需要登录"提示；
  - 用 mDNS 发布 `http://esp32.local`（若配置了 hostname + mdns）。

---

## 9. 风险与注意事项

1. **必须先用 menuconfig 打开 NCM + IP_FORWARD + NAPT**，否则 `tinyusb_net.h` 整个为空、NAT 无效。
2. **`esp_netif_napt_enable` 只能对一个接口开启**。要对 **Wi-Fi(WAN)** 侧启用，不是 USB 网卡侧。
3. **不要用 `esp_wifi_internal_tx/reg_rxcb`** 做上网桥接（STA 下不通）；这篇文档用 lwip/esp_netif 原生通路。
4. **tinyusb_net 收包必须拷贝**；异步发送的 buffer 生命周期靠 `free_tx_buffer` 释放，否则漏内存。
5. 驱动 glue 的 `base` 必须放在结构体**第一个字段**（`esp_netif_attach` 依赖此偏移）。
6. 顺序：`esp_netif_init()` / `esp_event_loop_create_default()` 须先于 netif 创建（由 wifi_manager 或 wifi_cfg 完成）。
7. **初始化顺序**（由 `main.c` 控制）：
   `usb_composite_init()`（装 tinyusb driver + MSC/CDC）
   → `wifi_manager_init()`（esp_netif_init + Wi-Fi STA + 可选 AP）
   → `usb_ncm_bridge_init()`（tinyusb_net + USB netif + DHCP + NAT + httpd）。
   其中 `tinyusb_net_init` 必须晚于 `tinyusb_driver_install`。
8. NCM 网段（7.x）找不到真实网关时就不会有外网；需先有 `wifi_netif` 拿到 AP 的 IP 才能 NAT。

---

## 10. 分阶段验证（建议按序测试）

1. **识别**：先只做 `tinyusb_net_init` + USB netif + 静态 IP，插上电脑看是否出现「USB 以太网/移动宽带」网卡，`ipconfig` 能否看到 192.168.7.x。
2. **DHCP**：加 DHCP server，确认电脑自动拿到 7.2~7.11。
3. **回环**：电脑 `ping 192.168.7.1`，ESP 能应答（验证 netif glue 收包+ICMP 回环）。
4. **配网页**：起 httpd，浏览器打开 `http://192.168.7.1` 出配网表单。
5. **上网**：Wi-Fi STA 连上真实 AP，开启 IP_FORWARD + NAPT，电脑通过 USB 网卡访问外网验证。

---

## 11. 待办清单（下次动手序号）

- [ ] `idf.py menuconfig` 开 `TINYUSB_NET_MODE_NCM` / `LWIP_IP_FORWARD` / `LWIP_IPV4_NAPT`
- [ ] 新建 `components/usb_ncm_bridge`（CMakeLists / 头文件 / 驱动 glue / 配网 web）
- [ ] `main/CMakeLists.txt` 加 `usb_ncm_bridge`
- [ ] 改 `main.c` 编排：`usb_composite_init` → `wifi_manager_init` → `usb_ncm_bridge_init`
- [ ] 验证：识别 → DHCP → ping 网关 → 配网页 → 上网
