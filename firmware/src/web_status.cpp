/*
 * 本地 Web 状态页：手机连 CTV 后访问 http://192.168.4.1/
 * 单一 httpd 实例（80 端口），一页显示：中继/LED 状态 + 实时网速 + 立即重连。
 * 只监听 AP 侧（Host 白名单）。
 */
#include "web_status.h"

#include <cstdio>
#include <cstring>
#include <cstdint>
#include <string>

#include "esp_log.h"
#include "esp_http_server.h"
#include "esp_wifi.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "esp_random.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"

#include "portal_config.h"
#include "led_status.h"
#include "netmon.h"

static const char *TAG = "web_status";

/* main.cpp 里的只读状态（仅供展示）与 relay 统计接口 */
extern EventGroupHandle_t s_wifi_events;
extern esp_netif_t *s_sta_netif;
extern esp_netif_t *s_ap_netif;
extern uint32_t relay_auth_age_s(void);
extern uint32_t relay_force_reauth_count(void);

#define STA_IP_BIT           BIT0
#define NEED_LOGIN_BIT       BIT1
#define MANUAL_RECONNECT_BIT BIT2

/* 每次启动随机生成的重连令牌：防跨站伪造表单 POST（页面同源才能读到）。
   仅保护状态变更接口 /reconnect，不用于读取状态页。 */
static char s_web_token[9] = {0};

static const char *HTML_HEAD =
    "<!DOCTYPE html><html><head><meta charset='utf-8'>"
    "<meta name='viewport' content='width=device-width,initial-scale=1'>"
    "<title>CTV 校园网中继</title>"
    "<style>body{font-family:system-ui,sans-serif;background:#f5f5f5;margin:0;"
    "padding:16px;color:#222}card{display:block;background:#fff;border-radius:12px;"
    "padding:16px;margin-bottom:14px;box-shadow:0 1px 3px #ccc}"
    "h1{font-size:20px}h3{font-size:15px;margin:0 0 8px}"
    "table{width:100%;border-collapse:collapse;font-size:14px}"
    "td,th{padding:6px 4px;border-bottom:1px solid #eee;text-align:left}"
    ".ok{color:#0a0}.warn{color:#e80}.err{color:#d00}.del{color:#d00}"
    "label{display:block;margin:8px 0 4px;font-size:14px}"
    "input,button{font-size:15px;padding:8px;border:1px solid #ccc;border-radius:6px;"
    "box-sizing:border-box}input[type=text],input[type=number]{width:100%}"
    "button{background:#0a84ff;color:#fff;border:none;border-radius:6px;"
    "font-size:15px;padding:10px;width:100%;margin-top:6px}"
    ".tip{font-size:12px;color:#666}"
    ".rate{font-size:22px;font-weight:bold;margin:2px 0}"
    ".down{color:#0a84ff}.up{color:#e85d04}"
    "canvas{width:100%;height:180px;display:block;margin-top:8px}"
    ".legend{font-size:12px;color:#666;margin-top:4px}"
    "</style></head><body>"
    "<h1>CTV 校园网中继</h1>";

/* 网速折线图卡片：canvas + 原生 JS 定时拉取 /api/speed（不引 CDN，离线可用） */
static const char *HTML_SPEED =
    "<card><h3>实时网速</h3>"
    "<div class='rate down' id='rDown'>▼ -- KB/s</div>"
    "<div class='rate up' id='rUp'>▲ -- KB/s</div>"
    "<canvas id='chart' width='680' height='360'></canvas>"
    "<div class='legend'><span class='down'>■ 下行(下载)</span> &nbsp; "
    "<span class='up'>■ 上行(上传)</span> &nbsp; 最近 60 秒</div>"
    "<div class='tip'>每 2 秒自动刷新，无需手动操作</div></card>"
    "<script>"
    "function fmt(b){\"use strict\";if(b>=1048576)return(b/1048576).toFixed(2)+\" MB/s\";"
    "if(b>=1024)return(b/1024).toFixed(1)+\" KB/s\";return b+\" B/s\";}"
    "function draw(d,rx,tx){var c=document.getElementById('chart'),x=c.getContext('2d');"
    "var W=c.width,H=c.height,pad=28;x.clearRect(0,0,W,H);"
    "var n=rx.length;if(!n){x.fillStyle='#999';x.font='20px sans-serif';"
    "x.fillText('采集中...',W/2-50,H/2);return;}"
    "var mx=1;for(var i=0;i<n;i++){if(rx[i]>mx)mx=rx[i];if(tx[i]>mx)mx=tx[i];}"
    "mx=mx*1.15;x.strokeStyle='#ddd';x.lineWidth=1;"
    "for(var g=0;g<=4;g++){var y=pad+(H-2*pad)*g/4;x.beginPath();x.moveTo(pad,y);"
    "x.lineTo(W-pad,y);x.stroke();}"
    "function line(arr,color){x.strokeStyle=color;x.lineWidth=3;x.beginPath();"
    "for(var i=0;i<n;i++){var px=pad+(W-2*pad)*(n==1?0:i/(n-1));"
    "var py=H-pad-(H-2*pad)*(arr[i]/mx);if(i==0)x.moveTo(px,py);else x.lineTo(px,py);}"
    "x.stroke();}line(tx,'#e85d04');line(rx,'#0a84ff');"
    "x.fillStyle='#999';x.font='16px sans-serif';x.fillText(fmt(mx),2,pad+4);"
    "x.fillText('0',2,H-pad);}"
    "function poll(){fetch('/api/speed').then(function(r){return r.json();}).then(function(d){"
    "document.getElementById('rDown').textContent='▼ '+fmt(d.rx);"
    "document.getElementById('rUp').textContent='▲ '+fmt(d.tx);"
    "draw(d,d.rxh,d.txh);}).catch(function(e){});}"
    "poll();setInterval(poll,2000);"
    "</script>";

static const char *HTML_TAIL_HEAD =
    "<card><form action='/reconnect' method='post'>"
    "<input type='hidden' name='token' value='";

static const char *HTML_TAIL_BODY =
    "'><button type='submit'>立即重连校园网</button></form>"
    "<div class='tip'>点击后会轮换 STA MAC 并重新认证上游校园网，约 10~20 秒后恢复</div>"
    "</card></body></html>";

bool web_status_host_allowed(httpd_req_t *req)
{
    char host[128] = {0};
    if (httpd_req_get_hdr_value_str(req, "Host", host, sizeof(host)) != ESP_OK) {
        return false;  /* 无 Host 头一律拒绝 */
    }
    /* 只接受 AP 网关地址（可带端口）或裸 IP */
    if (strncmp(host, "192.168.4.1", 11) == 0) {
        char next = host[11];
        return next == '\0' || next == ':';
    }
    return false;
}

static void format_auth_age(uint32_t sec, char *out, size_t out_len)
{
    if (sec == UINT32_MAX) {
        snprintf(out, out_len, "—");
    } else if (sec < 60) {
        snprintf(out, out_len, "%lu 秒前", (unsigned long)sec);
    } else if (sec < 3600) {
        snprintf(out, out_len, "%lu 分 %lu 秒前",
                 (unsigned long)(sec / 60), (unsigned long)(sec % 60));
    } else {
        snprintf(out, out_len, "%lu 小时 %lu 分前",
                 (unsigned long)(sec / 3600), (unsigned long)((sec % 3600) / 60));
    }
}

/* 读取并校验 /reconnect 表单体里的 token=xxxxxxxx（最多 128 字节） */
static bool web_reconnect_token_ok(httpd_req_t *req)
{
    if (req->content_len <= 0 || req->content_len > 128) return false;

    char body[160] = {0};
    int total = 0;
    while (total < (int)req->content_len) {
        int r = httpd_req_recv(req, body + total, req->content_len - total);
        if (r == HTTPD_SOCK_ERR_TIMEOUT) continue;
        if (r <= 0) return false;
        total += r;
    }
    body[total] = '\0';

    const char *p = body;
    while (p && *p) {
        if (strncmp(p, "token=", 6) == 0) {
            const char *v = p + 6;
            const char *e = strchr(v, '&');
            size_t len = e ? (size_t)(e - v) : strlen(v);
            return len == 8 && strncmp(v, s_web_token, 8) == 0;
        }
        p = strchr(p, '&');
        if (p) p++;
    }
    return false;
}

static const char *state_text(LedState s)
{
    switch (s) {
        case LedState::NORMAL:       return "<span class='ok'>正常 · 绿常亮</span>";
        case LedState::RECONNECTING: return "<span class='warn'>重连中 · 橙快闪</span>";
        default:                     return "<span class='err'>异常 · 红慢闪</span>";
    }
}

static esp_err_t handle_root(httpd_req_t *req)
{
    if (!web_status_host_allowed(req)) {
        httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, "Forbidden");
        return ESP_OK;
    }

    std::string page = HTML_HEAD;
    char buf[2048] = {0};

    /* ===== 区块 1：运行状态 ===== */
    LedState led = led_status_get();
    EventBits_t bits = s_wifi_events ? xEventGroupGetBits(s_wifi_events) : 0;

    char ip[32] = "未连接";
    if (s_sta_netif) {
        esp_netif_ip_info_t info;
        if (esp_netif_get_ip_info(s_sta_netif, &info) == ESP_OK) {
            snprintf(ip, sizeof(ip), IPSTR, IP2STR(&info.ip));
        }
    }

    uint8_t clients = 0;
    wifi_sta_list_t sta_list;
    if (esp_wifi_ap_get_sta_list(&sta_list) == ESP_OK) {
        clients = sta_list.num;
    }

    snprintf(buf, sizeof(buf),
             "<card><h3>运行状态</h3><table>"
             "<tr><td>中继状态</td><td>%s</td></tr>"
             "<tr><td>STA IP</td><td>%s</td></tr>"
             "<tr><td>热点</td><td>%s（不显示密码）</td></tr>"
             "<tr><td>已连手机</td><td>%d</td></tr>"
             "<tr><td>已认证</td><td>%s</td></tr>"
             "<tr><td>运行时长</td><td>%u 秒</td></tr>"
             "<tr><td>空闲内存</td><td>%d KB</td></tr>"
             "</table></card>",
             state_text(led), ip, CFG_AP_SSID, clients,
             (bits & STA_IP_BIT) && !(bits & NEED_LOGIN_BIT) ? "是" : "否",
             (unsigned)(xTaskGetTickCount() / 1000),
             (int)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024));
    page += buf;

    /* ===== 区块 2：上游链路质量 ===== */
    wifi_ap_record_t ap = {};
    bool has_ap = (esp_wifi_sta_get_ap_info(&ap) == ESP_OK);
    char rssi_txt[16] = "—", ch_txt[8] = "—", bssid_txt[20] = "—";
    const char *bw_txt = "—";
    if (has_ap) {
        snprintf(rssi_txt, sizeof(rssi_txt), "%d", (int)ap.rssi);
        snprintf(ch_txt, sizeof(ch_txt), "%u", (unsigned)ap.primary);
        snprintf(bssid_txt, sizeof(bssid_txt), MACSTR, MAC2STR(ap.bssid));
        bw_txt = (ap.bandwidth == WIFI_BW40) ? "HT40" : "HT20";
    }
    char age_txt[40];
    format_auth_age(relay_auth_age_s(), age_txt, sizeof(age_txt));

    snprintf(buf, sizeof(buf),
             "<card><h3>上游链路</h3><table>"
             "<tr><td>信号强度</td><td>%s%s</td></tr>"
             "<tr><td>信道 / 带宽</td><td>%s / %s</td></tr>"
             "<tr><td>BSSID</td><td>%s</td></tr>"
             "<tr><td>最近认证</td><td>%s</td></tr>"
             "<tr><td>强制重认证</td><td>%u 次（本次启动）</td></tr>"
             "</table></card>",
             rssi_txt, has_ap ? " dBm" : "", ch_txt, bw_txt, bssid_txt,
             age_txt, (unsigned)relay_force_reauth_count());
    page += buf;

    /* ===== 区块 3：实时网速折线图 ===== */
    page += HTML_SPEED;

    /* ===== 区块 4：立即重连（带每次启动随机令牌） ===== */
    page += HTML_TAIL_HEAD;
    page += s_web_token;
    page += HTML_TAIL_BODY;

    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t err = httpd_resp_send(req, page.c_str(), page.size());
    if (err != ESP_OK) ESP_LOGW(TAG, "发送页面失败: %s", esp_err_to_name(err));
    return ESP_OK;
}

/* 网速数据：当前速率 + 最近 60 秒历史（JSON） */
static esp_err_t handle_speed(httpd_req_t *req)
{
    if (!web_status_host_allowed(req)) {
        httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, "Forbidden");
        return ESP_OK;
    }

    uint32_t rxh[NETMON_HISTORY], txh[NETMON_HISTORY];
    size_t n = netmon::history(rxh, txh, NETMON_HISTORY);

    /* JSON 在堆上生成，避免占用 httpd 的 8KB 栈 */
    std::string json = "{\"rx\":" + std::to_string(netmon::rx_rate()) +
                       ",\"tx\":" + std::to_string(netmon::tx_rate()) +
                       ",\"rxh\":[";
    char buf[48];
    for (size_t i = 0; i < n; i++) {
        snprintf(buf, sizeof(buf), "%s%u", i ? "," : "", (unsigned)rxh[i]);
        json += buf;
    }
    json += "],\"txh\":[";
    for (size_t i = 0; i < n; i++) {
        snprintf(buf, sizeof(buf), "%s%u", i ? "," : "", (unsigned)txh[i]);
        json += buf;
    }
    json += "]}";

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_send(req, json.c_str(), json.size());
    return ESP_OK;
}

/* 浏览器打开页面会自动请求 /favicon.ico，给个空响应避免 404 噪音干扰排查 */
static esp_err_t handle_favicon(httpd_req_t *req)
{
    httpd_resp_set_status(req, "204 No Content");
    httpd_resp_send(req, NULL, 0);
    return ESP_OK;
}

static esp_err_t handle_reconnect(httpd_req_t *req)
{
    if (!web_status_host_allowed(req)) {
        httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, "Forbidden");
        return ESP_OK;
    }
    if (!web_reconnect_token_ok(req)) {
        ESP_LOGW(TAG, "Web 重连请求缺少或携带错误的 token，已拒绝");
        httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, "Forbidden: invalid token");
        return ESP_OK;
    }
    /* 不在 httpd 任务里断连/延时，只通知 relay_task 异步执行完整重认证 */
    if (s_wifi_events) {
        ESP_LOGI(TAG, "Web 触发立即重连（已校验令牌，交由 relay_task 执行换会话）");
        xEventGroupSetBits(s_wifi_events, MANUAL_RECONNECT_BIT);
    } else {
        ESP_LOGW(TAG, "Web 触发重连失败：事件组尚未初始化");
    }

    httpd_resp_set_status(req, "303 See Other");
    httpd_resp_set_hdr(req, "Location", "/");
    httpd_resp_send(req, NULL, 0);
    return ESP_OK;
}

void web_status_init(void)
{
    /* 生成每次启动唯一的重连令牌（8 位十六进制） */
    uint32_t rnd = esp_random();
    if (rnd == 0) rnd = 0xA5C3F19Du;
    snprintf(s_web_token, sizeof(s_web_token), "%08lx", (unsigned long)rnd);

    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = 80;
    config.max_uri_handlers = 6;  /* 实际 4 个 URI：/、/reconnect、/api/speed、/favicon.ico */
    config.stack_size = 12288;  /* 页面用 std::string 拼接，需留足栈 */
    config.task_priority = 4;  /* 低于 relay_task 的 5 */

    httpd_handle_t server = NULL;
    esp_err_t err = httpd_start(&server, &config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "启动 Web 服务器失败: %s", esp_err_to_name(err));
        return;
    }

    httpd_uri_t uri_root = {"/", HTTP_GET, handle_root, NULL};
    httpd_uri_t uri_reconnect = {"/reconnect", HTTP_POST, handle_reconnect, NULL};
    httpd_uri_t uri_speed = {"/api/speed", HTTP_GET, handle_speed, NULL};
    httpd_uri_t uri_favicon = {"/favicon.ico", HTTP_GET, handle_favicon, NULL};
    httpd_register_uri_handler(server, &uri_root);
    httpd_register_uri_handler(server, &uri_reconnect);
    httpd_register_uri_handler(server, &uri_speed);
    httpd_register_uri_handler(server, &uri_favicon);

    ESP_LOGI(TAG, "Web 状态页: http://192.168.4.1/");
}
