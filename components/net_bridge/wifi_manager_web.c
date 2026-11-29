/**
 * @file wifi_manager_web.c
 * @brief Wi-Fi 配网网页（浏览器访问 http://192.168.7.1）
 *
 * ============================ 为什么要自己写页面 ============================
 * thorrak/esp_wifi_config 自带的 Web UI（注册在 "/"）功能太简陋 —— 它的 JS 里
 * 只有提交 SSID/密码，**完全没有状态轮询**：
 *
 *      await fetch('/api/wifi/networks', {...});
 *      await fetch('/api/wifi/connect',  {...});
 *      msg('Connecting to xxx...');     // ← 就到这里，永远不会再更新
 *
 * 所以用户点了"连接"之后页面会永久停在 "Connecting to ..."，看不到连接结果。
 *
 * 本模块的做法：把库注册的 "/" 摘掉，换成我们自己的页面 —— 它会轮询
 * /status，正确显示「连接中 / 已连接 + IP + 信号强度 / 失败原因」。
 *
 * 注意：库的 REST API（/api/wifi/...）保持不动，我们只是接管了 "/" 这一个路径。
 * ==========================================================================
 */

#include "net_bridge.h"

#include <string.h>
#include <stdio.h>
#include <stdbool.h>

#include "esp_log.h"
#include "esp_http_server.h"
#include "esp_wifi.h"

#include "esp_wifi_config.h"

static const char *TAG = "wifi_web";

static httpd_handle_t s_httpd = NULL;

/* --------------------------------------------------------------------------
 * 小工具
 * ------------------------------------------------------------------------ */

static int hex_val(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// 就地 URL 解码（%XX → 字符，'+' → 空格）
static void url_decode_inplace(char *s)
{
    char *dst = s;
    for (char *src = s; *src != '\0'; src++) {
        if (*src == '+') {
            *dst++ = ' ';
        } else if (*src == '%' && hex_val(src[1]) >= 0 && hex_val(src[2]) >= 0) {
            *dst++ = (char)((hex_val(src[1]) << 4) | hex_val(src[2]));
            src += 2;
        } else {
            *dst++ = *src;
        }
    }
    *dst = '\0';
}

// 从 urlencoded 表单里取某个 key 的值（自动 URL 解码）
static bool form_get_value(const char *body, const char *key, char *out, size_t out_len)
{
    if (body == NULL || key == NULL || out == NULL || out_len == 0) {
        return false;
    }
    out[0] = '\0';

    size_t klen = strlen(key);
    const char *p = body;
    while (p != NULL && *p != '\0') {
        const char *amp = strchr(p, '&');
        size_t seg_len  = amp ? (size_t)(amp - p) : strlen(p);
        const char *eq  = memchr(p, '=', seg_len);
        if (eq != NULL) {
            size_t name_len = (size_t)(eq - p);
            if (name_len == klen && strncmp(p, key, klen) == 0) {
                size_t vlen = seg_len - name_len - 1;
                if (vlen >= out_len) {
                    vlen = out_len - 1;
                }
                memcpy(out, eq + 1, vlen);
                out[vlen] = '\0';
                url_decode_inplace(out);
                return true;
            }
        }
        p = amp ? amp + 1 : NULL;
    }
    return false;
}

// HTML 转义（SSID 是外部输入，直接拼进页面会有注入风险）
static void html_escape(const char *in, char *out, size_t out_len)
{
    size_t o = 0;
    for (const char *p = in; *p != '\0' && o + 8 < out_len; p++) {
        switch (*p) {
        case '<':  o += snprintf(out + o, out_len - o, "&lt;");   break;
        case '>':  o += snprintf(out + o, out_len - o, "&gt;");   break;
        case '&':  o += snprintf(out + o, out_len - o, "&amp;");  break;
        case '"':  o += snprintf(out + o, out_len - o, "&quot;"); break;
        case '\'': o += snprintf(out + o, out_len - o, "&#39;");  break;
        default:   out[o++] = *p; break;
        }
    }
    out[o] = '\0';
}

// JSON 字符串转义（同样因为 SSID 是外部输入）
static void json_escape(const char *in, char *out, size_t out_len)
{
    size_t o = 0;
    for (const char *p = in; *p != '\0' && o + 8 < out_len; p++) {
        if (*p == '"' || *p == '\\') {
            out[o++] = '\\';
            out[o++] = *p;
        } else if ((unsigned char)*p < 0x20) {
            o += snprintf(out + o, out_len - o, "\\u%04x", *p);
        } else {
            out[o++] = *p;
        }
    }
    out[o] = '\0';
}

/* --------------------------------------------------------------------------
 * 页面（分三段发送，避免大缓冲）
 * ------------------------------------------------------------------------ */

static const char PAGE_HEAD[] =
    "<!DOCTYPE html><html lang=\"zh\"><head><meta charset=\"utf-8\">"
    "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
    "<title>ESP32-S3 配网</title><style>"
    "body{font-family:-apple-system,'Segoe UI',sans-serif;max-width:460px;"
    "margin:2.5em auto;padding:0 1.2em;color:#222}"
    "h1{font-size:1.35em;margin-bottom:.2em}"
    "p.sub{color:#888;font-size:.85em;margin-top:0}"
    "label{display:block;margin:.9em 0 .25em;font-size:.9em;color:#444}"
    "input,button{width:100%;padding:.65em;box-sizing:border-box;font-size:1em;"
    "border:1px solid #ccc;border-radius:6px}"
    "button{margin-top:1.2em;background:#2d7d5a;color:#fff;border:0;cursor:pointer}"
    "button:active{background:#24614a}"
    "#msg{margin-top:1.2em;font-size:.9em;color:#333;white-space:pre-wrap;line-height:1.5}"
    "</style></head><body>"
    "<h1>ESP32-S3 网络配置</h1>"
    "<p class=\"sub\">选择 Wi-Fi 并输入密码，连接成功后本机即可通过 USB 网卡上网。</p>"
    "<label for=\"ssid\">Wi-Fi 名称 (SSID)</label>"
    "<input id=\"ssid\" list=\"ssids\" placeholder=\"选择或直接输入 SSID\" autocomplete=\"off\">"
    "<datalist id=\"ssids\">";

static const char PAGE_MID[] = "</datalist>"
    "<label for=\"pw\">密码</label>"
    "<input id=\"pw\" type=\"text\" placeholder=\"没有密码就留空\" autocomplete=\"off\">"
    "<button onclick=\"doConnect()\">连接</button>"
    "<button onclick=\"location.href='/?scan=1'\" "
    "style=\"background:#666;margin-top:.5em\">重新扫描 Wi-Fi</button>"
    "<div id=\"msg\"></div>"
    "<script>\n"
    "function show(t){document.getElementById('msg').textContent=t;}\n"
    "function doConnect(){\n"
    "  var s=document.getElementById('ssid').value.trim();\n"
    "  var p=document.getElementById('pw').value;\n"
    "  if(!s){show('请选择或输入 SSID');return;}\n"
    "  show('正在提交…');\n"
    "  fetch('/connect',{method:'POST',\n"
    "    headers:{'Content-Type':'application/x-www-form-urlencoded'},\n"
    "    body:'ssid='+encodeURIComponent(s)+'&password='+encodeURIComponent(p)})\n"
    "   .then(function(r){return r.json();})\n"
    "   .then(function(j){show('已提交，正在连接 '+s+' …');setTimeout(poll,1200);})\n"
    "   .catch(function(e){show('提交失败: '+e);});\n"
    "}\n"
    "function poll(){\n"
    "  fetch('/status').then(function(r){return r.json();}).then(function(j){\n"
    "    if(j.state==='connected'){\n"
    "      show('✓ 已连接: '+j.ssid+'\\nIP: '+j.ip+'\\n信号: '+j.rssi+' dBm\\n现在可以通过 USB 网卡上网了。');\n"
    "    }else if(j.state==='connecting'){\n"
    "      show('正在连接 '+j.ssid+' …');setTimeout(poll,1500);\n"
    "    }else{\n"
    "      var x = (j.hint ? ('\\n原因: '+j.hint) : '');\n"
    "      show('未连接'+x);setTimeout(poll,2500);\n"
    "    }\n"
    "  }).catch(function(){});\n"
    "}\n"
    "poll();\n"
    "</script></body></html>";

/* --------------------------------------------------------------------------
 * 路由处理
 * ------------------------------------------------------------------------ */

/**
 * @brief GET / —— 配网页面
 *
 * 用 esp_wifi_scan 扫附近 AP 填进 <datalist>；用户也可以手动输入隐藏 SSID。
 */
static esp_err_t root_get_handler(httpd_req_t *req)
{
    /* 扫描结果做缓存 —— Wi-Fi 扫描是阻塞操作，要 1~3 秒，而且会短暂打断 STA 连接。
     * 只在首次访问（或显式带 ?scan=1）时才真正扫，之后直接用缓存。 */
    static wifi_ap_record_t s_records[20];
    static uint16_t         s_count   = 0;
    static bool             s_scanned = false;

    char query[32];
    bool force_scan = (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK
                       && strstr(query, "scan=1") != NULL);

    if (!s_scanned || force_scan) {
        uint16_t n = sizeof(s_records) / sizeof(s_records[0]);
        if (esp_wifi_scan_start(NULL, true) == ESP_OK) {
            esp_wifi_scan_get_ap_records(&n, s_records);
            s_count   = n;
            s_scanned = true;
        } else {
            ESP_LOGW(TAG, "扫描失败");
        }
    }

    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_sendstr_chunk(req, PAGE_HEAD);

    char opt[200];
    for (uint16_t i = 0; i < s_count; i++) {
        if (s_records[i].ssid[0] == '\0') {
            continue;
        }
        char safe[160];
        html_escape((const char *)s_records[i].ssid, safe, sizeof(safe));
        snprintf(opt, sizeof(opt), "<option value=\"%s\">%d dBm</option>",
                 safe, (int)s_records[i].rssi);
        httpd_resp_sendstr_chunk(req, opt);
    }

    httpd_resp_sendstr_chunk(req, PAGE_MID);
    httpd_resp_sendstr_chunk(req, NULL);   // NULL = 结束分块响应
    return ESP_OK;
}

/**
 * @brief POST /connect —— 提交 SSID/密码
 */
static esp_err_t connect_post_handler(httpd_req_t *req)
{
    /* 最坏情况：SSID 32 字节 + 密码 64 字节，URL 编码后各膨胀到 3 倍
     * （约 96 + 192 字节），再加字段名，总共可能接近 300 字节。
     * 开 256 会把合法的长凭据误判为 bad content length，故留到 512。 */
    char body[512];
    int total = req->content_len;

    if (total <= 0 || total >= (int)sizeof(body)) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad content length");
        return ESP_FAIL;
    }

    int got = 0;
    while (got < total) {
        int r = httpd_req_recv(req, body + got, total - got);
        if (r <= 0) {
            if (r == HTTPD_SOCK_ERR_TIMEOUT) {
                continue;
            }
            httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "recv failed");
            return ESP_FAIL;
        }
        got += r;
    }
    body[total] = '\0';   // 请求体不是 C 字符串，要自己补结束符

    char ssid[33]     = { 0 };
    char password[64] = { 0 };
    if (!form_get_value(body, "ssid", ssid, sizeof(ssid)) || ssid[0] == '\0') {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "missing ssid");
        return ESP_FAIL;
    }
    form_get_value(body, "password", password, sizeof(password));

    ESP_LOGI(TAG, "收到配网请求: ssid=\"%s\"", ssid);

    wifi_network_t net = { 0 };
    strncpy(net.ssid, ssid, sizeof(net.ssid) - 1);
    strncpy(net.password, password, sizeof(net.password) - 1);
    net.priority = 10;

    // 已存在同名网络时 add 会返回 INVALID_STATE，此时改为更新密码
    esp_err_t err = wifi_cfg_add_network(&net);
    if (err == ESP_ERR_INVALID_STATE) {
        err = wifi_cfg_update_network(&net);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "保存网络失败: %s", esp_err_to_name(err));
    }

    wifi_cfg_connect(ssid);

    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, "{\"ok\":true,\"result\":\"connecting\"}");
    return ESP_OK;
}

/**
 * @brief GET /status —— 状态 JSON，前端轮询
 *
 * hint 里给出失败原因，便于用户判断是密码错还是信号弱。
 */
static esp_err_t status_get_handler(httpd_req_t *req)
{
    wifi_status_t st = { 0 };
    wifi_cfg_get_status(&st);

    const char *state_str = "disconnected";
    if (st.state == WIFI_STATE_CONNECTED) {
        state_str = "connected";
    } else if (st.state == WIFI_STATE_CONNECTING) {
        state_str = "connecting";
    }

    char safe_ssid[200];
    json_escape(st.ssid, safe_ssid, sizeof(safe_ssid));

    // 缓冲要够大：ssid 转义后最长约 192 字节 + hint 约 100 字节 + 其它字段
    char json[512];
    snprintf(json, sizeof(json),
             "{\"state\":\"%s\",\"ssid\":\"%s\",\"ip\":\"%s\",\"rssi\":%d,\"hint\":\"%s\"}",
             state_str, safe_ssid, st.ip, (int)st.rssi,
             st.state == WIFI_STATE_DISCONNECTED ? "连不上：可能是密码错误、信号弱或该网络是 5GHz（ESP32 只支持 2.4GHz）" : "");

    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, json);
    return ESP_OK;
}

static const httpd_uri_t s_uri_root = {
    .uri     = "/",
    .method  = HTTP_GET,
    .handler = root_get_handler,
};

static const httpd_uri_t s_uri_connect = {
    .uri     = "/connect",
    .method  = HTTP_POST,
    .handler = connect_post_handler,
};

static const httpd_uri_t s_uri_status = {
    .uri     = "/status",
    .method  = HTTP_GET,
    .handler = status_get_handler,
};

/* ==========================================================================
 * 对外接口
 * ========================================================================== */

esp_err_t wifi_manager_web_start(void)
{
    if (s_httpd != NULL) {
        return ESP_OK;
    }

    httpd_handle_t server = wifi_cfg_get_httpd();
    if (server == NULL) {
        ESP_LOGE(TAG, "拿不到 esp_wifi_config 的 httpd，配网页无法启动");
        return ESP_ERR_INVALID_STATE;
    }
    s_httpd = server;

    /* ★ 关键一步：把库自带那个"没有状态轮询"的简陋页面摘掉，
     *   否则它会一直占着 "/"，我们的页面永远轮不到。
     *   （库只在 provisioning 活跃时才注册它，所以这里失败也无妨。） */
    if (httpd_unregister_uri_handler(s_httpd, "/", HTTP_GET) == ESP_OK) {
        ESP_LOGI(TAG, "已接管库自带的 \"/\" 页面");
    }

    esp_err_t err = httpd_register_uri_handler(s_httpd, &s_uri_root);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "注册 / 失败: %s", esp_err_to_name(err));
    }
    err = httpd_register_uri_handler(s_httpd, &s_uri_connect);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "注册 /connect 失败: %s", esp_err_to_name(err));
    }
    err = httpd_register_uri_handler(s_httpd, &s_uri_status);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "注册 /status 失败: %s", esp_err_to_name(err));
    }

    ESP_LOGI(TAG, "配网页面已就绪：浏览器打开 http://192.168.7.1");
    return ESP_OK;
}

void wifi_manager_web_stop(void)
{
    if (s_httpd == NULL) {
        return;
    }
    httpd_unregister_uri_handler(s_httpd, s_uri_root.uri,    s_uri_root.method);
    httpd_unregister_uri_handler(s_httpd, s_uri_connect.uri, s_uri_connect.method);
    httpd_unregister_uri_handler(s_httpd, s_uri_status.uri,  s_uri_status.method);
    s_httpd = NULL;
}
