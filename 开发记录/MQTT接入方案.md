# MQTT 接入方案（ESP32-S3 / sample_project）

> 目标：在现有 Wi-Fi 配网（thorrak/esp_wifi_config）+ USB 网卡（NCM/NAT）基础上，
> 增加「设备状态上报 + 远程控制 + 断线自恢复」的 MQTT 通道。
> 约束：内部 RAM 余量只有 KB 级；LVGL、音频播放、录音、TinyUSB 都不允许被阻塞。

---

## 0. 先明确边界

**做**
- 单实例 MQTT 客户端，连局域网/公网 broker（明文 1883 起步，TLS 作为第二阶段）
- 上报：设备状态快照、事件流、周期遥测（温湿度、RSSI、堆余量）
- 控制：播放/停止/音量/输出切换、录音开始/停止、文件删除、重启
- 命令回执（ack）、遗嘱（LWT）、断线自动重连
- 配置来源三档：NVS 持久化 + 配网 Web 页 `/api/mqtt` + UART 调试命令

**暂时不做**
- 云厂商物模型（阿里云/腾讯云 IoT）——先按通用 topic 设计，需要时再加适配层
- 远程 OTA —— **当前 `partitions.csv` 只有 `factory` 3MB，没有 ota_0/ota_1 槽，做不了 A/B 升级**，
  要等确定 OTA 需求后重新规划分区（见 §11）
- 消息持久化到 flash（断网期间的事件直接丢弃，恢复后补发状态快照即可）

---

## 1. 选型：用 IDF 自带的 esp-mqtt

| 候选 | 结论 | 理由 |
|---|---|---|
| **esp-mqtt（IDF 5.3.5 自带）** | ✅ 采用 | 3.1.1 协议、TLS/WebSocket、outbox 队列、自动重连、事件回调齐全；`CONFIG_MQTT_PROTOCOL_311=y` 已经打开；客户端任务栈 6KB、收发缓冲 1KB，体积可控 |
| 裸写 lwip socket | ❌ | QoS1 重发、keepalive、分包、重连全要自己写，约 1500 行，收益为零 |
| 云厂商 SDK | ❌（现在） | 绑定单一平台，签名/证书/TLS 依赖重；设备侧只认 topic，云端适配放服务端更划算 |
| esp-mqtt + 自建 broker（Mosquitto） | ✅ 推荐配套 | 一个 docker 容器解决，本地零成本 |

**协议参数**

| 参数 | 取值 | 说明 |
|---|---|---|
| 协议版本 | MQTT 3.1.1 | 兼容性最好，不需要 5.0 的特性 |
| client_id | `esp32s3-<mac 后 6 位十六进制>` | 唯一，也是 topic 里的设备 id |
| keepalive | 60 s | 局域网 30~60 都可，60 更省电 |
| clean_session | 1 | 不做离线消息堆积（设备端没地方存） |
| 上报 QoS | 1（state/event）/ 0（telemetry） | 遥测丢一帧无所谓，状态必须到 |
| 订阅 QoS | 1 | 命令不能丢 |
| 收发缓冲 | 1024 B（默认） | 报文上限按 512 B 设计，留余量 |
| outbox | 8 条以内 | 默认 20 条会多占内部堆 |
| 重连 | 5 s 起，指数退避到 60 s | 见 §8 |

---

## 2. 组件结构

新增 `components/mqtt_link/`，与现有 `net_bridge` 平级，不侵入它：

```text
components/mqtt_link/
├── CMakeLists.txt
├── README.md
├── include/
│   └── mqtt_link.h          # 对外唯一入口
└── src/
    ├── mqtt_link.c          # 客户端生命周期、事件回调、worker 任务
    ├── mqtt_session.c       # 连接/重连状态机 + WiFi 事件联动
    ├── mqtt_cmd.c           # 命令解析、白名单校验、执行、ack
    ├── mqtt_report.c        # JSON 组装（state / event / telemetry）
    └── mqtt_cfg.c           # NVS 读写 + 参数校验 + Web/UART 改配置
```

依赖：

```cmake
idf_component_register(
    SRCS "src/mqtt_link.c" "src/mqtt_session.c" "src/mqtt_cmd.c"
         "src/mqtt_report.c" "src/mqtt_cfg.c"
    INCLUDE_DIRS "include"
    REQUIRES
        mqtt            # esp-mqtt
        json            # cJSON
        nvs_flash
        esp_event
        esp_netif
        esp_wifi        # 读 RSSI
        MP3             # 播放控制
        recoder         # 录音控制
    PRIV_REQUIRES
        temp_humi       # 温湿度（传感器任务当前停用，读到 NULL 就上报 null）
)
```

**为什么不把 MQTT 塞进 `net_bridge`**：`net_bridge` 现在只负责"让电脑能上网"，
是一条自洽的链路；MQTT 属于应用层，跟音频、UI 的耦合远比跟 NAT 的耦合紧密。
分开放，将来换 broker 或加云平台适配都不用碰网络桥接代码。

---

## 3. 主题与报文契约

### 3.1 命名规则

```text
<prefix>/<device_id>/<channel>
默认 prefix = mcn        可配置，方便多套设备共用 broker
device_id   = esp32s3-a1b2c3   （Wi-Fi STA MAC 后 3 字节，可 NVS 覆盖）
```

### 3.2 主题表

| 主题 | 方向 | QoS | retain | 频率 | 用途 |
|---|---|---|---|---|---|
| `mcn/<dev>/state` | ↑ | 1 | **是** | 变化时 + 每 5 min | 完整状态快照，新订阅者立刻拿到 |
| `mcn/<dev>/event` | ↑ | 1 | 否 | 事件驱动 | 录音/播放/错误流水 |
| `mcn/<dev>/telemetry` | ↑ | 0 | 否 | 30 s（可配，0=关） | 温度、湿度、RSSI、堆余量、运行时长 |
| `mcn/<dev>/status` | ↑ | 1 | **是** | 连接/遗嘱 | `{"online":true/false}`，LWT 靠它判离线 |
| `mcn/<dev>/cmd` | ↓ | 1 | 否 | 随时 | 命令下发 |
| `mcn/<dev>/cmd/ack` | ↑ | 1 | 否 | 每条命令 | 执行结果回执 |
| `mcn/<dev>/cfg` | ↓ | 1 | 是 | 少 | 远程改参数（音量、遥测间隔），可选 |

多设备统一控制：可选加 `mcn/all/cmd` 广播订阅（只在确实需要时开）。

### 3.3 报文示例

**state**（连接成功后立即发布，retain=1）

```json
{
  "online": true,
  "fw": "0.3.0",
  "ip": "192.168.1.23",
  "ssid": "home-2g",
  "rssi": -58,
  "uptime": 3612,
  "fs": {"mounted": true, "free_kb": 48213},
  "player": {"state": "playing", "file": "MUSIC/a.mp3",
             "pos_ms": 12000, "dur_ms": 183000, "vol": 18, "out": "speaker"},
  "rec": {"state": "idle", "file": "REC00003.mp3", "progress": 0},
  "sensor": {"t": null, "h": null},
  "sys": {"heap_int": 8420, "heap_int_min": 6104, "heap_psram": 7213568}
}
```

**event**

```json
{"ts": 1731234567, "type": "rec.stop",  "file": "REC00004.mp3", "dur_ms": 41235}
{"ts": 1731234590, "type": "play.start","file": "MUSIC/a.mp3"}
{"ts": 1731234700, "type": "error",     "code": "udisk_unmounted"}
```

**telemetry**（QoS0，30 s 一条，约 120 B）

```json
{"ts":1731234600,"t":26.4,"h":58,"rssi":-58,"heap_int":8402,"heap_int_min":6104}
```
> `ts` 由设备发：需要先跑 **SNTP**（见 §6.4）。没同步前发 `"ts": null`，服务器按接收时间补。

**cmd / ack**

```json
{"id": 17, "cmd": "play",  "path": "MUSIC/a.mp3"}
{"id": 18, "cmd": "vol",   "value": 20}
{"id": 19, "cmd": "record.start"}
{"id": 20, "cmd": "reboot", "delay_ms": 1000}

{"id": 17, "ok": true}
{"id": 18, "ok": false, "err": "out_of_range"}
```

### 3.4 命令白名单

| cmd | 参数 | 执行动作 | 常见失败原因 |
|---|---|---|---|
| `play` | `path`（相对 `/udisk`） | `mp3_player_play_file()` 放进独立任务，不阻塞 worker | 播放中 / 音乐页占用 TF 卡 / 文件不存在 |
| `stop` | — | `mp3_player_stop()` | — |
| `vol` | `value` 0~33 | `mp3_player_set_volume()` | 越界 |
| `out` | `speaker` \| `headphone` | `mp3_player_set_output()` | 非法值 |
| `record.start` | — | `recoder_start()` | 正在播放 / 已在录音 / 卡未挂载 |
| `record.stop` | — | `recoder_stop()` | 未在录音 |
| `rec.delete` | `path` | `remove()` + 刷新列表 | 不存在 |
| `state` | — | 立即回发 state 快照 | — |
| `reboot` | `delay_ms` ≤ 5000 | `esp_restart()` | — |

**校验规则**：payload ≤ 512 B、必须是 JSON、`cmd` 必须在白名单、`id` 必填（缺 id 不回执只记日志）。
`play` 的 `path` 必须 `/udisk/` 开头且不含 `..`，防止越权读文件。

**和现有代码的两处硬冲突，必须先判断**：
1. `play` 要复用 `uart_cmd.c:84` 那条 `ui_in_music_screen()` 检查（音乐页持有 TF 卡 APP 挂载权，此时再开播放会把挂载点切乱）。
2. `record.start` 要复用 `recoder_start()` 里的 `mp3_player_is_playing()` 检查——不要在外面再判一遍，避免竞态。

---

## 4. 线程模型

```text
             ┌──────────────┐        enqueue(cmd)       ┌──────────────────┐
  broker ───►│ esp-mqtt 任务 │ ────────────────────────► │  mqtt worker     │
             │ prio 5, 6KB   │                           │ prio 3, 4KB      │
             │ 只解析+入队   │ ◄──────── ack/state ───── │ 串行执行命令     │
             └──────────────┘                           │ 定时上报/事件    │
                    ▲                                     └────────┬─────────┘
                    │ esp_mqtt_client_enqueue（非阻塞）           │ 调 MP3/recoder
                    └──────────────────────────────────────────────┘
   LVGL / UI / UART / 按键  ──► mqtt_link_post_event() / post_state()  ──► worker
                                （只写队列，绝不 publish）
```

**四条铁律**
1. **esp-mqtt 回调里只做两件事**：`cJSON_Parse` + 入队。绝不调用 `mp3_player_play_file()`（阻塞到播放结束）、绝不碰 LVGL。
2. **不在 LVGL 任务里 publish**。`esp_mqtt_client_publish()` 在 outbox 满时会阻塞到 `network.timeout_ms`（默认 10 s），直接表现为界面卡死。一律走 `esp_mqtt_client_enqueue()`（入队即返回）。
3. **不在 `esp_timer` 回调里 publish**。esp_timer 服务任务被堵住会连带影响系统定时器。定时上报用 worker 任务里的 `xTaskNotifyWait` 超时实现。
4. **worker 只用一个任务**：命令执行 + 定时上报 + 事件上报共用（优先级 3，栈 4 KB），比拆三个任务省 8 KB 栈。

优先级排布（对齐现有约定）：TinyUSB 7 / recoder 录音阶段 8 / LVGL 6 / **esp-mqtt 5** / mp3 播放 8 / **worker 3**。
mqtt 任务低于 LVGL，网络抖动不会抢 UI 的 CPU。

---

## 5. 配置与持久化

### 5.1 NVS（namespace `mqtt`）

| 键 | 类型 | 默认 | 说明 |
|---|---|---|---|
| `en` | u8 | 0 | 总开关，默认关（避免首次启动连不上刷日志） |
| `uri` | str | `mqtt://192.168.1.10:1883` | 完整 URI，含端口 |
| `user` | str | "" | 用户名 |
| `pass` | str | "" | 密码 |
| `prefix` | str | `mcn` | 主题前缀 |
| `devid` | str | "" | 空则用 MAC 生成 |
| `interval` | u16 | 30 | 遥测间隔秒，0=关 |

### 5.2 启动时序（插进 `main.c`）

```c
usb_storage_init();
usb_core_init();
usb_ncm_bridge_init(NULL);
wifi_manager_init();          // 内部：nvs → esp_bus → wifi_cfg_init
mqtt_link_init();             // 新增：读 NVS，创建 client（先不 start）
// ... 音频 / LVGL / UI / 任务
```

`mqtt_link_init()` 只创建客户端并注册事件，**不立即连接**——连接由 Wi-Fi 的 `IP_EVENT_STA_GOT_IP` 触发。
这样"没配网"和"没配 broker"两条路径都不会产生无意义的重连。

### 5.3 Web 配置

复用 `wifi_cfg_get_httpd()` 已经起好的 80 端口服务器（`关键函数使用说明.txt` §五）：

| 路由 | 方法 | 作用 |
|---|---|---|
| `/api/mqtt` | GET | 返回当前配置（密码打码）+ 连接状态 |
| `/api/mqtt` | POST | 保存到 NVS 后重建客户端 |

> 注意：不要注册 `/`，会被 esp_wifi_config 自带的页面顶掉（先注册者优先，见文档 §五）。

### 5.4 UART 调试命令（沿用 `uart_cmd.c` 的风格）

```text
MQTTSTATUS                     # 状态、broker、收发包计数
MQTTSET uri=mqtt://192.168.1.10:1883
MQTTON / MQTTOFF
MQTTPUB <topic> <payload>      # 手工发一条，验证 broker 侧
```

调试期这几条命令比反复烧录省事得多，建议 M0 就一起实现。

---

## 6. 内存预算（本方案最关键的一节）

### 6.1 新增开销（全部落在内部 RAM）

| 项 | 内部 RAM | 依据 |
|---|---|---|
| esp-mqtt 任务栈 | 6 144 B | `CONFIG_MQTT_TASK_STACK_SIZE` 默认 |
| 收发缓冲 | 2 048 B | 各 1 KB |
| client 结构 + outbox(8) | ~1–2 KB | 每条 QoS1 记账 |
| lwip socket + TCP 收发缓冲 | ~2.5 KB | `TCP_SND_BUF_DEFAULT=5760` 按需分配 |
| worker 任务栈 | 4 096 B | 命令 + JSON 组装 |
| 命令队列（指针队列，深度 4） | ~64 B | payload 放 PSRAM |
| **小计** | **≈ 15–16 KB** | |

### 6.2 现状余量

`build/sample_project.map` 里 `_heap_start = 0x3fcca518`、dram0 段尾 `0x3fcDB700`，
链接后只剩 **4.5 KB** 量级；项目自己的注释写的是"WiFi/LVGL/USB 全开后约 12 KB"。
**结论：不动内存配置，MQTT 一定起不来**（表现为 `mqtt_client: Error create mqtt task`、
或 TLS 握手时 `mbedtls_ssl_setup` 失败）。

### 6.3 腾内存清单（按性价比排序）

| # | 配置项 | 现值 | 建议 | 释放 | 代价 |
|---|---|---|---|---|---|
| 1 | `CONFIG_LV_MEM_SIZE_KILOBYTES` | 64 | 改 `CONFIG_LV_MEM_CUSTOM=y` + `lv_mem_alloc` 走 `heap_caps_malloc(PSRAM)` | **+64 KB** | UI 内存分配变慢（PSRAM 写比内部慢），实测掉帧 <2 帧 |
| 2 | `CONFIG_ESP_WIFI_DYNAMIC_RX/TX_BUFFER_NUM` | 32 / 32 | 16 / 16 | +~25 KB（按需分配，峰值受益） | USB 网卡大流量转发吞吐下降；MQTT 场景无感 |
| 3 | `CONFIG_ESP_WIFI_STATIC_RX_BUFFER_NUM` | 10 | 6 | +6.4 KB | 抗突发能力下降 |
| 4 | `CONFIG_MBEDTLS_SSL_IN_CONTENT_LEN` | 16384 | **4096** | +12 KB/TLS 连接 | MQTT 报文 ≤512 B，4096 绰绰有余 |
| 5 | `CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC` | 内部 | `=y`（PSRAM） | TLS 上下文移出内部 | 握手慢 2~3 倍（只发生在建连时） |
| 6 | `CONFIG_ESP_TASK_WDT` 喂狗任务 | 开 | 保持 | — | — |

> 第 1 项是"一键 +64 KB"，但会动 UI 的分配器，建议先做 2/3/4 把 MQTT 跑通，
> 真到要上 TLS 再动第 1 项。改完必须重新生成 `sdkconfig`（见 `sdkconfig.defaults` 末尾的说明）。

### 6.4 时间基准（TLS 的前置条件）

- 设备没有 RTC 电池，掉电后时间归零；`mbedtls` 校验证书有效期需要正确时间。
- **先做 SNTP**（`esp_sntp` + `pool.ntp.org`，约 2 KB 代码），拿到时间后再开启 TLS，
  否则必然报 `certificate is not yet valid`。
- 顺便让上报的 `ts` 有意义。

### 6.5 监控

telemetry 里带上 `heap_caps_get_free_size(MALLOC_CAP_INTERNAL)` 和
`heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL)`；后者是**历史最低水位**，
判断"会不会 OOM"看它，不看瞬时值。M0 阶段先连续跑 1 小时压测再进 M1。

---

## 7. 与现有代码的改动点

| 文件 | 改动 | 原因 |
|---|---|---|
| `main/main.c` | `wifi_manager_init()` 后加 `mqtt_link_init()` | 连接依赖 WiFi 就绪 |
| `main/CMakeLists.txt` | `REQUIRES` 加 `mqtt_link` | 组件依赖 |
| `components/net_bridge/wifi_manager.c` | `s_connected_cb` 单槽位 → 长度 4 的数组；保留原 API 并新增 `wifi_manager_add_connected_cb()` | **当前后注册会覆盖前一个**，MQTT 接进来会把别人的回调顶掉（隐藏 bug） |
| `components/LCD/ui.c` | 设置页加第 4 行只读状态：`MQTT: 已连接/未连接/关闭` | 现场排查不用连串口 |
| `components/uart_cmd/uart_cmd.c` | 加 4 条 `MQTT*` 命令 | 调试效率 |
| `partitions.csv` | **不动** | 见 §11 OTA 说明 |

`ui.c` 的改动要遵守它自己的线程模型：UI 只读 `mqtt_link_get_status()` 的原子变量，
不要在 LVGL 线程里调用任何网络 API。

---

## 8. 可靠性设计

| 场景 | 处理 |
|---|---|
| 开机没配 Wi-Fi | 不连接，日志打一次 `mqtt: no wifi, idle`，不重试 |
| Wi-Fi 断开 | 收到 `WIFI_EVENT_STA_DISCONNECTED` → `esp_mqtt_client_stop()`；避免客户端在断网期间疯狂重连刷日志 |
| Wi-Fi 恢复 | `IP_EVENT_STA_GOT_IP` → `esp_mqtt_client_start()`；`MQTT_EVENT_CONNECTED` 里立刻补发 state（retain） |
| broker 挂了 | 自动重连，退避 5→10→20→40→60 s 封顶 |
| 命令重复 | 环形缓存最近 8 个 `id`，重复直接回 ack 不重复执行（至少保证 reboot/record 安全） |
| 报文过大 / 非法 JSON | 丢弃 + 记日志 + 回 `{"ok":false,"err":"bad_payload"}`；**不解析超长报文**（防 OOM） |
| publish 阻塞 | 全部走 `enqueue`，永不阻塞调用者 |
| worker 卡住 | worker 注册 `esp_task_wdt`，超时打日志（不 panic，`CONFIG_ESP_TASK_WDT_PANIC` 当前是关的） |
| 录音期间 | MQTT 正常上报，但 worker 优先级 3 低于录音任务 8，不会影响 I2S 取数 |

---

## 9. 里程碑与验收

| 阶段 | 内容 | 预估 | 验收标准 |
|---|---|---|---|
| **M0** 骨架 | 组件、NVS 配置、创建/启动客户端、明文连本机 broker、UART `MQTTON/STATUS` | 0.5 天 | `mosquitto_sub -t 'mcn/#' -v` 能看到 retain 的 state；拔网线再插回自动恢复；连续跑 1 h 内部堆最低水位不下降 |
| **M1** 上报 | state/event/telemetry + LWT + 30 s 定时 | 0.5 天 | 断电后 90 s 内 broker 显示 `{"online":false}`；播放/录音事件时序正确 |
| **M2** 控制 | 命令白名单 + 队列 + worker 执行 + ack | 1 天 | 8 条命令全部端到端通过；并发连发 100 条不丢、不重复执行、不触发 WDT |
| **M3** 配置与 UI | `/api/mqtt` + 设置页状态行 + 配置热更新 | 0.5 天 | 网页改 broker 后 3 s 内重连到新地址；配置掉电不丢 |
| **M4**（可选） | SNTP + TLS + HA Discovery | 1–2 天 | TLS 握手成功且内部堆最低水位 > 8 KB；HA 自动出现实体 |

**M0 就能验证真伪**：如果 M0 阶段内部堆最低水位掉到 4 KB 以下，说明 §6.3 的 2/3 项必须做，
不要硬着头皮往 M1 走。

---

## 10. 测试清单

```bash
# 起 broker（本机 docker）
docker run -it -p 1883:1883 eclipse-mosquitto:2 \
  mosquitto -c /mosquitto-no-auth.conf

# 全量观察
mosquitto_sub -h 192.168.1.10 -t 'mcn/#' -v

# 只看在线状态（retain 会立即可见）
mosquitto_sub -h 192.168.1.10 -t 'mcn/+/status' -v

# 发命令
mosquitto_pub -h 192.168.1.10 -t 'mcn/esp32s3-a1b2c3/cmd' -q 1 \
  -m '{"id":1,"cmd":"vol","value":20}'
```

故障注入必须覆盖：
1. 拔 Wi-Fi（关路由器）→ 恢复
2. `docker stop` broker → `start`
3. 发非法 JSON / 超长 600 B / 未知 cmd / 缺 id
4. 快速连发 100 条命令（测队列满时的丢弃策略）
5. 播放中途发 `record.start`（应回 err 而不是互相踩）
6. 音乐页打开时发 `play`（应回 `busy_ui`）

---

## 11. 风险表

| 风险 | 触发条件 | 表现 | 对策 |
|---|---|---|---|
| **内部 RAM 不足** | 直接上 TLS | `mbedtls_ssl_setup failed`、随机重启 | §6.3 清单；TLS 必须配 `IN_CONTENT_LEN=4096` + PSRAM 分配 |
| **OTA 无分区** | 想看远程升级 | 写 flash 失败 / 覆盖运行区 | 需把 `factory 3MB` 改成 `ota_0/ota_1 各 1.4MB`；当前字体已占 3MB，**两个槽放不下**，要先把 CJK 字体改成按需加载 |
| WiFi 断连风暴 | 路由器重启 | 日志刷屏、看门狗报警 | 断连即 `stop()`，靠 IP 事件重启 |
| 回调阻塞 | 有人图省事在回调里直接播放 | UI 卡死、音频爆音 | code review 卡死这一条；worker 单一入口 |
| 单槽位回调被覆盖 | 后续再接别的模块 | 某模块收不到 WiFi 事件 | §7 改数组 |
| 密码进日志 | 调试时打印配置 | 凭据泄露 | `MQTTSTATUS` 只打印 host/port；粘贴日志前自查 |

---

## 12. 需要你拍板的 4 件事

1. **broker 放哪？** 本机 Mosquitto / NAS 常开 / 公网云服务器 / 直接接 Home Assistant。
   → 决定是否必须 TLS、是否要域名（DNS）、是否要账号密码。
2. **要不要 TLS？** 局域网可以先明文 1883（Wi-Fi 已加密），公网必须 TLS + SNTP。
   → 决定 §6.3 第 4/5 项和 SNTP 是否进 M0。
3. **控制面做到哪一层？** 只上报 / 播放控制 / 加录音控制 / 加文件管理。
   → 决定 M2 的工作量，以及是否需要 `/api/files` 之类的 HTTP 兜底。
4. **要不要 Home Assistant 自动发现？** 要的话 topic 和 payload 要按 HA Discovery 规范一次定型，
   后期改名成本高；不要就按本方案的通用格式走。

---

## 附录 A：`mqtt_link.h` 接口草案

```c
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

typedef enum {
    MQTT_LINK_OFF = 0,     /* 未启用/已停止 */
    MQTT_LINK_IDLE,        /* 已配置，等 Wi-Fi */
    MQTT_LINK_CONNECTING,
    MQTT_LINK_ONLINE,
} mqtt_link_state_t;

esp_err_t mqtt_link_init(void);                 /* 读 NVS、建客户端，不连接 */
esp_err_t mqtt_link_start(void);                /* Wi-Fi 就绪后调用 */
esp_err_t mqtt_link_stop(void);
mqtt_link_state_t mqtt_link_get_state(void);
bool mqtt_link_is_online(void);

/* 事件/状态上报：任意任务可调用，内部只入队，非阻塞 */
void mqtt_link_post_event(const char *type, const char *file, uint32_t dur_ms);
void mqtt_link_post_state(void);

/* 配置（Web / UART 用），成功则按需重建客户端 */
esp_err_t mqtt_link_set_config(const char *uri, const char *user,
                               const char *pass, const char *prefix);
esp_err_t mqtt_link_get_config(char *uri, size_t uri_len, bool *enabled);
```

## 附录 B：事件回调骨架

```c
static void mqtt_event_handler(void *args, esp_event_base_t base,
                               int32_t id, void *data)
{
    esp_mqtt_event_handle_t e = (esp_mqtt_event_handle_t)data;

    switch ((esp_mqtt_event_id_t)id) {
    case MQTT_EVENT_CONNECTED:
        esp_mqtt_client_subscribe(s_client, s_topic_cmd, 1);
        report_publish_state(true);          /* retain=1，含 online:true */
        xTaskNotifyGive(s_worker);           /* 唤醒 worker 补发 */
        break;

    case MQTT_EVENT_DISCONNECTED:
        s_online = false;
        break;

    case MQTT_EVENT_DATA: {
        /* 只处理 cmd 主题；越界/超长直接丢，绝不在这里执行业务 */
        if (e->data_len > MQTT_MAX_PAYLOAD) {
            break;
        }
        mqtt_cmd_item_t *it = calloc(1, sizeof(*it));   /* 小结构进内部堆 */
        it->payload = heap_caps_malloc(e->data_len + 1,
                                       MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        memcpy(it->payload, e->data, e->data_len);
        it->payload[e->data_len] = '\0';
        if (xQueueSend(s_cmd_q, &it, 0) != pdTRUE) { free(it->payload); free(it); }
        break;
    }
    default:
        break;
    }
}
```
