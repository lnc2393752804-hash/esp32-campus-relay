/*
 * 本地 Web 状态+配置页：手机连 SoftAP 后访问 http://192.168.4.1/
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
    ".tip{font-size:12px;color:#666}</style></head><body>"
    "<h1>校园网中继</h1>";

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
    char buf[768] = {0};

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

    /* ===== 区块 2：每日推送配置 ===== */
    std::string key = html_escape(push_config::get_sendkey());
    const char *en  = push_config::get_push_enabled() ? "checked" : "";
    const char *tip = push_config::get_include_tip()   ? "checked" : "";

    snprintf(buf, sizeof(buf),
             "<card><h3>Server酱 SendKey</h3>"
             "<form action='/savekey' method='post'>"
             "<label>SendKey（SCT 开头）</label>"
             "<input type='text' name='key' value='%s'>"
             "<div class='tip'>在 sct.ftqq.com 微信扫码获取，填这里不用烧录</div>"
             "<button type='submit'>保存 SendKey</button></form></card>"
             "<card><h3>推送选项</h3>"
             "<form action='/saveopts' method='post'>"
             "<label><input type='checkbox' name='enabled' %s> 启用每日推送</label>"
             "<label><input type='checkbox' name='tip' %s> 附带每日金句</label>"
             "<button type='submit'>保存选项</button></form></card>"
             "<card><h3>纪念日 / 生日</h3><table>"
             "<tr><th>名称</th><th>月</th><th>日</th><th>农历</th><th></th></tr>",
             key.c_str(), en, tip);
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
    config.max_uri_handlers = 8;  /* 实际 7 个 URI，留 1 个余量 */
    config.stack_size = 8192;
    config.task_priority = 4;  /* 低于 relay_task 的 5 */

    httpd_handle_t server = NULL;
    esp_err_t err = httpd_start(&server, &config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "启动 Web 服务器失败: %s", esp_err_to_name(err));
        return;
    }

    httpd_uri_t uri_root = {"/", HTTP_GET, handle_root, NULL};
    httpd_uri_t uri_reconnect = {"/reconnect", HTTP_POST, handle_reconnect, NULL};
    httpd_register_uri_handler(server, &uri_root);
    httpd_register_uri_handler(server, &uri_reconnect);

    /* 推送配置 handler 挂到同一个 httpd 实例 */
    esp_err_t reg = web_config::register_handlers(server);
    if (reg != ESP_OK) {
        ESP_LOGE(TAG, "推送配置 handler 注册失败: %s", esp_err_to_name(reg));
    }

    ESP_LOGI(TAG, "Web 状态+配置页: http://192.168.4.1/");
}
