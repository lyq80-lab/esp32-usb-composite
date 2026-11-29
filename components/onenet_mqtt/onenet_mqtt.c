/**
 * @file onenet_mqtt.c
 * @brief OneNET MQTT 客户端（属性上报 + 命令下发）
 *
 * 流程：
 *   1. 等 WiFi 连上，SNTP 对时（TLS 校验证书有效期要用，token 不需要）；
 *   2. 拼 $sys/{产品ID}/{设备名}/thing/property/... 几个主题；
 *   3. 建 MQTT 客户端（TLS 8883，pin 自签证书），连上后订阅 set 和 post/reply；
 *   4. 上报：整包 30 秒一次；播放中每 1 秒只报进度；
 *   5. 下发：解析 property/set，按物模型码表执行，回 set_reply 并补报一次状态。
 *
 * 两个实测的坑（别照抄网上的写法）：
 *   - 加密入口是 mqtts:  //mqttstls.heclouds.com:8883，
 *     不是 mqtts.heclouds.com:8883（那个会一直报 Bad username or password）；
 *   - 服务端证书是自签的（CN=OneNET MQTTS / CMIOT），不能用根证书包校验，
 *     必须把 onenet.pem 嵌进固件当 CA 用。
 */

#include "onenet_mqtt.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_sntp.h"
#include "esp_wifi.h"
#include "mqtt_client.h"

#include "mp3.h"
#include "onenet_mqtt.h"
#include "onenet_mqtt.h"
#include "recoder.h"
#include "net_bridge.h"

static const char *TAG = "onenet_mqtt";

/* -------------------------------------------------------------------------- */
/* 配置与全局                                                                    */
/* -------------------------------------------------------------------------- */

#define MQTT_URI             "mqtts://mqttstls.heclouds.com:8883"
#define REPORT_INTERVAL_MS   (30 * 1000)  // 整包 state 的周期
#define PROGRESS_REPORT_MS   (1 * 1000)   // 播放中：只报进度
#define PAUSED_REPORT_MS     (5 * 1000)   // 暂停：进度不变，保活防过期
#define TIME_VALID_AFTER     1700000000   // 2023-11 之后才算对时成功

// 证书：CMakeLists 里 EMBED_TXTFILES "onenet.pem" 生成这两个符号
extern const char onenet_pem_start[] asm("_binary_onenet_pem_start");
extern const char onenet_pem_end[]   asm("_binary_onenet_pem_end");

static char s_topic_post[96];        // 属性上报
static char s_topic_post_reply[96];  // 上报应答
static char s_topic_set[96];         // 属性下发
static char s_topic_set_reply[96];   // 下发应答

static esp_mqtt_client_handle_t s_client;
static volatile bool s_connected;
static uint32_t s_msg_id;
static uint32_t s_last_seq;
static int s_last_result;

// 异步动作（播放/录音）生效后再补一次上报
static volatile bool s_pub_req;
static volatile uint32_t s_pub_delay_ms;

static void request_publish(uint32_t delay_ms)
{
    s_pub_delay_ms = delay_ms;
    s_pub_req = true;
}

/* -------------------------------------------------------------------------- */
/* 小工具                                                                      */
/* -------------------------------------------------------------------------- */

#define ADD_NUM(obj, key, val)                                            \
    do {                                                                  \
        cJSON *it_ = cJSON_CreateObject();                                \
        cJSON_AddNumberToObject(it_, "value", (double)(val));             \
        cJSON_AddItemToObject((obj), (key), it_);                         \
    } while (0)

#define ADD_STR(obj, key, val)                                            \
    do {                                                                  \
        cJSON *it_ = cJSON_CreateObject();                                \
        cJSON_AddStringToObject(it_, "value", (val));                     \
        cJSON_AddItemToObject((obj), (key), it_);                         \
    } while (0)

// 取 params 里的一个值，兼容 {"vol":{"value":18}} 和 {"vol":18} 两种写法
static cJSON *param_node(cJSON *params, const char *key)
{
    cJSON *it = cJSON_GetObjectItem(params, key);
    if (it == NULL) return NULL;
    if (cJSON_IsObject(it)) {
        cJSON *v = cJSON_GetObjectItem(it, "value");
        return v;
    }
    return it;
}

static int param_int(cJSON *params, const char *key, int def)
{
    cJSON *v = param_node(params, key);
    if (v == NULL) return def;
    if (cJSON_IsNumber(v)) return (int)v->valuedouble;
    if (cJSON_IsString(v)) return atoi(v->valuestring);
    return def;
}

/* -------------------------------------------------------------------------- */
/* 上报                                                                       */
/* -------------------------------------------------------------------------- */

/**
 * @brief 上报整包状态
 *
 * 全部属性一次发完，QoS1。除了每 30 秒的定时上报，命令执行后也会由
 * request_publish() 触发一次补报，让网页尽快看到真实状态。
 */
static void publish_state(void)
{
    if (!s_connected || s_client == NULL) return;

    cJSON *root = cJSON_CreateObject();
    if (root == NULL) return;

    char id[16];
    snprintf(id, sizeof(id), "%u", (unsigned)++s_msg_id);
    cJSON_AddStringToObject(root, "id", id);
    cJSON_AddStringToObject(root, "version", "1.0");

    cJSON *p = cJSON_AddObjectToObject(root, "params");
    if (p != NULL) {
        ADD_NUM(p, "volume", mp3_player_get_volume());
        /* 物模型码表 0=扬声器 1=耳机，而固件枚举相反
         * （MP3_OUTPUT_HEADPHONE=0 / MP3_OUTPUT_SPEAKER=1），必须转换，
         * 否则网页上永远显示反的。 */
        ADD_NUM(p, "output", mp3_player_get_output() == MP3_OUTPUT_SPEAKER ? 0 : 1);
        ADD_NUM(p, "player_state", player_is_playing() ? (player_is_paused() ? 2 : 1) : 0);
        ADD_NUM(p, "rec_state", (int)recoder_get_state());
        ADD_NUM(p, "cmd_result", s_last_result);
        ADD_NUM(p, "track_index", player_index());
        ADD_NUM(p, "track_total", player_count());
        ADD_STR(p, "track_name", player_current_name());
        // 播放进度（秒），网页用它画进度条
        ADD_NUM(p, "track_pos", (int)(mp3_player_get_position_ms() / 1000));
        ADD_NUM(p, "track_dur", (int)(mp3_player_get_duration_ms() / 1000));
        ADD_STR(p, "fw", ONENET_FW);

        wifi_ap_record_t ap;
        int rssi = 0;
        if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) rssi = ap.rssi;
        ADD_NUM(p, "rssi", rssi);

        /* temperature / humidity 故意不报：DHT11 目前读不到，
         * 报假数据会误导；不报则平台无值，网页显示红色「异常」框。 */
    }

    char *json = cJSON_PrintUnformatted(root);
    if (json != NULL) {
        int mid = esp_mqtt_client_publish(s_client, s_topic_post, json, 0, 1, 0);
        ESP_LOGI(TAG, "上报 state (#%d) 内部RAM=%u(最低%u) PSRAM=%u",
                 mid,
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                 (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
        cJSON_free(json);
    }
    cJSON_Delete(root);
}

/**
 * @brief 只上报播放进度（播放中 1 秒一次）
 *
 * OneNET 的属性上报是"按字段合并"的：这条报文只带 track_pos / player_state，
 * 不会影响其它属性的值和时间戳。用 QoS0，丢一帧无所谓。
 */
static void publish_progress(void)
{
    if (!s_connected || s_client == NULL) return;

    cJSON *root = cJSON_CreateObject();
    if (root == NULL) return;

    char id[16];
    snprintf(id, sizeof(id), "%u", (unsigned)++s_msg_id);
    cJSON_AddStringToObject(root, "id", id);
    cJSON_AddStringToObject(root, "version", "1.0");

    cJSON *p = cJSON_AddObjectToObject(root, "params");
    if (p != NULL) {
        ADD_NUM(p, "track_pos", (int)(mp3_player_get_position_ms() / 1000));
        ADD_NUM(p, "player_state", player_is_playing() ? (player_is_paused() ? 2 : 1) : 0);
    }

    char *json = cJSON_PrintUnformatted(root);
    if (json != NULL) {
        esp_mqtt_client_publish(s_client, s_topic_post, json, 0, 0, 0);
        cJSON_free(json);
    }
    cJSON_Delete(root);
}

/* -------------------------------------------------------------------------- */
/* 下发                                                                       */
/* -------------------------------------------------------------------------- */

/**
 * @brief 回复一条 set 消息
 *
 * @param id   平台下发报文里的 id，原样带回
 * @param code 200 表示执行成功
 */
static void reply_set(const char *id, int code)
{
    if (!s_connected || s_client == NULL) return;

    cJSON *r = cJSON_CreateObject();
    if (r == NULL) return;
    cJSON_AddStringToObject(r, "id", id);
    cJSON_AddNumberToObject(r, "code", code);
    cJSON_AddStringToObject(r, "msg", "ok");

    char *json = cJSON_PrintUnformatted(r);
    if (json != NULL) {
        esp_mqtt_client_publish(s_client, s_topic_set_reply, json, 0, 1, 0);
        cJSON_free(json);
    }
    cJSON_Delete(r);
}

/**
 * @brief 处理属性下发（音量 / 输出 / 播放 / 录音）
 *
 * cmd_seq 用来去重：平台可能重发同一条消息，序号不比上次大的直接忽略。
 * 执行完统一回 set_reply，再补报一次状态。
 *
 * @param data 报文内容（不一定以 '\0' 结尾）
 * @param len  报文长度
 */
static void handle_set(const char *data, int len)
{
    char buf[512];
    if (len <= 0 || len >= (int)sizeof(buf)) {
        ESP_LOGW(TAG, "下发报文长度异常(%d)，丢弃", len);
        return;
    }
    memcpy(buf, data, len);
    buf[len] = '\0';

    cJSON *root = cJSON_Parse(buf);
    if (root == NULL) {
        ESP_LOGW(TAG, "下发不是合法 JSON: %s", buf);
        return;
    }

    // id 可能是字符串也可能是数字
    char id[24] = "";
    cJSON *jid = cJSON_GetObjectItem(root, "id");
    if (cJSON_IsString(jid)) {
        snprintf(id, sizeof(id), "%s", jid->valuestring);
    } else if (cJSON_IsNumber(jid)) {
        snprintf(id, sizeof(id), "%d", (int)jid->valuedouble);
    }

    ESP_LOGI(TAG, "下发: %s", buf);

    cJSON *params = cJSON_GetObjectItem(root, "params");
    if (cJSON_IsObject(params)) {
        int seq = param_int(params, "cmd_seq", -1);
        bool fresh = true;
        if (seq >= 0) {
            fresh = ((uint32_t)seq > s_last_seq);
            s_last_seq = (uint32_t)seq;
        }
        if (!fresh) {
            ESP_LOGI(TAG, "cmd_seq=%d 重复，忽略执行", seq);
        } else {
            int vol = param_int(params, "volume", -1);
            if (vol >= 0 && vol <= 33) {
                mp3_player_set_volume((uint8_t)vol);
                ESP_LOGI(TAG, "音量 -> %d", vol);
                s_last_result = 0;
            }

            // 物模型 output：0=扬声器 1=耳机（枚举，用 switch 便于以后加档位）
            switch (param_int(params, "output", -1)) {
            case 0:
                mp3_player_set_output(MP3_OUTPUT_SPEAKER);
                ESP_LOGI(TAG, "输出 -> 扬声器");
                s_last_result = 0;
                break;
            case 1:
                mp3_player_set_output(MP3_OUTPUT_HEADPHONE);
                ESP_LOGI(TAG, "输出 -> 耳机");
                s_last_result = 0;
                break;
            default:
                break;
            }

            // 物模型 player_cmd：1=播放 2=停止 3=下一首 4=上一首 5=暂停
            esp_err_t r = ESP_OK;
            switch (param_int(params, "player_cmd", 0)) {
            case 1:
                r = player_play(0);
                break;
            case 2:
                player_stop();
                break;
            case 3:
                r = player_next();
                break;
            case 4:
                r = player_prev();
                break;
            case 5:
                r = player_pause();
                break;
            default:
                r = ESP_OK;  // 0=无 或未知值：什么都不做
                break;
            }
            if (r != ESP_OK) {
                ESP_LOGW(TAG, "player_cmd 执行失败: %s", esp_err_to_name(r));
                s_last_result = (r == ESP_ERR_INVALID_STATE) ? 2 : 1;
            }

            // 物模型 record_cmd：0=开始 1=停止
            switch (param_int(params, "record_cmd", -1)) {
            case 0:
                r = recoder_start();
                ESP_LOGI(TAG, "开始录音 -> %s", esp_err_to_name(r));
                s_last_result = (r == ESP_OK) ? 0 : 2;
                break;
            case 1:
                recoder_stop();
                ESP_LOGI(TAG, "停止录音");
                s_last_result = 0;
                break;
            default:
                break;
            }
        }
    }

    reply_set(id, 200);
    publish_state();
    /* 播放/录音是异步的（切挂载点、扫描、起任务都要时间），
     * 立刻补一次上报，让网页 1.5 秒内看到真实状态 */
    request_publish(1500);
    cJSON_Delete(root);
}

/* -------------------------------------------------------------------------- */
/* MQTT 事件                                                                  */
/* -------------------------------------------------------------------------- */

// 判断 ev->topic 是不是某个主题（ev->topic 不带 '\0'，不能直接 strcmp）
static bool topic_is(const char *t, int len, const char *ref)
{
    return t != NULL && len == (int)strlen(ref) && strncmp(t, ref, len) == 0;
}

/**
 * @brief 处理属性上报的应答
 *
 * 平台对上报是"整条校验"：只要有一个字段不在物模型里、或枚举值没定义，
 * 整条报文都会被拒（code != 200），设备侧完全无感——数据就悄悄不更新了。
 * 这里把拒绝原因打出来，省得对着"网页怎么不动了"发呆。
 *
 * @param data 应答报文
 * @param len  报文长度
 */
static void handle_post_reply(const char *data, int len)
{
    char buf[192];
    if (len <= 0 || len >= (int)sizeof(buf)) {
        return;
    }
    memcpy(buf, data, len);
    buf[len] = '\0';

    cJSON *root = cJSON_Parse(buf);
    if (root == NULL) {
        return;
    }

    cJSON *jc = cJSON_GetObjectItem(root, "code");
    int code = cJSON_IsNumber(jc) ? (int)jc->valuedouble : 0;
    if (code != 200) {
        cJSON *jm = cJSON_GetObjectItem(root, "msg");
        ESP_LOGE(TAG, "上报被平台拒绝 code=%d msg=%s",
                 code, cJSON_IsString(jm) ? jm->valuestring : "?");
        ESP_LOGE(TAG, "常见原因：物模型缺字段 / 枚举值没定义（例如 player_state 的 2=暂停）");
    }
    cJSON_Delete(root);
}

/**
 * @brief MQTT 事件回调（连接、断开、收数据、报错）
 */
static void mqtt_event_handler(void *args, esp_event_base_t base, int32_t id, void *data)
{
    esp_mqtt_event_handle_t ev = (esp_mqtt_event_handle_t)data;
    (void)args;
    (void)base;

    switch ((esp_mqtt_event_id_t)id) {
    case MQTT_EVENT_CONNECTED:
        s_connected = true;
        ESP_LOGI(TAG, "已连接 OneNET：%s", MQTT_URI);
        esp_mqtt_client_subscribe(s_client, s_topic_set, 1);
        esp_mqtt_client_subscribe(s_client, s_topic_post_reply, 0);
        publish_state();
        break;

    case MQTT_EVENT_DISCONNECTED:
        s_connected = false;
        ESP_LOGW(TAG, "连接断开（会自动重连）");
        break;

    case MQTT_EVENT_DATA:
        if (topic_is(ev->topic, ev->topic_len, s_topic_set)) {
            handle_set(ev->data, ev->data_len);
        } else if (topic_is(ev->topic, ev->topic_len, s_topic_post_reply)) {
            handle_post_reply(ev->data, ev->data_len);
        }
        break;

    case MQTT_EVENT_ERROR:
        if (ev->error_handle != NULL) {
            ESP_LOGE(TAG, "MQTT 错误: type=%d tls=0x%x stack=0x%x cert_flags=0x%x sock_errno=%d",
                     ev->error_handle->error_type,
                     ev->error_handle->esp_tls_last_esp_err,
                     ev->error_handle->esp_tls_stack_err,
                     ev->error_handle->esp_tls_cert_verify_flags,
                     ev->error_handle->esp_transport_sock_errno);
            ESP_LOGE(TAG, "cert_flags: 0x1=过期 0x4=CN不匹配 0x8=链不受信任 0x200=还没生效");
            ESP_LOGE(TAG, "若 stack=0x2700 且 cert_flags 非 0，是证书校验问题；否则看时间/内存");
        }
        break;

    default:
        break;
    }
}

/* -------------------------------------------------------------------------- */
/* 主任务                                                                      */
/* -------------------------------------------------------------------------- */

/**
 * @brief 连接 + 上报主循环
 *
 * 顺序：等 WiFi → SNTP 对时 → 拼主题 → 建客户端 → 连接
 *       → 之后按两档节奏上报（整包 30 秒、进度 1 秒）。
 */
static void onenet_task(void *arg)
{
    (void)arg;

    ESP_LOGI(TAG, "等待 WiFi 连接…");
    while (!wifi_manager_is_connected()) {
        vTaskDelay(pdMS_TO_TICKS(500));
    }

    /* 对时不是为了 token（token 现在写死在配置里），而是为了 TLS：
     * 服务器证书有效期是 2019–2049，设备时间是 1970 的话 mbedtls 会判
     * "证书还没生效"（BADCERT_FUTURE）。 */
    esp_sntp_setoperatingmode(ESP_SNTP_OPMODE_POLL);
    esp_sntp_setservername(0, "ntp.aliyun.com");
    esp_sntp_init();

    ESP_LOGI(TAG, "等待 SNTP 对时…");
    for (int i = 0; i < 60 && time(NULL) < TIME_VALID_AFTER; i++) {
        vTaskDelay(pdMS_TO_TICKS(500));
    }
    time_t now = time(NULL);
    if (now < TIME_VALID_AFTER) {
        ESP_LOGW(TAG, "SNTP 未同步（time=%ld），TLS 证书校验会失败", (long)now);
    } else {
        ESP_LOGI(TAG, "时间已同步: %ld", (long)now);
    }

    snprintf(s_topic_post, sizeof(s_topic_post),
             "$sys/%s/%s/thing/property/post", ONENET_PID, ONENET_DEV);
    snprintf(s_topic_post_reply, sizeof(s_topic_post_reply),
             "$sys/%s/%s/thing/property/post/reply", ONENET_PID, ONENET_DEV);
    snprintf(s_topic_set, sizeof(s_topic_set),
             "$sys/%s/%s/thing/property/set", ONENET_PID, ONENET_DEV);
    snprintf(s_topic_set_reply, sizeof(s_topic_set_reply),
             "$sys/%s/%s/thing/property/set_reply", ONENET_PID, ONENET_DEV);

    esp_mqtt_client_config_t cfg = {0};
    cfg.broker.address.uri = MQTT_URI;
    cfg.credentials.client_id = ONENET_DEV;
    cfg.credentials.username = ONENET_PID;
    // token 由外部工具生成，写在 onenet_mqtt.h 里
    cfg.credentials.authentication.password = ONENET_TOKEN;
    cfg.session.keepalive = 60;
    cfg.network.reconnect_timeout_ms = 5000;
    cfg.network.timeout_ms = 8000;
    cfg.task.stack_size = 6144;
    cfg.task.priority = 5;
    cfg.buffer.size = 1024;
    cfg.buffer.out_size = 1024;
    // 自签证书：必须显式给出，用根证书包会握手失败
    cfg.broker.verification.certificate = onenet_pem_start;
    cfg.broker.verification.certificate_len = (size_t)(onenet_pem_end - onenet_pem_start);
    /* 证书里 CN = "OneNET MQTTS"，且没有 SAN，
     * 而连接用的主机名是 mqttstls.heclouds.com —— 不显式指认 CN 的话
     * mbedtls 会判 CN 不匹配，握手失败（日志里 stack=0x2700）。 */
    cfg.broker.verification.common_name = "OneNET MQTTS";

    s_client = esp_mqtt_client_init(&cfg);
    if (s_client == NULL) {
        ESP_LOGE(TAG, "MQTT 客户端创建失败（多半是内存不够）");
        vTaskDelete(NULL);
        return;
    }
    esp_mqtt_client_register_event(s_client, ESP_EVENT_ANY_ID, mqtt_event_handler, NULL);
    esp_mqtt_client_start(s_client);

    /* 上报分两档：
     *   整包 state      —— 30 秒一次（另有补报请求时立即发）
     *   进度 track_pos  —— 播放中 1 秒一次、暂停 5 秒一次（只发这一个字段） */
    const uint32_t tick_ms = 500;
    uint32_t elapsed_full = 0;
    uint32_t elapsed_prog = 0;

    while (1) {
        if (s_pub_req) {
            uint32_t d = s_pub_delay_ms;
            s_pub_req = false;
            if (d > 0) {
                vTaskDelay(pdMS_TO_TICKS(d));
            }
            publish_state();
            elapsed_full = 0;
            elapsed_prog = 0;
            continue;
        }

        vTaskDelay(pdMS_TO_TICKS(tick_ms));
        elapsed_full += tick_ms;
        elapsed_prog += tick_ms;

        if (player_is_playing()) {
            uint32_t prog_interval = player_is_paused() ? PAUSED_REPORT_MS : PROGRESS_REPORT_MS;
            if (elapsed_prog >= prog_interval) {
                elapsed_prog = 0;
                publish_progress();
            }
        } else {
            elapsed_prog = 0;
        }

        if (elapsed_full >= REPORT_INTERVAL_MS) {
            elapsed_full = 0;
            publish_state();
        }
    }
}

/* -------------------------------------------------------------------------- */
/* 对外接口                                                                     */
/* -------------------------------------------------------------------------- */

/**
 * @brief 初始化：校验 token、起 MQTT 任务（非阻塞）
 *
 * @return ESP_OK 表示任务已创建，连接过程在后台进行
 */
esp_err_t onenet_mqtt_init(void)
{
    // 播放任务由本组件托管（云端下发播放/切歌都走它）
    player_init();

    if (strlen(ONENET_TOKEN) < 32) {
        ESP_LOGE(TAG, "还没填 token：编辑 components/onenet_mqtt/include/onenet_mqtt.h 的 ONENET_TOKEN");
        ESP_LOGE(TAG, "可以用 node web/tools/token.js 生成（把 et 设远一点）");
        return ESP_ERR_INVALID_STATE;
    }

    BaseType_t ok = xTaskCreate(onenet_task, "onenet", 4096, NULL, 4, NULL);
    if (!ok) {
        ESP_LOGE(TAG, "创建 onenet 任务失败");
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "已启动，等待联网");
    return ESP_OK;
}
