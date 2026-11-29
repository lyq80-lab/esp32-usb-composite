# onenet_mqtt 组件

把 ESP32-S3 接到中国移动 OneNET 物联网平台（MQTT over TLS + token 鉴权）。

## 只改一个地方

`include/onenet_app_cfg.h` 里填产品 ID、设备名、以及**生成好的 token**：

```c
#define ONENET_PID    "bJuFMqN4qX"      /* 产品ID */
#define ONENET_DEV    "ESP-S3-TEST"     /* 设备名称 */
#define ONENET_TOKEN  ""                /* ← 整串 token，见下 */
```

token 不再在固件里算，用工具生成后粘进来：

```powershell
node web/tools/token.js --et 2070000000     # 2070000000 ≈ 2035 年
```

把输出里的 **Password** 整串粘到 `ONENET_TOKEN`。

⚠ token 里的 `res` 必须和 PID/DEV 一致；`et` 到期、或重置了设备密钥，都要重新生成并重烧。

## 运行流程

```
onenet_mqtt_init()
   └─ 起任务 onenet（4KB 栈）
        等 WiFi 连上
        SNTP 对时（ntp.aliyun.com）   ← 只为 TLS 校验证书有效期，token 不需要
        建 MQTT 客户端（mqttstls.heclouds.com:8883，pin 自签证书）
        连接 → 订阅 property/set + property/post/reply → 上报一次 state
        之后：整包 30 秒，播放中进度 1 秒
```

`post/reply` 用来发现"上报被平台拒绝"（物模型缺字段/枚举值），日志会打印平台返回的 code 和 msg。

## 已上报的属性

`volume`、`output`、`player_state`、`rec_state`、`cmd_result`、
`track_index`、`track_total`、`track_name`、`track_pos`、`track_dur`、`fw`、`rssi`

- `player_state`：0=空闲 1=播放中 2=暂停
- `track_pos` / `track_dur`：秒；播放中把上报间隔缩短到 5 秒，进度条才动得起来
- `output` 上报时做了枚举转换：物模型 0=扬声器/1=耳机，固件枚举正好相反

`temperature` / `humidity` **故意不报**：DHT11 目前读不到，报假数据会误导。

⚠ 注意：OneNET 会**保留属性的最后值**，设备停报后旧值仍然在。所以"不报"不等于"没有"，
网页必须按**每个属性自己的时间戳**判断新鲜度（超过 90 秒没更新就显示红色「异常」），
不能只看值是否存在。见 `web/src/store/device.js` 的 `fresh()`。

## 已支持的指令

| 指令 | 实现 |
|---|---|
| `volume` 0~33 | ✅ `mp3_player_set_volume` |
| `output` 0/1 | ✅ 切扬声器/耳机（注意枚举相反，已在代码里转换） |
| `player_cmd` 1/2/3/4/5 | ✅ 播放(继续)/停止/下一首/上一首/暂停，走 `player.c` |
| `record_cmd` 0/1 | ✅ 0=开始 1=停止，收口在 `recoder_start/stop` |
| `cmd_seq` | ✅ 去重，重复下发只回执不执行 |
| 写 `cmd_seq`（不带其它字段） | ✅ 触发一次完整补报（网页的刷新按钮用它） |

## 曲库 / 播放（player.c）

播放是阻塞的，只能有一个任务在跑，所以收口在本组件的 `player.c`：

- 扫描 `/udisk/MUSIC` 下的 mp3，按文件名排序，最多 64 首（路径放 PSRAM）；
- 一次会话 = 切挂载点到 APP → 扫描 → 播放 → 结束切回 USB；
- 暂停是在解码循环里原地等（`mp3_player_pause`），继续时从暂停点接着放；
- 设备 UI 停在音乐页时拒绝云端播放（会抢挂载点），回 `cmd_result=2`（设备忙）。

## 两个实测教训（别照抄网上的）

1. **加密入口是 `mqttstls.heclouds.com:8883`**，不是 `mqtts.heclouds.com:8883`
   —— 后者会一直返回 `Bad username or password`，看起来像密码错，其实连错了服务。
2. **证书是自签的**（`CN=OneNET MQTTS` / `CMIOT`，2019→2049，**没有 SAN**），
   根证书包（`esp_crt_bundle_attach`）一定握手失败，必须用本目录的 `onenet.pem`。
   而且因为证书 CN 和主机名不一致，还必须显式 `common_name = "OneNET MQTTS"`，
   否则 mbedtls 报 `stack=0x2700` + `cert_flags=0x4`（CN 不匹配）。

## 内存

TLS 需要几十 KB，内部 RAM 原本只剩 4.5 KB，所以 `sdkconfig` 必须：

- `CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC=y`（TLS 上下文放 PSRAM）
- `CONFIG_MBEDTLS_SSL_IN_CONTENT_LEN=4096`（原来 16384，MQTT 报文用不了那么大）
- WiFi 收发缓冲下调（`STATIC_RX=6`、`DYNAMIC_RX/TX=16`）

改完建议 `idf.py fullclean` 再编译，避免 mbedtls 的旧配置头残留。
