/*
 * 本地 Web 状态+配置页：手机连热点后访问 http://192.168.4.1/
 * 单一 httpd 实例（80 端口），一页显示：中继/LED 状态 + 每日推送配置 + 立即重连。
 * 只监听 AP 侧（Host 白名单）。
 */
#include "web_status.h"

#include <cstdio>
#include <cstring>
#include <string>

#include "esp_log.h"
#include "esp_http_server.h"
#include "esp_wifi.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"

#include "portal_config.h"
#include "led_status.h"
#include "web_config.h"
#include "push_config.h"
#include "netmon.h"

static const char *TAG = "web_status";

/* main.cpp 里的只读状态（仅供展示，不修改） */
extern EventGroupHandle_t s_wifi_events;
extern esp_netif_t *s_sta_netif;
extern esp_netif_t *s_ap_netif;

#define STA_IP_BIT      BIT0
#define NEED_LOGIN_BIT  BIT1

static const char *HTML_HEAD =
    "<!DOCTYPE html><html><head><meta charset='utf-8'>"
    "<meta name='viewport' content='width=device-width,initial-scale=1'>"
    "<title>校园网中继 · 每日推送</title>"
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
    "<h1>校园网中继</h1>";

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

static const char *HTML_TAIL =
    "<card><form action='/reconnect' method='post'>"
    "<button type='submit'>立即重连校园网</button></form>"
    "<div class='tip'>点击后会断开并重连上游 Wi-Fi，约 10~20 秒后恢复</div>"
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

static std::string html_escape(const std::string &s)
{
    std::string out;
    for (char c : s) {
        switch (c) {
            case '&': out += "&amp;";  break;
            case '<': out += "&lt;";   break;
            case '>': out += "&gt;";   break;
            case '"': out += "&quot;"; break;
            default:  out += c;
        }
    }
    return out;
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

    /* ===== 区块 1.5：实时网速折线图 ===== */
    page += HTML_SPEED;

    /* ===== 区块 2：每日推送配置 ===== */
    std::string key = html_escape(push_config::get_sendkey());
    std::string bark_url = html_escape(push_config::get_bark_server());
    std::string bark_key = html_escape(push_config::get_bark_key());
    const char *en  = push_config::get_push_enabled() ? "checked" : "";
    const char *tip = push_config::get_include_tip()   ? "checked" : "";

    snprintf(buf, sizeof(buf),
             "<card><h3>Server酱 SendKey</h3>"
             "<form action='/savekey' method='post'>"
             "<label>SendKey（SCT 开头）</label>"
             "<input type='text' name='key' value='%s'>"
             "<div class='tip'>在 sct.ftqq.com 微信扫码获取，填这里不用烧录</div>"
             "<button type='submit'>保存 SendKey</button></form></card>"
             "<card><h3>Bark 推送到 iPhone</h3>"
             "<form action='/savebark' method='post'>"
             "<label>设备 Key</label>"
             "<input type='text' name='key' value='%s' placeholder='Bark App 里复制的 key'>"
             "<label>服务端地址（自建可改，留空用官方）</label>"
             "<input type='text' name='server' value='%s' placeholder='https://api.day.app'>"
             "<div class='tip'>App Store 装 Bark → 打开 App 复制推送 URL 里的 key → 填上面保存。"
             "每日速览和中继断网/恢复都会进 iPhone 通知栏</div>"
             "<button type='submit'>保存 Bark 配置</button></form></card>"
             "<card><h3>推送选项</h3>"
             "<form action='/saveopts' method='post'>"
             "<label><input type='checkbox' name='enabled' %s> 启用每日推送</label>"
             "<label><input type='checkbox' name='tip' %s> 附带每日金句</label>"
             "<button type='submit'>保存选项</button></form></card>"
             "<card><h3>纪念日 / 生日</h3><table>"
             "<tr><th>名称</th><th>月</th><th>日</th><th>农历</th><th></th></tr>",
             key.c_str(), bark_key.c_str(), bark_url.c_str(), en, tip);
    page += buf;

    int count = push_config::get_occasion_count();
    for (int i = 0; i < count; i++) {
        push_config::Occasion occ;
        if (!push_config::get_occasion(i, occ)) continue;
        std::string safe_name = html_escape(occ.name);  /* 名称做 HTML 转义（B 板漏了） */
        snprintf(buf, sizeof(buf),
                 "<tr><td>%s</td><td>%d</td><td>%d</td><td>%s</td>"
                 "<td><a class='del' href='/del?i=%d'>删除</a></td></tr>",
                 safe_name.c_str(), occ.month, occ.day, occ.lunar ? "是" : "否", i);
        page += buf;
    }
    if (count == 0) page += "<tr><td colspan='5'>暂无，请在下方添加</td></tr>";

    page += "</table>"
            "<form action='/add' method='post'>"
            "<label>新增</label><input type='text' name='name' placeholder='如: 妈妈生日'>"
            "<label>月</label><input type='number' name='month' min='1' max='12'>"
            "<label>日</label><input type='number' name='day' min='1' max='31'>"
            "<label><input type='checkbox' name='lunar'> 农历</label>"
            "<button type='submit'>添加</button></form>"
            "<form action='/test' method='post'>"
            "<button type='submit'>立即测试推送一次</button></form></card>";

    page += HTML_TAIL;

    httpd_resp_set_type(req, "text/html; charset=utf-8");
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
    ESP_LOGI(TAG, "Web 触发立即重连");
    esp_wifi_disconnect();
    vTaskDelay(pdMS_TO_TICKS(1000));
    esp_wifi_connect();

    httpd_resp_set_status(req, "303 See Other");
    httpd_resp_set_hdr(req, "Location", "/");
    httpd_resp_send(req, NULL, 0);
    return ESP_OK;
}

void web_status_init(void)
{
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = 80;
    config.max_uri_handlers = 12;  /* 实际 10 个 URI（含 /api/speed、/savebark、/favicon.ico） */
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

    /* 推送配置 handler 挂到同一个 httpd 实例 */
    esp_err_t reg = web_config::register_handlers(server);
    if (reg != ESP_OK) {
        ESP_LOGE(TAG, "推送配置 handler 注册失败: %s", esp_err_to_name(reg));
    }

    ESP_LOGI(TAG, "Web 状态+配置页: http://192.168.4.1/");
}
