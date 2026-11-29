# MQTT 接入方案 · OneNET 云平台版

> 目标：设备通过**公网**接入中国移动 OneNET 物联网平台，自建网页实现
> 「看温湿度 / 看设备状态 / 显示当前曲目 / 调音量 / 上一首下一首」。
> 取代上一版《MQTT接入方案.md》里的局域网 broker 方案（那份可作为离线调试参考）。
>
> 已核对的官方资料：
> - [OneNET token 算法](https://open.iot.10086.cn/doc/mqtt/book/manual/auth/token.html)（version=2018-10-31，et/method/res/version 四段签名）
> - [OneNET 通信主题](https://open.iot.10086.cn/doc/iot_platform/book/device-connect%26manager/MQTT/topic.html)（`$sys/{pid}/{dev}/thing/...`）
> - [物模型数据交互](https://open.iot.10086.cn/doc/iot_platform/book/device-connect%26manager/thing-model/protocol/OneJSON/property%26event.html)（OneJSON 报文格式）
> - 实测可用的 API 调用方式（第三方实践）：[query-device-property](https://blog.csdn.net/weixin_67452812/article/details/125355500)、[set-device-property](https://jishuzhan.net/article/1948837979199418370)

---

## 0. 为什么这条路能解决"局域网局限"

设备在 NAT 后面，没有公网 IP，也不该开端口映射。MQTT 是**设备主动向云建连**：

```
设备出站 443/8883 ──► OneNET ──► 你的网页（走云端 HTTP API 取数 / 下发）
```

手机在 4G、电脑在公司，只要网页能上网就能控制，**不需要内网穿透、不需要 DDNS、不需要公网 IP**。

代价（要接受）：
- 控制指令延迟 **200 ms ~ 2 s**（云平台下发 + 设备在线才有），比局域网直连慢；
- 受平台免费额度、限流、可用性影响；
- 下行必须设备在线，离线时只能"存期望值"（本方案先不做）。

---

## 1. 整体架构

```text
┌─────────────┐  MQTT/TLS 8883   ┌──────────────────┐   HTTPS    ┌──────────────┐
│  ESP32-S3   │ ───────────────► │  OneNET 物联网平台 │ ◄───────── │  自建后端     │
│  mqtt_link  │  属性上报 post    │  - 设备在线状态     │  查询/下发  │  (Node/Py)   │
│  player     │ ◄─────────────── │  - 物模型属性存储   │            │  token 代理  │
└─────────────┘  属性设置 set    └──────────────────┘            └──────┬───────┘
        ▲                                                               │ HTTP/WS
        │ 本机 UI（LVGL）                                                ▼
        └────────────────────────────────────────────────────── 浏览器网页
```

**为什么网页必须配一个后端**（这点决定了工作量，必须提前说清）：
1. **CORS**：`iot-api.heclouds.com` 不返回 `Access-Control-Allow-Origin`，浏览器直接 `fetch` 会被拦。
2. **密钥**：token 等于账号控制权，放进前端 JS 任何人 F12 都能拿到。
3. **token 过期**：token 有 `et`，需要服务端定期重算。

后端很薄：**两个转发接口 + 一个 token 生成器，约 80 行**。本地 `node server.js` 就能跑；要让手机在外网访问，再把后端丢到云服务器 / 用 frp 内网穿透（免费版够用）。

> 备选：不用后端，改用 OneNET「数据流转 → HTTP 推送」推到你的服务。实时性更好，但要公网回调地址，先不做。

---

## 2. 平台侧准备（先做完这一步，后面才有得调）

### 2.1 创建资源

| 步骤 | 要点 |
|---|---|
| 建产品 | 接入协议选 **MQTT**，联网方式 WiFi，**数据格式选「物模型」**（不要选透传/自定义） |
| 建物模型 | 按 §2.2 一张表逐个加「属性」，identifier 必须与代码**完全一致**（区分大小写） |
| 建设备 | 设备名称建议 `s3-player-01`（这就是 MQTT 的 clientId） |
| 拿三样东西 | **产品 ID**、**设备名称**、**设备密钥**（设备详情 → 鉴权信息，Base64 形式的一串） |

### 2.2 物模型属性表（照抄进控制台）

| identifier | 名称 | 数据类型 | 读写 | 上报 | 说明 |
|---|---|---|---|---|---|
> **OneNET 的枚举（enum）取值只接受整数。** 所以"状态 / 通道 / 命令"一律用 int 编码，
> 中文含义写在枚举项名称里，不要用字符串。字符串属性只保留 `track_name` 和 `fw` 两个。

| # | identifier | 名称 | 数据类型 | 取值 | 读写 | 上报时机 |
|---|---|---|---|---|---|---|
| 1 | `temperature` | 温度 | float | -40 ~ 80 | 只读 | 变化 / 30 s |
| 2 | `humidity` | 湿度 | float | 0 ~ 100 | 只读 | 变化 / 30 s |
| 3 | `player_state` | 播放状态 | **enum(int)** | 码表 A | 只读 | 变化 |
| 4 | `track_name` | 当前曲目 | string(64) | — | 只读 | 变化 |
| 5 | `track_index` | 曲目序号 | int32 | 0 ~ 32 | 只读 | 变化 |
| 6 | `track_total` | 曲目总数 | int32 | 0 ~ 32 | 只读 | 变化 |
| 7 | `volume` | 音量 | int32 | 0 ~ 33 | **读写** | 变化 |
| 8 | `output` | 输出通道 | **enum(int)** | 码表 B | **读写** | 变化 |
| 9 | `rec_state` | 录音状态 | **enum(int)** | 码表 C | 只读 | 变化 |
| 10 | `player_cmd` | 播放命令 | **enum(int)** | 码表 D | **读写** | 收到即执行 |
| 11 | `cmd_seq` | 命令序号 | int32 | 0 ~ 2147483647 | **读写** | 随命令 |
| 12 | `cmd_result` | 命令结果 | **enum(int)** | 码表 E | 只读 | 执行后 |
| 13 | `rssi` | 信号强度 | int32 | -100 ~ 0 | 只读 | 30 s |
| 14 | `fw` | 固件版本 | string(16) | — | 只读 | 上线一次 |
| 15 | `track_pos` | 播放进度 | int32 | 0 ~ 7200（秒） | 只读 | 播放中 5 s |
| 16 | `track_dur` | 曲目时长 | int32 | 0 ~ 7200（秒） | 只读 | 变化 |
| 17 | `record_cmd` | 录音命令 | **enum(int)** | 0=开始 1=停止 | **读写** | 收到即执行 |

**枚举码表**（控制台建 enum 时，枚举项名称随便写，**值必须是这些整数**）

A. `player_state`

| 值 | 枚举项名称 |
|---|---|
| 0 | 空闲 |
| 1 | 播放中 |
| 2 | 暂停 |

B. `output`

| 值 | 枚举项名称 |
|---|---|
| 0 | 扬声器 |
| 1 | 耳机 |

C. `rec_state`

| 值 | 枚举项名称 |
|---|---|
| 0 | 空闲 |
| 1 | 录音中 |
| 2 | 压缩中 |

D. `player_cmd`

| 值 | 枚举项名称 |
|---|---|
| 0 | 无 |
| 1 | 播放 |
| 2 | 停止 |
| 3 | 下一首 |
| 4 | 上一首 |
| 5 | 暂停 |

E. `cmd_result`

| 值 | 枚举项名称 |
|---|---|
| 0 | 成功 |
| 1 | 参数错误 |
| 2 | 设备忙 |
| 3 | 不支持 |
| 4 | 文件不存在 |
| 5 | TF 卡未挂载 |

**四个约定**

- `player_cmd` 保留 `0 = 无`：设备上线时先报 0，避免"上一条命令"在重连后被当成新命令再执行一次；
- `cmd_seq` 用**毫秒时间戳对 1e9 取模**（`Date.now() % 1000000000`），既够唯一又不溢出 int32；
- 控制台「设备调试」手动下发枚举值时填上表的**整数**，不要填中文；
- 不要给同一含义建两个属性（一个 string 一个 int），否则页面和固件对不上。

**为什么控制写进属性而不是「服务」**：属性设置用的是 `set-device-property` 这一个已经确认的 HTTP 接口，控制台的「设备调试」页也能直接下发，联调最快；服务调用要再引一套 `call-service` 接口和参数格式。等这套跑顺了再加服务，不影响现有字段。

**注意平台会保留"最后值"**：设备停报某个属性后，平台里旧值仍然在，接口照常返回。
所以网页判断"数据是否可信"不能只看值存不存在，必须用 `time` 字段看新鲜度
（本方案里超过 90 秒没更新 → 显示异常）。这也是为什么温湿度在传感器修好前会一直是红框：
固件不报，时间戳就停在最后一次。

**不做完整播放列表**：OneNET 单属性有长度上限，32 首歌名塞不进去。网页只显示「当前曲目 + 第几首/共几首 + 上一首/下一首」，正好覆盖你的需求。

---

## 3. 设备侧实现

### 3.1 连接参数

| 项 | 值 | 说明 |
|---|---|---|
| 服务器 | 加密：`mqttstls.heclouds.com`；明文：`mqtts.heclouds.com` | **注意域名不一样**，见下方实测 |
| 端口 | 加密 **8883** / 明文 **1883** | 同一套 token 两个入口都能连 |
| clientId | 设备名称 | 同名重复连接会互踢，见 §10 |
| username | 产品 ID | |
| password | **token**（见 §3.2） | 不是密钥原文 |
| MQTT 版本 | 3.1.1 | 与 `CONFIG_MQTT_PROTOCOL_311=y` 一致 |
| keepalive | 60 s | 平台侧一般要求 ≤ 300 s |

### 3.2 token 生成（设备端算，不用烧死）

官方算法：`sign = base64(HMAC-<method>(base64decode(accessKey), StringForSignature))`，
其中 `StringForSignature = et + "\n" + method + "\n" + res + "\n" + version`，
`res = products/{pid}/devices/{devName}`，最后把所有 value 做 URL 编码拼成 `key=value&...`。

```c
/* 依赖：mbedtls（HMAC-SHA1 + Base64）+ 已 SNTP 对时 */
static void url_encode(const char *in, char *out, size_t n)
{
    static const char *hex = "0123456789ABCDEF";
    size_t o = 0;
    for (const char *p = in; *p && o + 4 < n; p++) {
        unsigned char c = (unsigned char)*p;
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            out[o++] = (char)c;
        } else {
            out[o++] = '%';
            out[o++] = hex[c >> 4];
            out[o++] = hex[c & 0xF];
        }
    }
    out[o] = '\0';
}

esp_err_t onenet_token(char *out, size_t out_len)
{
    const char *version = "2018-10-31", *method = "sha1";
    char res[128], sfs[256];
    snprintf(res, sizeof(res), "products/%s/devices/%s", CONFIG_ONENET_PID, CONFIG_ONENET_DEV);
    uint32_t et = (uint32_t)time(NULL) + 7 * 24 * 3600;      /* 7 天有效 */

    snprintf(sfs, sizeof(sfs), "%lu\n%s\n%s\n%s", (unsigned long)et, method, res, version);

    uint8_t key[64]; size_t key_len = 0;
    mbedtls_base64_decode(key, sizeof(key), &key_len,
                          (const uint8_t *)CONFIG_ONENET_KEY, strlen(CONFIG_ONENET_KEY));

    uint8_t mac[20];
    mbedtls_md_hmac(mbedtls_md_info_from_type(MBEDTLS_MD_SHA1),
                    key, key_len, (const uint8_t *)sfs, strlen(sfs), mac);

    char sign[64]; size_t sign_len = 0;
    mbedtls_base64_encode((uint8_t *)sign, sizeof(sign) - 1, &sign_len, mac, sizeof(mac));
    sign[sign_len] = '\0';

    char res_enc[192], sign_enc[128];
    url_encode(res, res_enc, sizeof(res_enc));
    url_encode(sign, sign_enc, sizeof(sign_enc));

    snprintf(out, out_len, "version=%s&res=%s&et=%lu&method=%s&sign=%s",
             version, res_enc, (unsigned long)et, method, sign_enc);
    return ESP_OK;
}
```

**策略：每次连接前重算 token**（不要缓存到过期）。这样不需要定时器，也不怕"放了 8 天再上电"。
`et` 依赖系统时间 → **必须先跑 SNTP**，否则 `time(NULL)` 还是 1970 年，token 立刻过期。

### 3.3 TLS 与时间

```c
/* main() 里，Wi-Fi 起来之前/之后都行，但要等 GOT_IP */
esp_sntp_setoperatingmode(ESP_SNTP_OPMODE_POLL);
esp_sntp_setservername(0, "ntp.aliyun.com");
esp_sntp_init();
```

```c
esp_mqtt_client_config_t cfg = {
    .broker.address.uri = "mqtts://mqttstls.heclouds.com:8883",
    .credentials.client_id = CONFIG_ONENET_DEV,
    .credentials.username  = CONFIG_ONENET_PID,
    /* password 用 §3.2 生成的 token，见下方说明 */
    .session.keepalive = 60,
    .network.reconnect_timeout_ms = 5000,
    .network.timeout_ms = 8000,
    .task.stack_size = 6144,
    .task.priority = 5,
    .buffer.size = 1024,
    .buffer.out_size = 1024,
};
cfg.credentials.authentication.password = token;           /* 每次 start 前刷新 */
cfg.broker.verification.certificate      = onenet_ca_pem;  /* 见下方：自签证书必须自己带 */
cfg.broker.verification.certificate_len  = strlen(onenet_ca_pem);
```

#### ⚠ 实测：加密入口的域名不是 `mqtts`

同一个 token、同一套凭据，只换域名/端口，结果完全不同：

| 入口 | 结果 |
|---|---|
| `mqttstls.heclouds.com:8883` | ✅ TLS 加密，可用（**固件用这个**） |
| `mqtts.heclouds.com:1883` | ✅ 明文，可用（调试/抓包时方便，但 token 明文过公网） |
| `mqtts.heclouds.com:8883` | ❌ 同一 token 报 `Bad username or password` —— 那是另一套服务，别用 |

很多人卡在第三个上，因为它看起来"最像"加密端口。

#### ⚠ 实测：证书是自签的

```
subject : C=CN, O=CMIOT, CN=OneNET MQTTS
issuer  : C=CN, O=CMIOT, CN=OneNET MQTTS     ← 自己签发自己
valid   : 2019-05-29 → 2049-05-21
SAN     : 无                                  ← 所以只能靠 CN 校验
TLS     : 1.3（ESP-IDF 未开 1.3 时协商到 1.2）
```

**还有个坑**：证书 CN 是 `OneNET MQTTS`，而连接用的主机名是 `mqttstls.heclouds.com`，
两者不一致，mbedtls 会报 `stack=0x2700` + `cert_flags=0x4`（CN mismatch）。
必须显式指认：

```c
cfg.broker.verification.common_name = "OneNET MQTTS";
```

所以 **`esp_crt_bundle_attach` 一定握手失败**（根证书包里没有 CMIOT）。三条路：

| 做法 | 安全性 | 说明 |
|---|---|---|
| **① 把证书 PEM pin 进固件**（推荐） | 高 | 自签证书自己就是根，当 CA 用即可；DER 只有 831 字节，PEM 约 1.2 KB，比 crt bundle 省几十 KB |
| ② 不校验（`CONFIG_ESP_TLS_INSECURE` + 跳过 CN 检查） | 低，可被中间人 | 调试期临时用，别长期 |
| ③ 走 1883 明文 | 最低，token 明文过公网 | 只在完全跑不通时用来判断"是不是 TLS 的问题" |

拿证书：

```powershell
# Windows 没有 openssl 时用 Node 导出
node -e "const tls=require('tls');const fs=require('fs');const s=tls.connect({host:'mqttstls.heclouds.com',port:8883,rejectUnauthorized:false},()=>{const p=s.getPeerCertificate().raw.toString('base64');fs.writeFileSync('onenet.pem','-----BEGIN CERTIFICATE-----\n'+p.match(/.{1,64}/g).join('\n')+'\n-----END CERTIFICATE-----\n');s.end();})"
```

```c
/* 生成的 onenet.pem 改名 onenet_ca.pem 放进组件，用 EMBED_TXTFILES 打包 */
extern const char onenet_ca_pem_start[] asm("_binary_onenet_ca_pem_start");
cfg.broker.verification.certificate = onenet_ca_pem_start;
```

**pin 的代价**：OneNET 换证书的那天固件就连不上了（这张有效期到 2049，短期不用担心）。
留一个编译开关 `CONFIG_ONENET_SKIP_TLS_VERIFY`，现场连不上时可以先关校验定位问题。

- **证书校验依赖正确时间**，所以 SNTP 和 TLS 是绑在一起的，别分开做。

### 3.4 Topic 与报文

| 方向 | Topic | 说明 |
|---|---|---|
| ↑ | `$sys/{pid}/{dev}/thing/property/post` | 属性上报 |
| ↓ | `$sys/{pid}/{dev}/thing/property/post/reply` | 上报应答（200=成功） |
| ↓ | `$sys/{pid}/{dev}/thing/property/set` | 平台下发属性设置（音量/通道/命令） |
| ↑ | `$sys/{pid}/{dev}/thing/property/set_reply` | 设置应答 |

上报报文（OneJSON，`params` 里每项用 `{"value": ...}`；枚举一律传整数）：

```json
{
  "id": "101",
  "version": "1.0",
  "params": {
    "temperature":  {"value": 26.4},
    "humidity":     {"value": 58.0},
    "player_state": {"value": 1},
    "track_name":   {"value": "稻香.mp3"},
    "track_index":  {"value": 3},
    "track_total":  {"value": 12},
    "volume":       {"value": 18},
    "output":       {"value": 0},
    "rec_state":    {"value": 0},
    "cmd_result":   {"value": 0},
    "rssi":         {"value": -58},
    "fw":           {"value": "0.4.0"}
  }
}
```

下发报文（两种场景分开）：

```json
{"id": "8848", "version": "1.0", "params": {"volume": {"value": 22}}}
{"id": "8849", "version": "1.0", "params": {"player_cmd": {"value": 3}, "cmd_seq": {"value": 1731420000}}}
```

> 设备侧组装时用 `cJSON_AddNumberToObject()`，**不要**用 `AddStringToObject()` 塞 `"1"`。
> 平台按物模型类型做校验，字符串会被判为类型不匹配。

设备应答（必须回，否则平台侧看到"下发超时"）：

```json
{"id": "8848", "code": 200, "msg": "ok"}
```

### 3.5 上行策略与去重

- **变化触发**：音量/曲目/状态/录音状态变化 → 200 ms 合并窗口后发一次全量；
- **周期兜底**：30 s 一次全量（平台断连重连后网页能自愈）；
- **`cmd_seq` 去重**：设备记住 `last_seq`，收到 ≤ last_seq 的命令直接回 200 但不执行。
  防止网络重发导致"音量被反复设置"或"连切两首"。执行前先落 `last_seq`。

### 3.6 内存改造（**必须先做，否则 TLS 一定 OOM**）

上一版算过：MQTT 明文开销 ≈15 KB 内部 RAM，TLS 再加 20~40 KB，而当前内部堆余量只有 **4.5 KB** 量级
（`_heap_start=0x3fcca518` → 段尾 `0x3fcDB700`）。按性价比依次开：

| # | 配置 | 现值 | 改为 | 释放 | 代价 |
|---|---|---|---|---|---|
| 1 | `CONFIG_MBEDTLS_SSL_IN_CONTENT_LEN` | 16384 | **4096** | +12 KB/连接 | 报文 ≤1 KB，4096 足够 |
| 2 | `CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC` | n | **y** | TLS 上下文移 PSRAM | 握手慢 2~3×，只在建连时 |
| 3 | `CONFIG_ESP_WIFI_DYNAMIC_RX/TX_BUFFER_NUM` | 32/32 | 16/16 | +~25 KB | USB 网卡大流量略降 |
| 4 | `CONFIG_ESP_WIFI_STATIC_RX_BUFFER_NUM` | 10 | 6 | +6.4 KB | 抗突发略降 |
| 5 | `CONFIG_LV_MEM_SIZE_KILOBYTES` | 64 | 改 `LV_MEM_CUSTOM` 走 PSRAM | +64 KB | UI 略掉帧 |

**上限熔断**：`telemetry` 里带 `heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL)`，
低于 8 KB + TLS 未连时打警告；低于 4 KB 就拒绝建连（防止跑一半崩）。

### 3.7 组件结构

```text
components/mqtt_link/
├── CMakeLists.txt            # REQUIRES mqtt json mbedtls nvs_flash esp_netif MP3 player
├── include/mqtt_link.h
└── src/
    ├── mqtt_link.c           # 客户端生命周期、事件回调、worker 任务
    ├── mqtt_token.c          # §3.2 的 token 生成
    ├── mqtt_onetnet.c        # topic 拼装、OneJSON 编解码（cJSON）
    ├── mqtt_cmd.c            # property/set 分发 → player 接口
    └── mqtt_cfg.c            # NVS 读写
```

启动顺序（改 `main.c`）：

```c
usb_storage_init();
usb_core_init();
usb_ncm_bridge_init(NULL);
wifi_manager_init();
mqtt_link_init();       /* 读 NVS、建 client（不 start） */
player_init();          /* 见 §4，必须在 UI 之前 */
mp3_player_init();
ui_key_queue_init(); lvgl_init(); ui_init();
```

`IP_EVENT_STA_GOT_IP` → 先 `sntp_wait(5s)` → 算 token → `esp_mqtt_client_start()`。

---

## 4. 播放器与 TF 卡：这次必须重构

现状问题（都在 `ui.c` / `uart_cmd.c` 里）：
- `mp3_player_play_file()` 是**阻塞**的，播放任务由调用方自己 `xTaskCreate`；
- 曲目列表 `s_tracks[]` 是 `ui.c` 的 static 变量，MQTT 拿不到；
- `play` 前要判断 `ui_in_music_screen()`，否则 TF 卡挂载点（USB/APP）会被切乱。

**抽一个 `components/player/` 统一管理**，UI、UART、MQTT 三方都只调它：

```c
typedef enum { PLAYER_IDLE, PLAYER_PLAYING } player_state_t;

esp_err_t player_init(void);
esp_err_t player_scan(void);              /* 扫 /udisk/MUSIC，缓存到 PSRAM（最多 32 首） */
int       player_count(void);
const char *player_track_name(int idx);
int       player_current_index(void);
player_state_t player_get_state(void);

esp_err_t player_play_index(int idx);     /* 内部任务，非阻塞 */
esp_err_t player_play_path(const char *path);
esp_err_t player_stop(void);
esp_err_t player_next(void);
esp_err_t player_prev(void);
```

规则：
- 播放任务由 `player` 内部创建一次，队列投递"播放意图"，避免 UI/MQTT 各建一个任务互相打架；
- `next/prev` = `stop()` → 等旧任务退出 → 播下一首（用状态机，不要在 `stop()` 里同步等待）；
- 音乐页打开时（`ui_in_music_screen()`）`player_play_*` 统一返回 `ESP_ERR_INVALID_STATE`，
  网页上提示"设备正在浏览曲库"。

> 这一步约 1 天，是本次改造里**唯一的结构性改动**。不做的话，网页点"下一首"会和 UI 抢播放任务，表现为偶发双声/卡死。

---

## 5. 后端（~80 行）

### 5.1 三个接口

| 前端调用 | 后端动作 | OneNET API |
|---|---|---|
| `GET /api/state` | 查最新属性 | `GET https://iot-api.heclouds.com/thingmodel/query-device-property?product_id=&device_name=` |
| `POST /api/set` | 下发属性设置 | `POST https://iot-api.heclouds.com/thingmodel/set-device-property`，body 含 `product_id/device_name/id/params` |
| `GET /api/health` | 自检 + token 剩余时间 | — |

请求头统一 `Authorization: <token>`（就是 §3.2 那串，`res` 用设备级）。

### 5.2 代码骨架（Node）

```js
const crypto = require('crypto');
const express = require('express');
const app = express();
app.use(express.json());

const PID = process.env.ONENET_PID, DEV = process.env.ONENET_DEV;
const KEY = Buffer.from(process.env.ONENET_KEY, 'base64');

function token() {                        // 与设备侧算法完全一致
  const et = Math.floor(Date.now() / 1000) + 3600;
  const res = `products/${PID}/devices/${DEV}`;
  const sfs = `${et}\nsha1\n${res}\n2018-10-31`;
  const sign = crypto.createHmac('sha1', KEY).update(sfs).digest('base64');
  const enc = s => encodeURIComponent(s);
  return `version=2018-10-31&res=${enc(res)}&et=${et}&method=sha1&sign=${enc(sign)}`;
}

const H = () => ({ Authorization: token(), 'content-type': 'application/json' });

app.get('/api/state', async (req, res) => {
  const r = await fetch(`https://iot-api.heclouds.com/thingmodel/query-device-property?product_id=${PID}&device_name=${DEV}`, { headers: H() });
  const j = await r.json();                       // { errno, data: [{identifier, value, time}] }
  const o = {}; (j.data || []).forEach(p => o[p.identifier] = p.value);
  res.json({ ok: j.errno === 0, props: o });
});

app.post('/api/set', async (req, res) => {
  const r = await fetch('https://iot-api.heclouds.com/thingmodel/set-device-property', {
    method: 'POST', headers: H(),
    body: JSON.stringify({ product_id: PID, device_name: DEV, id: String(Date.now()), params: req.body }),
  });
  res.json(await r.json());
});
```

部署：
- 本地：`node server.js`，网页跑在 `http://localhost:8080`；
- 手机在外网看：把这两个文件丢到云服务器（1 核 1G 足够），或用 `cpolar`/`frp` 把本机 8080 映射出去；
- 记得给 `/api/*` 加个最简单的登录（一个固定 token + 前端存 localStorage），否则谁扫到端口都能调你音箱。

---

## 6. 网页（你写的那部分）

### 6.1 页面结构（一屏够用）

```text
┌──────────────────────────────────────────────┐
│  ESP32 播放器            ● 在线 / ○ 离线      │
├──────────────────────────────────────────────┤
│  温度 26.4 ℃    湿度 58 %      信号 -58 dBm   │
├──────────────────────────────────────────────┤
│  ♪ 正在播放：a.mp3          [ 3 / 12 ]        │
│   [ ⏮ ]   [ ⏹ ]   [ ⏭ ]                      │
├──────────────────────────────────────────────┤
│  音量 ▁▂▃▄▅▆▇  [====|------] 18              │
│  输出  ( ) 扬声器   (•) 耳机                   │
└──────────────────────────────────────────────┘
```

### 6.2 交互规则

| 元素 | 行为 |
|---|---|
| 状态卡 | 每 2 s 轮询 `/api/state`；`document.hidden` 时暂停轮询 |
| 音量滑块 | 拖动时只更新 UI；`change`（松手）后 debounce 300 ms 再 POST，避免拖一次发 30 条 |
| 上一首/下一首 | POST `{player_cmd:{value:"prev"}, cmd_seq:{value:<时间戳>}}`，**500 ms 内禁止重复点击** |
| 播放/停止 | 同上，`play` / `stop` |
| 乐观更新 | 点击后先把 UI 切到目标状态，2 s 后以云端返回为准（失败则回滚并提示） |
| 离线 | `player_state` 超过 60 s 没更新 → 显示「设备可能离线」 |

### 6.3 一个坑

OneNET 属性是**最终状态**，不是事件流：点两次"下一首"如果都在 2 s 内，第二次的 `player_cmd` 值相同
（`"next"`），平台可能合并/覆盖。所以必须带 `cmd_seq`（自增或时间戳），设备按 `cmd_seq` 判重，
这样连点两下能切两首。

---

## 7. 里程碑

| 阶段 | 内容 | 预估 | 验收 |
|---|---|---|---|
| **S0** 平台验证 | 控制台建产品/物模型/设备；用 MQTTX 填好 clientId/username/token 连上去，发一条属性 post | 0.5 天 | 控制台"设备状态"在线、属性页出现数据。**这一步过了再动代码** |
| **S1** 设备连接 | mqtt_link + token + SNTP + TLS + 上报 13 个属性 | 1.5 天 | 板子上电 30 s 内平台在线；属性每 30 s 刷新；拔电 90 s 后平台显示离线 |
| **S2** 下行控制 | 订阅 property/set，接 `player` 组件，音量/输出/命令 + set_reply | 1.5 天 | 控制台"设备调试"里改 volume 能立刻生效；连发 5 次 next 切 5 首 |
| **S3** 网页 | 后端代理 + 前端页面 + 登录 | 1–1.5 天 | 手机 4G 打开页面能看到数据、能控制 |
| **S4** 打磨 | 内存压测、错误提示、token 续期、断网恢复 | 0.5 天 | 连续跑 24 h，内部堆最低水位不下降、无重启 |

**S0 是最省时间的一步**：不烧板子就能确认 token、物模型 identifier、权限都配对了。
90% 的"连不上/400"问题在这一步就能暴露。

---

## 8. 测试与排错

| 现象 | 原因 | 排查 |
|---|---|---|
| `MQTT_EVENT_ERROR` + TLS 失败 | 时间不对（证书 not yet valid） | 看 SNTP 有没有同步成功，`time(NULL)` 打印出来 |
| 连接被立即断开 | token 过期 / 签名错 / key 用错 | 用官方 token 生成工具比对，或用 §5 的 JS 函数算一遍对比 |
| 401/403 | res 与账号不匹配（产品/设备填错） | 核对产品 ID、设备名称大小写 |
| 属性 post 返回 400 | identifier 不在物模型里 / 类型不符 | 控制台物模型逐字比对 |
| 下发有记录但设备没反应 | 没订阅 set / 没回 set_reply | 看串口日志是否收到；回复主题必须带 `/set_reply` |
| 网页请求 0 字节 / CORS 报错 | 浏览器直连了 iot-api | 必须走后端代理 |
| 设备反复重连 | 同名 clientId 被 MQTTX 占用 | 一个设备只能一个连接，调试先断开另一边 |

常用命令（后端调试用）：

```bash
curl "http://localhost:8080/api/state"
curl -X POST http://localhost:8080/api/set -H 'content-type: application/json' \
     -d '{"player_cmd":{"value":"next"},"cmd_seq":{"value":1712345678}}'
```

---

## 9. 安全

| 项 | 现状 | 建议 |
|---|---|---|
| 设备密钥 | 明文编译进固件 | 至少放 NVS（配网时写入）；条件允许开 flash 加密 |
| token | 设备每次自算，7 天有效 | 好；别把长有效期 token 写死 |
| 网页 | 无鉴权 | 加一个访问口令（后端校验），否则等于公开控制权 |
| 密钥进日志 | 容易顺手打出来 | `MQTTSTATUS` 只打 host/端口/在线状态 |

---

## 10. 风险

| 风险 | 影响 | 对策 |
|---|---|---|
| **TLS OOM** | 连不上 / 随机重启 | §3.6 五项必须先做，先测 `minimum_free_size` |
| 播放器抢任务 | 双声、卡死 | §4 抽 `player` 组件，单一播放任务 |
| OneNET 限流 | 上报 429/丢弃 | 变化触发 + 30 s 兜底，别 1 s 一次 |
| 免费额度 | 月中断服 | 控制台看套餐消息条数，控制上报频率 |
| 平台下发延迟 | 点按钮 1~2 s 才生效 | UI 做乐观更新 + 转圈提示 |
| 属性值被"期望值"覆盖 | 音量回弹 | 不用「期望属性」机制，只走 set + 设备回报实际值 |

---

## 11. 和上一版方案的关系

| | 局域网版（前一份） | OneNET 版（本份） |
|---|---|---|
| broker | 自建 Mosquitto | OneNET |
| 认证 | 用户名/密码 | token（HMAC-SHA1） |
| 传输 | 明文 1883 | TLS 8883 |
| 主题 | `mcn/<dev>/...` | `$sys/{pid}/{dev}/thing/...` |
| 谁看数据 | 你自己订阅 | 平台存储 + HTTP API |
| 适用 | 家里调试、低延迟 | 外网访问、多端查看 |

两版共用的部分：`mqtt_link` 骨架、worker 任务模型、`player` 组件、内存改造清单。
建议直接按 OneNET 版做，局域网版只在没有外网时做降级调试用。
