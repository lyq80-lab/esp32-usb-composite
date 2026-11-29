# USB 网卡（NCM）组件 —— 函数调用关系与流程图

> 对应组件：`components/usb_ncm_bridge/`
> 目标芯片 ESP32-S3，ESP-IDF v5.3.5，esp_tinyusb 2.2.1
>
> 本文配套两份文档阅读：
> - 《USB_NCM编译错误与修复日志.md》—— 踩坑与排查过程（**特别是 §10 的 TX 断流根因**）
> - 《USB_NCM网卡实现方案.md》—— 最初的方案设计
>
> 图表使用 Mermaid 语法，VSCode（装 Markdown Preview Mermaid Support 插件）
> 或 GitHub 可直接渲染。

---

## 1. 组件总览

**一句话职责**：把 ESP32-S3 做成一张 USB 网卡（NCM），并当 NAT 路由器，
让插上 OTG 口的电脑通过 ESP 的 Wi-Fi 上网。

**对外效果**：

| 效果 | 说明 |
|---|---|
| 免驱网卡 | 电脑多出一张网卡，自动从 ESP 侧 DHCP 拿到 `192.168.7.x` |
| 配网页面 | 浏览器打开 `http://192.168.7.1` 选 SSID / 输密码 |
| 共享上网 | 配网成功后 ESP 作 NAT 路由器，电脑可经 USB 网卡上网 |

### 1.1 数据通路（最重要的一张图）

采用 **L3 转发 + NAPT**，不做二层桥接（STA 模式下二层桥接不通）。

```
   ┌─────────┐  USB/NCM   ┌──────────────────────────────────────┐
   │  电脑   │◄──────────►│            ESP32-S3                  │
   │192.168.7.2│           │                                      │
   └─────────┘            │  ┌────────────────┐                  │
                          │  │  USB 网卡(LAN) │  192.168.7.1/24  │
                          │  │   esp_netif    │  DHCP 服务器     │
                          │  └───────┬────────┘                  │
                          │          │                           │
                          │      ┌───▼────┐   lwip 协议栈        │
                          │      │  lwip  │   查路由 → 转发      │
                          │      │ + NAPT │   改写源地址         │
                          │      └───┬────┘                      │
                          │          │                           │
                          │  ┌───────▼────────┐                  │
                          │  │ Wi-Fi STA(WAN) │  路由器下发的 IP │
                          │  │   esp_netif    │  ← 默认网卡      │
                          │  └───────┬────────┘                  │
                          └──────────┼───────────────────────────┘
                                     │ Wi-Fi
                                ┌────▼────┐
                                │ 无线路由器│───► Internet
                                └─────────┘
```

**四个角色定位**（理解这点，几乎所有 bug 都能想明白）：

1. **USB 网卡 = LAN 侧**：静态 IP + 跑 DHCP **服务器**（给电脑发地址）
2. **Wi-Fi = WAN 侧**：跑 DHCP **客户端**（从路由器拿地址），并且必须是**默认网卡**
3. **NAPT 开在 LAN 侧**（USB 网卡上），不是 WAN 侧 —— 开反了就不通
4. **转发靠 lwip**：需要 `CONFIG_LWIP_IP_FORWARD` + `CONFIG_LWIP_IPV4_NAPT`

---

## 2. 对外 API（只有 3 个）

头文件：`components/usb_ncm_bridge/include/usb_ncm_bridge.h`

| 函数 | 用途 | 调用时机 |
|---|---|---|
| `usb_ncm_bridge_init(cfg)` | 初始化整个桥接（**核心入口**） | `app_main` 里，且必须在 `usb_core_init()`（装 TinyUSB 驱动）**之后** |
| `usb_ncm_bridge_get_netif()` | 取回 USB 网卡的 `esp_netif` 句柄 | 需要手动配置该网卡时 |
| `usb_ncm_bridge_dump_state()` | 打印运行状态快照（排障用） | Wi-Fi 每次拿到 IP 会自动调一次；也可手动调 |

### 2.1 配置结构体

```c
typedef struct {
    uint8_t mac[6];             // 自定义 MAC；use_custom_mac=false 时忽略
    bool    use_custom_mac;     // true=用 mac[]，false=由 eFuse 自动生成
    bool    enable_dhcp_server; // true=给电脑发 192.168.7.x
    bool    enable_napt;        // true=开 NAT 让电脑上网
} usb_ncm_bridge_config_t;

// 默认：自动生成 MAC + 开 DHCP + 开 NAT
#define USB_NCM_BRIDGE_DEFAULT_CONFIG() ...
```

**典型用法**（`main/main.c`）：

```c
esp_netif_init();              // 0) 协议栈基础设施（幂等，wifi_cfg_init 内部也调）
esp_event_loop_create_default();

usb_storage_init();            // 1) 准备 MSC 存储（创建 LUN，不装驱动）
usb_core_init();               // 2) 装 TinyUSB 驱动，启动枚举（MSC/NCM 共用）
usb_ncm_bridge_init(NULL);     // 3) 注册 NCM + netif/DHCP/NAPT
wifi_manager_init();           // 4) 最后起 Wi-Fi（最慢的一步）
```

**两条顺序约束**（都来自 TinyUSB / esp_tinyusb 的内部行为）：

1. `usb_core_init()` 必须在 `usb_storage_init()` **之后** —— 主机枚举时会来问 MSC
   的容量，LUN 必须已经注册；
2. `usb_core_init()` 必须在 `usb_ncm_bridge_init()` **之前** ——
   `tinyusb_descriptors_set()` 会 `memcpy` 覆盖整个字符串描述符数组，而 NCM 的
   MAC 地址默认是空串，只能在驱动安装**之后**由 `tinyusb_net_init()` 填上。

---

## 3. 内部分层与函数清单

组件内部按职责分为 4 层。**★ = 关键函数**（改代码/排查问题时优先看）。

### 第 1 层：收发桥接（USB ⇄ lwip）

| 函数 | 类型 | 作用 |
|---|---|---|
| ★ `usb_ncm_transmit` | 驱动回调 | **发包出口**。lwip 要往电脑发帧时调到这里。含**发送背压** |
| `usb_ncm_free_tx_buffer` | 回调 | 包处理完后释放堆内存，并递减在飞计数 |
| ★ `usb_ncm_rx_callback` | 回调 | **收包入口**。USB 收到电脑的帧时调到这里 |
| `usb_ncm_free_rx_buffer` | 驱动回调 | lwip 用完接收缓冲后释放 |
| ★ `usb_ncm_post_attach` | 回调 | `esp_netif_attach()` 内部回调，把收发函数和 MAC 绑定给 netif |

### 第 2 层：DHCP 服务器（给电脑发 IP）

| 函数 | 类型 | 作用 |
|---|---|---|
| ★ `usb_ncm_configure_dhcp_server` | 内部 | 配置地址池 + 下发 DNS 开关 + DNS 地址（**调用顺序敏感**） |
| `usb_ncm_set_offered_dns` | 内部 | 设置要下发给电脑的 DNS 地址 |

### 第 3 层：WAN 侧 / NAT / 路由

| 函数 | 类型 | 作用 |
|---|---|---|
| `usb_ncm_get_wifi_netif` | 内部 | 取 Wi-Fi 侧 netif（委托给 `wifi_manager_get_netif()`） |
| ★ `usb_ncm_on_wifi_got_ip` | 事件回调 | Wi-Fi 拿到 IP 后：设默认网卡 + 抄 DNS + 打状态快照 |
| ★ `usb_ncm_enable_napt` | 内部 | 在 LAN 侧开 NAPT，并确保 Wi-Fi 是默认网卡 |

### 第 4 层：对外接口

| 函数 | 作用 |
|---|---|
| `usb_ncm_make_mac` | 由 eFuse 基础 MAC 生成"本地管理"地址的 MAC |
| ★ `usb_ncm_bridge_init` | **总编排**：按 8 个步骤把上面所有东西串起来 |
| `usb_ncm_bridge_get_netif` | 返回 USB 网卡句柄 |
| `usb_ncm_bridge_dump_state` | 打印 LAN/WAN/默认网卡/NAPT/计数 |

---

## 4. 调用关系图

### 4.1 整体调用关系

```mermaid
graph TB
    subgraph APP["应用层 main.c"]
        MAIN["app_main()"]
    end

    subgraph PUB["对外 API"]
        INIT["usb_ncm_bridge_init() ★"]
        GETN["usb_ncm_bridge_get_netif()"]
        DUMP["usb_ncm_bridge_dump_state() ★"]
    end

    subgraph L1["第1层 收发桥接"]
        //ESP32->电脑
        TX["usb_ncm_transmit() ★"]
        TXF["usb_ncm_free_tx_buffer()"]

        //电脑->ESP32
        RX["usb_ncm_rx_callback() ★"]
        RXF["usb_ncm_free_rx_buffer()"]

        //把这函数注册给 esp_netif
        ATTACH["usb_ncm_post_attach() ★"]
    end

    subgraph L2["第2层 DHCP"]
        //开->停->改（包括打开dns）->开
        DHCPS["usb_ncm_configure_dhcp_server() ★"]
        //下发DNS
        DNS["usb_ncm_set_offered_dns()"]
    end

    subgraph L3["第3层 WAN/NAT"]
        //查找WAN口
        GETWIFI["usb_ncm_get_wifi_netif()"]
        //当ESP32 连上路由器、拿到 IP 后：
        1.设置默认网卡为 Wi-Fi
        2.启用 NAPT（把电脑的 IP 伪装成 ESP32 的 Wi-Fi IP）
        3.刷新下发给电脑的 DNS（把上游 DNS 同步给电脑）
        ONIP["usb_ncm_on_wifi_got_ip() ★"]
        //启用 NAPT（数据伪装）
        NAPT["usb_ncm_enable_napt() ★"]
    end

    subgraph L4["第4层 工具"]
        //创建MAC地址
        MAC["usb_ncm_make_mac()"]
    end

    subgraph EXT["外部组件/协议栈"]
        LWIP["lwip 协议栈"]
        TUSB["tinyusb_net / TinyUSB"]
        ESPNETIF["esp_netif"]
        WIFIMGR["wifi_manager"]
        EVT["IP_EVENT 事件循环"]
    end

    MAIN --> INIT
    INIT --> MAC
    INIT --> TUSB
    INIT --> ESPNETIF
    INIT --> ATTACH
    INIT --> DHCPS
    INIT --> NAPT
    INIT --> EVT
    DHCPS --> DNS
    NAPT --> GETWIFI
    ONIP --> GETWIFI
    ONIP --> DUMP
    GETWIFI --> WIFIMGR

    LWIP -->|"发包"| TX
    TX -->|"背压通过则入队"| TUSB
    TUSB -.->|"回调释放"| TXF
    TUSB -->|"收包"| RX
    RX -->|"esp_netif_receive"| LWIP
    LWIP -.->|"用完释放"| RXF
    ESPNETIF -.->|"attach 时回调"| ATTACH
    EVT -->|"STA_GOT_IP"| ONIP

    style INIT fill:#ffe4b5,stroke:#d2691e,stroke-width:2px
    style TX fill:#ffcccc,stroke:#cc0000,stroke-width:2px
    style RX fill:#ccffcc,stroke:#009900,stroke-width:2px
    style DUMP fill:#e6e6fa,stroke:#6666cc
    style ONIP fill:#fff2cc,stroke:#cc9900
    style NAPT fill:#fff2cc,stroke:#cc9900
    style DHCPS fill:#fff2cc,stroke:#cc9900
    style ATTACH fill:#fff2cc,stroke:#cc9900
```

### 4.2 回调注册关系（谁调用我们）

```mermaid
graph LR
    subgraph REG["注册点"]
        R1["tinyusb_net_config_t<br/>.on_recv_callback"]
        R2["tinyusb_net_config_t<br/>.free_tx_buffer"]
        R3["esp_netif_driver_ifconfig_t<br/>.transmit"]
        R4["esp_netif_driver_ifconfig_t<br/>.driver_free_rx_buffer"]
        R5["esp_netif_driver_base_t<br/>.post_attach"]
        R6["esp_event_handler_register<br/>IP_EVENT_STA_GOT_IP"]
    end

    R1 --> F1["usb_ncm_rx_callback()"]
    R2 --> F2["usb_ncm_free_tx_buffer()"]
    R3 --> F3["usb_ncm_transmit()"]
    R4 --> F4["usb_ncm_free_rx_buffer()"]
    R5 --> F5["usb_ncm_post_attach()"]
    R6 --> F6["usb_ncm_on_wifi_got_ip()"]

    style F3 fill:#ffcccc,stroke:#cc0000
    style F1 fill:#ccffcc,stroke:#009900
```

> **读懂这张图**：组件大量使用**回调**，`init` 只是"登记"，真正的业务发生在
> 别人调我们的时候。所以排查问题时，**先确认回调有没有被调用**（加计数或日志），
> 而不是盯着 `init`。

---

## 5. 流程图

### 5.1 初始化流程（`usb_ncm_bridge_init`）

```mermaid
flowchart TD
    A([进入 init]) --> A0["esp_log_level_set<br/>抑制 tusb_net 背压日志"]
    A0 --> B{"s_glue 已存在?"}
    B -->|是| B1["返回 ESP_ERR_INVALID_STATE<br/>（重复初始化）"]
    B -->|否| C["① calloc glue 对象<br/>生成/拷贝 MAC"]
    C --> C1{"分配成功?"}
    C1 -->|否| C2["返回 ESP_ERR_NO_MEM"]
    C1 -->|是| D["② tinyusb_net_init()<br/>注册收包/释放回调"]
    D --> D1{"成功?"}
    D1 -->|否| D2["free(glue) 返回<br/>← 常见原因：驱动未装 / NCM 未开"]
    D1 -->|是| E["③ esp_netif_new()<br/>静态IP 192.168.7.1/24<br/>flags=DHCP_SERVER+AUTOUP<br/>route_prio=10"]
    E --> E1{"成功?"}
    E1 -->|否| E2["tinyusb_net_deinit + free"]
    E1 -->|是| F["④ esp_netif_attach()<br/>内部回调 post_attach<br/>绑定 transmit/MAC"]
    F --> F1{"成功?"}
    F1 -->|否| F2["销毁 netif + deinit + free"]
    F1 -->|是| G["⑤ esp_netif_action_start()<br/>netif UP，DHCP服务器自动启动"]
    G --> H["⑥ 配置 DHCP 服务器<br/>停→改地址池/DNS→启"]
    H --> I["⑦ 注册 IP_EVENT_STA_GOT_IP<br/>监听 Wi-Fi 上线"]
    I --> J["⑧ enable_napt()<br/>在 LAN 侧开 NAPT"]
    J --> K([返回 ESP_OK])

    style A0 fill:#e6e6fa
    style D fill:#ffe4b5
    style F fill:#ffe4b5
    style H fill:#ffe4b5
    style J fill:#ffe4b5
```

**⚠️ 步骤 ⑤ 和 ⑥ 的顺序是踩过坑的**：`esp_netif->dhcps` 句柄是在
`action_start` **内部**才由 `dhcps_new()` 创建的。在它之前调任何 `dhcps` API
都会返回 `ESP_ERR_ESP_NETIF_IF_NOT_READY`。

### 5.2 发包流程（ESP → PC，即 TX）

```mermaid
flowchart TD
    A(["lwip 要往电脑发帧<br/>（运行在 lwip 任务）"]) --> B["usb_ncm_transmit(h, data, len)"]
    B --> B1{"data 为空或 len=0?"}
    B1 -->|是| B2["返回 ESP_ERR_INVALID_ARG"]
    B1 -->|否| C["s_tx_pkts++"]
    C --> D{"★背压检查<br/>在飞包数 >= 8 ?"}
    D -->|是| D1["s_tx_drop++<br/>返回 ESP_ERR_NO_MEM<br/>（主动丢包，让 TCP 重传）"]
    D -->|否| E["malloc(len) 拷贝帧<br/>← 必须拷贝！lwip 返回后即回收"]
    E --> E1{"分配成功?"}
    E1 -->|否| E2["返回 ESP_ERR_NO_MEM"]
    E1 -->|是| F["在飞计数 +1（原子）"]
    F --> G["tinyusb_net_send_async(frame, len, frame)"]
    G --> G1{"入队成功?"}
    G1 -->|否| G2["在飞计数 -1<br/>s_tx_fail++<br/>free(frame)"]
    G1 -->|是| H(["包交给 tinyusb_net<br/>所有权转移"])

    H --> I(["tinyusb 任务里执行 do_send_async<br/>（TinyUSB 内部）"])
    I --> J{"tud_network_can_xmit(len)?"}
    J -->|true| K["tud_network_xmit()<br/>拷进 NTB"]
    J -->|false| L["丢弃 + 打 dropping 日志<br/>（已在上层静音）"]
    K --> M["回调 usb_ncm_free_tx_buffer()<br/>在飞计数 -1，free(frame)"]
    L --> M

    style D fill:#ffcccc,stroke:#cc0000,stroke-width:2px
    style D1 fill:#ffcccc,stroke:#cc0000
    style E fill:#ffe4b5
    style L fill:#ffdddd
```

> **背压（★）存在的理由**：`tinyusb_net_send_async()` 内部是 `usbd_defer_func()`，
> 它和 USB 中断事件**共用同一个 16 槽事件队列**。NCM 堵住时，lwip 会因 TCP 重传
> 持续调用这里，把队列灌满 → 中断的「传输完成」事件被丢弃 → NTB 永久泄漏。
> 详见《USB_NCM编译错误与修复日志.md》§10。

### 5.3 收包流程（PC → ESP，即 RX）

```mermaid
flowchart TD
    A(["USB 收到电脑发来的以太网帧<br/>（运行在 USB 任务）"]) --> B["tud_network_recv_cb()<br/>（TinyUSB 内部）"]
    B --> C["usb_ncm_rx_callback(buffer, len, ctx)"]
    C --> C1{"glue/netif 有效且 len>0?"}
    C1 -->|否| C2["返回 ESP_ERR_INVALID_ARG"]
    C1 -->|是| D["malloc(len) 并 memcpy<br/>← 必须拷贝！返回后 src 立即失效"]
    D --> D1{"分配成功?"}
    D1 -->|否| D2["返回 ESP_ERR_NO_MEM"]
    D1 -->|是| E["s_rx_pkts++"]
    E --> F["esp_netif_receive(netif, frame, len)"]
    F --> G{"成功?"}
    G -->|否| G1["s_rx_fail++<br/>free(frame)"]
    G -->|是| H(["交给 lwip<br/>解析 / 转发 / 或本机处理"])
    H --> I["lwip 用完 → 回调<br/>usb_ncm_free_rx_buffer() → free"]
    B -.->|"紧接着"| J["tud_network_recv_renew()<br/>复用接收缓冲"]

    style D fill:#ffe4b5
```

> **两个"必须拷贝"**：RX 和 TX 都要 `malloc + memcpy`。原因是上游
> （TinyUSB 的 recv 缓冲 / lwip 的 pbuf）在回调返回后**立即回收**，
> 直接把指针交出去会造成数据竞争和野指针。

### 5.4 Wi-Fi 上线流程（NAPT / 路由 / DNS 就绪）

```mermaid
flowchart TD
    A(["Wi-Fi 连上路由器并拿到 IP"]) --> B["IP_EVENT_STA_GOT_IP 事件"]
    B --> C["usb_ncm_on_wifi_got_ip()"]
    C --> D{"wifi netif 和<br/>USB netif 都有效?"}
    D -->|否| D1["直接返回"]
    D -->|是| E["★ 把 Wi-Fi 设为默认网卡<br/>esp_netif_set_default_netif()"]
    E --> F["读 Wi-Fi 的 DNS"]
    F --> G{"DNS 有效?"}
    G -->|是| H["抄给 USB 侧 DHCP 服务器<br/>电脑才能解析域名"]
    G -->|否| I["跳过，保留兜底 DNS 8.8.8.8"]
    H --> J["打一次状态快照<br/>usb_ncm_bridge_dump_state()"]
    I --> J
    J --> K(["转发链路就绪：<br/>电脑可经 USB 网卡上网"])

    L(["init 阶段（Wi-Fi 可能还没起来）"]) --> M["usb_ncm_enable_napt()"]
    M --> N{"wifi netif 存在?"}
    N -->|是| O["先设为默认网卡"]
    N -->|否| P["跳过，等 on_wifi_got_ip 补"]
    O --> Q["esp_netif_napt_enable(USB网卡)<br/>★ 开在 LAN 侧"]
    P --> Q
    Q --> R{"成功?"}
    R -->|否| R1["报错：检查 IP_FORWARD / IPV4_NAPT"]
    R -->|是| S(["NAPT 已开启"])

    style E fill:#ffcccc,stroke:#cc0000,stroke-width:2px
    style Q fill:#ffcccc,stroke:#cc0000,stroke-width:2px
```

**★ 默认网卡为什么必须是 Wi-Fi**：目的地址不在任何直连网段的包
（如 `8.8.8.8`）由默认网卡送出。若默认网卡被设成 USB 网卡自己，
lwip 的 `ip4_forward()` 会命中防环规则"不要把包从入口网卡再发回去"而
**静默丢弃** —— 表现为 ping 通网关、外网全超时，**且串口没有任何报错**。

---

## 6. 关键状态变量

| 变量 | 类型 | 含义 / 排查价值 |
|---|---|---|
| `s_glue` | `usb_ncm_glue_t *` | 驱动胶水对象；**非 NULL 即表示已初始化** |
| `s_usb_netif` | `esp_netif_t *` | USB 网卡（LAN）句柄 |
| `s_tx_inflight` | `volatile int32_t` | **在飞包数**（原子操作）。正常 1~2；**长期贴上限 8 = NCM 一直堵** |
| `s_tx_drop` | `volatile uint32_t` | 被背压主动丢的包数。**持续增长 = NCM 侧持续堵塞** |
| `s_tx_fail` | `volatile uint32_t` | 未能入队（USB 未挂载 / 内存不足） |
| `s_rx_pkts` / `s_rx_fail` | `volatile uint32_t` | PC→ESP 收包数 / 交给 lwip 失败数 |
| `s_napt_ret` | `esp_err_t` | NAPT 开启的返回值，供 dump 显示 |

> `s_tx_inflight` **必须用原子操作**：`transmit` 跑在 lwip 任务、
> `free_tx_buffer` 跑在 USB 任务。一旦算错，背压要么失效要么永久卡死。

---

## 7. 排障速查表

**第一步永远是**：看 Wi-Fi 连上时自动打印的那份状态快照。

```
========== USB 网卡运行状态 ==========
LAN  USB_NCM      ip=192.168.7.1 up=1 link=1 napt=1
WAN  WIFI_STA_DEF ip=192.168.x.y up=1 link=1
默认网卡: WIFI_STA_DEF
NAPT 开启返回值: ESP_OK
计数: PC→ESP N(失败 N), ESP→PC N(入队失败 N)
发送在飞 x/8, 背压丢弃 N
======================================
```

| 症状 | 先看 | 可能原因 |
|---|---|---|
| 电脑拿不到 IP | LAN 的 `ip`/`up` | DHCP 服务器没起来；地址池配置失败 |
| 能 ping 通网关，**上不了外网** | **默认网卡** 是否为 `WIFI_STA_DEF` | 默认网卡被设成 USB 网卡 → 防环规则静默丢包 |
| 同上 | **`napt=1`？NAPT 返回值？** | NAPT 没生效 → 转发出去的包源地址仍是 192.168.7.2 |
| 同上 | WAN 的 `ip`/`link` | Wi-Fi 没连上 / 没拿到 IP |
| `发送在飞` 长期贴 8、`背压丢弃` 持续增长 | — | NCM 侧持续堵塞（USB FS 带宽瓶颈），属正常背压，TCP 会重传兜底 |
| 串口刷 `queue_event ... ASSERT FAILED` | — | **TinyUSB 事件队列溢出 → NTB 泄漏**，见日志文档 §10 |
| 域名解析失败但 IP 能通 | DHCP 下发的 DNS | Wi-Fi 侧 DNS 没抄过来，仍是兜底 8.8.8.8 |

**排查用的开关**（都在 `usb_ncm_bridge.c`）：

| 想做什么 | 改哪里 |
|---|---|
| 重新看到 NCM 丢包日志 | `esp_log_level_set("tusb_net", ESP_LOG_WARN)` |
| 看 NCM 内部详细流程 | `sdkconfig` 里 `CONFIG_TINYUSB_DEBUG_LEVEL` 提到 3（**注意**：会在中断里输出，可能加剧丢事件） |
| 调整背压阈值 | `USB_NCM_TX_INFLIGHT_MAX`（默认 8） |
| 加大发送缓冲 | `sdkconfig` 的 `CONFIG_TINYUSB_NCM_IN_NTB_BUFF_MAX_SIZE`（当前 6400，上限 10240） |

---

## 8. 依赖关系（CMake）

```mermaid
graph LR
    CORE["usb_core<br/>只装 TinyUSB 驱动"] -->|REQUIRES| TINYUSB["esp_tinyusb"]
    STORAGE["usb_storage<br/>只管 MSC"] -->|REQUIRES| TINYUSB
    USB_NCM["usb_ncm_bridge<br/>只管 NCM"] -->|REQUIRES| ESP_NETIF["esp_netif"]
    USB_NCM -->|REQUIRES| TINYUSB
    USB_NCM -->|REQUIRES| LWIP["lwip"]
    USB_NCM -.->|PRIV_REQUIRES| EV["esp_event"]
    USB_NCM -.->|PRIV_REQUIRES| HW["esp_hw_support"]
    USB_NCM -.->|PRIV_REQUIRES| WM["wifi_manager"]
    WM["wifi_manager"] -->|REQUIRES| ESP_WIFI["esp_wifi"]
    WM -.->|PRIV| WCFG["thorrak/esp_wifi_config"]
    MAIN["main"] --> CORE
    MAIN --> STORAGE
    MAIN --> USB_NCM
    MAIN --> WM

    style CORE fill:#d4edda,stroke:#28a745,stroke-width:2px
    style USB_NCM fill:#ffe4b5,stroke:#d2691e,stroke-width:2px
    style WM fill:#e6e6fa
```

> **职责边界**：`usb_core` 只做 `tinyusb_driver_install()`；`usb_storage` 只准备
> MSC 的 LUN；`usb_ncm_bridge` 只处理 NCM。三者通过 `main` 里的调用顺序组合，
> 而不是在组件内部互相依赖。

**注意 `wifi_manager` 是 PRIV_REQUIRES**：只有 `.c` 用它
（调 `wifi_manager_get_netif()` 拿 WAN 侧 netif），公开头文件不暴露。

---

## 附：函数速查（按调用顺序）

| 顺序 | 函数 | 触发者 | 一句话 |
|---|---|---|---|
| 0 | `usb_storage_init` | `app_main` | 准备 MSC 存储（创建 LUN，不装驱动） |
| 0.5 | `usb_core_init` | `app_main` | 安装 TinyUSB 驱动（MSC/NCM 共用） |
| 1 | `usb_ncm_bridge_init` | `app_main` | NCM 总编排，8 步 |
| 2 | `usb_ncm_make_mac` | init | 生成 MAC |
| 3 | `usb_ncm_post_attach` | `esp_netif_attach` 回调 | 绑定 transmit/MAC |
| 4 | `usb_ncm_configure_dhcp_server` | init | 地址池 + DNS |
| 5 | `usb_ncm_set_offered_dns` | 上者调用 | 设下发 DNS |
| 6 | `usb_ncm_enable_napt` | init | LAN 侧开 NAPT |
| 7 | `usb_ncm_get_wifi_netif` | NAPT / IP事件 | 取 WAN netif |
| 8 | `usb_ncm_on_wifi_got_ip` | 事件回调 | 设默认网卡 + 抄 DNS |
| 9 | `usb_ncm_rx_callback` | USB 收到帧 | **收包入口** |
| 10 | `usb_ncm_free_rx_buffer` | lwip 用完 | 释放收包缓冲 |
| 11 | `usb_ncm_transmit` | lwip 要发帧 | **发包出口**（含背压） |
| 12 | `usb_ncm_free_tx_buffer` | tinyusb_net | 释放发送缓冲 + 递减在飞 |
| 13 | `usb_ncm_bridge_dump_state` | Wi-Fi 上线 / 手动 | 状态快照 |
| 14 | `usb_ncm_bridge_get_netif` | 应用 | 返回 netif 句柄 |
