/*
 * ESP32-S3 校园网 Portal 中继
 * ------------------------------------------------------------------
 * STA 连接开放校园网（SSID 见 portal_config.h）-> 模拟 WISPr/AILK Portal 登录
 * -> SoftAP 供手机连接 -> AP 侧 NAPT + DNS 转发到 STA 侧。
 *
 * 认证流程（抓包得到，token 每次登录页动态生成）：
 *   1. GET 探测 URL -> 302 + WISPr XML，取出 <NextURL>
 *   2. 跟随 302 到 https 登录页，解析 portalLogin token / form action
 *   3. POST 表单（带登录页下发的 Cookie）完成认证
 *   4. 再探测一次确认 204，之后每 60 秒保活检测，掉线自动重新登录
 */

#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <stdlib.h>
#include <ctype.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "esp_log.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_netif_net_stack.h"
#include "esp_mac.h"
#include "esp_wifi.h"
#include "esp_http_client.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "lwip/inet.h"

#include "portal_config.h"
#include "web_status.h"
#include "led_status.h"
#include "netmon.h"

static const char *TAG = "campus_relay";

#define STA_IP_BIT           BIT0
#define NEED_LOGIN_BIT       BIT1
#define MANUAL_RECONNECT_BIT BIT2  /* Web 页请求立即重连：由 relay_task 执行，不阻塞 httpd */
#define STA_DOWN_BIT         BIT3  /* STA 已断开：唤醒在线等待，尽快发起重连 */

/* 供 web_status.cpp 只读展示（本文件仍只在这里写） */
EventGroupHandle_t s_wifi_events;
esp_netif_t *s_sta_netif = NULL;
esp_netif_t *s_ap_netif = NULL;
static bool s_network_down = false;
/* 最近一次 portal_login_once 是否因探测 204 直接放行（说明复用了已有会话，
   没有真正 POST 登录）；定期重认证时据此判断是否需要再换 MAC 重试 */
static bool s_login_skipped = false;

/* 认证计时与重认证计数：仅 relay_task 写，Web 任务只读（32 位对齐读写原子） */
static TickType_t s_last_auth_tick = 0;
static bool s_auth_timer_valid = false;
static uint32_t s_force_reauth_count = 0;

/* 最近一次认证距现在多少秒；尚未认证/正在重认证返回 UINT32_MAX */
uint32_t relay_auth_age_s(void)
{
    if (!s_auth_timer_valid) return UINT32_MAX;
    return (uint32_t)((xTaskGetTickCount() - s_last_auth_tick) *
                      portTICK_PERIOD_MS / 1000);
}

uint32_t relay_force_reauth_count(void)
{
    return s_force_reauth_count;
}

/* HTTP 响应缓冲区放在静态区，避免大数组压爆任务栈 */
static char s_page[16384];
static char s_body[4096];

/* 简易 Cookie jar 与当前请求的接收缓冲 */
static char s_cookie[512];
static char s_location[1024];
static char *s_out_buf = NULL;
static size_t s_out_len = 0;
static size_t s_out_used = 0;

/* --------------------------- 小工具 --------------------------- */

/* 日志脱敏：账号只留前 3 后 4 位，手机号打码 */
static const char *mask_account(const char *s)
{
    static char buf[64];
    size_t n = strlen(s);
    if (n <= 7) return "****";
    snprintf(buf, sizeof(buf), "%.*s****%s", 3, s, s + n - 4);
    return buf;
}

static const char *mask_phone_in_text(const char *s)
{
    static char buf[256];
    size_t j = 0;
    size_t n = strlen(s);
    for (size_t i = 0; i < n && j < sizeof(buf) - 8; i++) {
        if (isdigit((unsigned char)s[i]) &&
            i + 11 <= n && strspn(s + i, "0123456789") >= 11) {
            size_t k = 0;
            while (k < 11 && j < sizeof(buf) - 8) {
                buf[j++] = (k < 3 || k >= 7) ? s[i + k] : '*';
                k++;
            }
            i += 10;
        } else {
            buf[j++] = s[i];
        }
    }
    buf[j] = '\0';
    return buf;
}

static void safe_copy(char *dst, size_t dst_len, const char *src, size_t src_len)
{
    if (dst_len == 0) return;
    if (src_len >= dst_len) src_len = dst_len - 1;
    memcpy(dst, src, src_len);
    dst[src_len] = '\0';
}

static bool extract_between(const char *src, const char *start_tag,
                            const char *end_tag, char *out, size_t out_len)
{
    const char *p = strstr(src, start_tag);
    if (!p) return false;
    p += strlen(start_tag);
    const char *q = strstr(p, end_tag);
    if (!q) return false;
    safe_copy(out, out_len, p, (size_t)(q - p));
    return true;
}

static void origin_from_url(const char *url, char *out, size_t out_len)
{
    const char *s = strstr(url, "://");
    if (!s) { safe_copy(out, out_len, url, strlen(url)); return; }
    s += 3;
    const char *e = strchr(s, '/');
    safe_copy(out, out_len, s, e ? (size_t)(e - s) : strlen(s));
}

static void absolutize_url(const char *base, const char *ref, char *out, size_t out_len)
{
    if (!ref || !ref[0]) { out[0] = '\0'; return; }
    if (strstr(ref, "://")) { safe_copy(out, out_len, ref, strlen(ref)); return; }
    if (ref[0] == '/') {
        char origin[256];
        origin_from_url(base, origin, sizeof(origin));
        snprintf(out, out_len, "%s%s", origin, ref);
        return;
    }
    safe_copy(out, out_len, ref, strlen(ref));
}

static bool extract_quoted_after(const char *html, const char *anchor,
                                 const char *attr, char *out, size_t out_len)
{
    const char *p = strstr(html, anchor);
    while (p) {
        const char *end = p + 400;
        const char *html_end = html + strlen(html);
        if (end > html_end) end = html_end;
        const char *a = attr ? strstr(p, attr) : p;
        if (a && a < end) {
            const char *eq = strchr(a, '=');
            if (eq && eq < end) {
                const char *q = eq + 1;
                while (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n') q++;
                if (*q == '"' || *q == '\'') {
                    char quote = *q++;
                    const char *e = strchr(q, quote);
                    if (e && e > q) {
                        safe_copy(out, out_len, q, (size_t)(e - q));
                        if (out[0]) return true;
                    }
                }
            }
        }
        p = strstr(p + 1, anchor);
    }
    out[0] = '\0';
    return false;
}

static bool extract_hidden(const char *html, const char *name, char *out, size_t out_len)
{
    /* 先在包含该 name 的 <input> 标签内部找 value，兼容 value 写在 name 前面的模板 */
    const char *p = strstr(html, name);
    while (p) {
        const char *tag_start = p;
        while (tag_start > html && tag_start[-1] != '<' && (p - tag_start) < 300) tag_start--;
        const char *tag_end = strchr(p, '>');
        if (strncmp(tag_start, "<input", 6) == 0 && tag_end) {
            char tag[512];
            safe_copy(tag, sizeof(tag), tag_start, (size_t)(tag_end - tag_start + 1));
            if (extract_quoted_after(tag, "value", NULL, out, out_len)) return true;
        }
        p = strstr(p + 1, name);
    }
    char pattern[128];
    snprintf(pattern, sizeof(pattern), "name=\"%s\"", name);
    if (extract_quoted_after(html, pattern, "value", out, out_len)) return true;
    snprintf(pattern, sizeof(pattern), "name='%s'", name);
    if (extract_quoted_after(html, pattern, "value", out, out_len)) return true;
    return extract_quoted_after(html, name, "value", out, out_len);
}

static bool extract_form_action(const char *html, char *out, size_t out_len)
{
    const char *f = strstr(html, "<form");
    while (f) {
        const char *end = strchr(f, '>');
        if (!end) break;
        char segment[2048];
        safe_copy(segment, sizeof(segment), f, (size_t)(end - f));
        if (extract_quoted_after(segment, "action", NULL, out, out_len)) return true;
        f = strstr(f + 1, "<form");
    }
    out[0] = '\0';
    return false;
}

static void unescape_amp_inplace(char *s)
{
    for (char *p = s; *p; p++) {
        if (strncmp(p, "&amp;", 5) == 0) {
            memmove(p + 1, p + 5, strlen(p + 5) + 1);
        }
    }
}

static void url_decode_inplace(char *s)
{
    char *dst = s;
    while (*s) {
        if (*s == '%' && isxdigit((unsigned char)s[1]) && isxdigit((unsigned char)s[2])) {
            char hex[3] = { s[1], s[2], 0 };
            *dst++ = (char)strtol(hex, NULL, 16);
            s += 3;
        } else {
            *dst++ = (*s == '+') ? ' ' : *s;
            s++;
        }
    }
    *dst = '\0';
}

static bool extract_query_value(const char *url, const char *key, char *out, size_t out_len)
{
    char pattern[64];
    snprintf(pattern, sizeof(pattern), "%s=", key);
    const char *p = strcasestr(url, pattern);
    if (!p) return false;
    p += strlen(pattern);
    const char *e = strchr(p, '&');
    if (!e) e = p + strlen(p);
    safe_copy(out, out_len, p, (size_t)(e - p));
    url_decode_inplace(out);
    return out[0] != '\0';
}

/* --------------------------- HTTP --------------------------- */

static void cookie_add(const char *value)
{
    if (strlen(s_cookie) > 400) s_cookie[0] = '\0';
    const char *semi = strchr(value, ';');
    size_t len = semi ? (size_t)(semi - value) : strlen(value);
    if (len == 0 || len >= sizeof(s_cookie)) return;
    if (s_cookie[0]) strcat(s_cookie, "; ");
    strncat(s_cookie, value, len);
}

static esp_err_t http_event_handler(esp_http_client_event_t *evt)
{
    switch (evt->event_id) {
    case HTTP_EVENT_ON_HEADER:
        if (evt->header_key && evt->header_value) {
            if (strcasecmp(evt->header_key, "Set-Cookie") == 0) {
                cookie_add(evt->header_value);
            } else if (strcasecmp(evt->header_key, "Location") == 0) {
                safe_copy(s_location, sizeof(s_location), evt->header_value,
                          strlen(evt->header_value));
            }
        }
        break;
    case HTTP_EVENT_ON_DATA:
        if (evt->data && evt->data_len > 0 && s_out_buf && s_out_len) {
            size_t remain = s_out_len - s_out_used - 1;
            if (remain > 0) {
                size_t n = (size_t)evt->data_len;
                if (n > remain) n = remain;
                memcpy(s_out_buf + s_out_used, evt->data, n);
                s_out_used += n;
                s_out_buf[s_out_used] = '\0';
            }
        }
        break;
    default:
        break;
    }
    return ESP_OK;
}

static int http_request(const char *url, esp_http_client_method_t method,
                        const char *post_data, char *out, size_t out_len,
                        const char *referer)
{
    s_out_buf = out;
    s_out_len = out_len;
    s_out_used = 0;
    s_location[0] = '\0';
    if (out && out_len) out[0] = '\0';

    esp_http_client_config_t cfg = {};
    cfg.url = url;
    cfg.method = method;
    cfg.timeout_ms = CFG_HTTP_TIMEOUT_MS;
    cfg.event_handler = http_event_handler;
    cfg.disable_auto_redirect = true;  /* 自己处理重定向，抓 WISPr 的 302 */
    /* Portal 用自签证书，sdkconfig 已开启跳过校验 */

    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) return -1;

    esp_http_client_set_header(client, "User-Agent",
        "Mozilla/5.0 (Linux; Android 13) AppleWebKit/537.36 "
        "(KHTML, like Gecko) Chrome/120.0 Mobile Safari/537.36");
    if (referer) esp_http_client_set_header(client, "Referer", referer);
    if (s_cookie[0]) esp_http_client_set_header(client, "Cookie", s_cookie);

    if (method == HTTP_METHOD_POST && post_data) {
        esp_http_client_set_header(client, "Content-Type",
                                   "application/x-www-form-urlencoded");
        esp_http_client_set_post_field(client, post_data, (int)strlen(post_data));
    }

    esp_err_t err = esp_http_client_perform(client);
    /* 校园网 Portal 的 302/204 响应是 chunked，客户端常报 INCOMPLETE_DATA，
       但状态码和 header 已经拿到了，不能当成请求失败 */
    int status = esp_http_client_get_status_code(client);
    if (err != ESP_OK && err != ESP_ERR_HTTP_INCOMPLETE_DATA) {
        ESP_LOGW(TAG, "HTTP 请求失败 %s: %s", url, esp_err_to_name(err));
    }
    esp_http_client_cleanup(client);
    return status;
}

static bool is_redirect(int code)
{
    return code == 301 || code == 302 || code == 303 || code == 307 || code == 308;
}

/* --------------------------- Portal 登录 --------------------------- */

/*
 * 探测结果必须区分三态。旧实现只判断 code == 204，把 DNS 解析失败
 * (code <= 0) 也当成“Portal 会话失效”，进而触发重新认证和 Wi-Fi 断开。
 */
enum class ProbeResult {
    ONLINE,         /* 204：已认证 */
    NEED_LOGIN,     /* 3xx：被重定向到 Portal，会话确实过期 */
    NETWORK_ERROR   /* <=0 或其它：DNS/链路故障，与 Portal 会话无关 */
};

static ProbeResult classify_probe(int code)
{
    if (code == 204) return ProbeResult::ONLINE;
    if (is_redirect(code)) return ProbeResult::NEED_LOGIN;
    return ProbeResult::NETWORK_ERROR;
}

static ProbeResult probe_online(void)
{
    int code = http_request(CFG_PROBE_URL, HTTP_METHOD_GET, NULL,
                            s_body, sizeof(s_body), NULL);
    return classify_probe(code);
}

static bool fetch_login_page(char *url, size_t url_len,
                             char *final_url, size_t final_len)
{
    for (int i = 0; i < CFG_MAX_REDIRECTS; i++) {
        int code = http_request(url, HTTP_METHOD_GET, NULL,
                                s_page, sizeof(s_page), NULL);
        ESP_LOGI(TAG, "GET %s -> HTTP %d, body %d bytes",
                 url, code, (int)strlen(s_page));
        if (is_redirect(code)) {
            if (!s_location[0]) {
                ESP_LOGE(TAG, "302 响应没有 Location");
                return false;
            }
            char resolved[1024];
            absolutize_url(url, s_location, resolved, sizeof(resolved));
            safe_copy(url, url_len, resolved, strlen(resolved));
            continue;
        }
        if (code == 200) {
            safe_copy(final_url, final_len, url, strlen(url));
            return true;
        }
        ESP_LOGE(TAG, "抓登录页失败: HTTP %d", code);
        return false;
    }
    ESP_LOGE(TAG, "重定向次数过多");
    return false;
}

static bool portal_login_once(const char *user, const char *pwd)
{
    s_cookie[0] = '\0';
    s_network_down = false;
    ESP_LOGI(TAG, "[Portal] 尝试账号 %s", mask_account(user));

    ESP_LOGI(TAG, "[Portal] 探测网络状态");
    int code = http_request(CFG_PROBE_URL, HTTP_METHOD_GET, NULL,
                            s_body, sizeof(s_body), NULL);
    ESP_LOGI(TAG, "[Portal] 探测 HTTP %d, Location=%s", code, s_location);
    if (code == 204) {
        ESP_LOGI(TAG, "[Portal] 已认证，无需登录");
        s_login_skipped = true;
        return true;
    }

    char next_url[1024] = {0};
    if (!extract_between(s_body, "<NextURL>", "</NextURL>", next_url, sizeof(next_url))) {
        if (!extract_between(s_body, "<nextURL>", "</nextURL>", next_url, sizeof(next_url))) {
            safe_copy(next_url, sizeof(next_url), s_location, strlen(s_location));
        }
    }
    if (!next_url[0]) {
        if (code <= 0 && !s_location[0]) {
            ESP_LOGW(TAG, "[Portal] 网络/DNS 不可达，不是账号问题");
            s_network_down = true;
            led_status_set(LedState::ERROR);
        } else {
            ESP_LOGE(TAG, "[Portal] 未拿到 Portal 登录地址");
        }
        return false;
    }
    unescape_amp_inplace(next_url);
    char resolved_next[1024] = {0};
    absolutize_url(CFG_PROBE_URL, next_url, resolved_next, sizeof(resolved_next));
    safe_copy(next_url, sizeof(next_url), resolved_next, strlen(resolved_next));
    ESP_LOGI(TAG, "[Portal] NextURL=%s", next_url);

    char page_url[1024] = {0};
    if (!fetch_login_page(next_url, sizeof(next_url), page_url, sizeof(page_url))) {
        return false;
    }

    /*
     * 实际登录表单里没有 portalLogin 隐藏字段（token 只在 action 的时间戳里），
     * 之前从旧抓包带过来的 portalLogin=1 是错的，必须按当前表单字段提交。
     */
    char action[512] = {0};
    char acname[128] = {0};
    char acip[64] = {0};
    char userip[64] = {0};
    char ssid[64] = {0};

    extract_form_action(s_page, action, sizeof(action));
    extract_query_value(next_url, "wlanacname", acname, sizeof(acname));
    extract_query_value(next_url, "wlanuserip", userip, sizeof(userip));
    extract_hidden(s_page, "ssid", ssid, sizeof(ssid));
    extract_hidden(s_page, "wlanAcIp", acip, sizeof(acip));

    if (!acname[0]) extract_hidden(s_page, "wlanAcName", acname, sizeof(acname));
    if (!acname[0]) safe_copy(acname, sizeof(acname), CFG_PORTAL_ACNAME, strlen(CFG_PORTAL_ACNAME));
    if (!ssid[0]) safe_copy(ssid, sizeof(ssid), CFG_PORTAL_SSID, strlen(CFG_PORTAL_SSID));
    if (!userip[0]) extract_hidden(s_page, "wlanUserIp", userip, sizeof(userip));
    if (!userip[0]) {
        esp_netif_ip_info_t info;
        if (esp_netif_get_ip_info(s_sta_netif, &info) == ESP_OK) {
            snprintf(userip, sizeof(userip), IPSTR, IP2STR(&info.ip));
        }
    }

    ESP_LOGI(TAG, "[Portal] action=%s", action);
    ESP_LOGI(TAG, "[Portal] acname=%s acip=%s userip=%s ssid=%s",
             acname, acip, userip, ssid);

    if (!action[0] || !userip[0]) {
        ESP_LOGE(TAG, "[Portal] 登录页解析不完整");
        return false;
    }

    unescape_amp_inplace(action);
    char post_url[1024] = {0};
    absolutize_url(page_url, action, post_url, sizeof(post_url));

    char post_data[1024] = {0};
    snprintf(post_data, sizeof(post_data),
             "userName=%s&userPwd=%s&wlanAcName=%s&wlanAcIp=%s&wlanUserIp=%s"
             "&ssid=%s&passType=1&verifyCode=&verifyHidden=&loginmode=static&autoLogin=checked",
             user, pwd, acname, acip, userip, ssid);

    int post_code = http_request(post_url, HTTP_METHOD_POST, post_data,
                                 s_body, sizeof(s_body), page_url);
    ESP_LOGI(TAG, "[Portal] 登录 POST -> HTTP %d", post_code);
    if (post_code != 200 && !is_redirect(post_code)) return false;

    /* 认证失败时 Portal 会在响应里 alert(...) 说明原因，例如“用户未开户” */
    char errmsg[256] = {0};
    if (extract_between(s_body, "alert(\"", "\")", errmsg, sizeof(errmsg)) ||
        extract_between(s_body, "alert('", "')", errmsg, sizeof(errmsg))) {
        ESP_LOGE(TAG, "[Portal] 服务器返回: %s", mask_phone_in_text(errmsg));
        return false;
    }

    ProbeResult post_probe = probe_online();
    if (post_probe == ProbeResult::ONLINE) return true;
    if (post_probe == ProbeResult::NETWORK_ERROR) {
        /* 登录 POST 成功但探测不到 204：优先怀疑 DNS/链路，不要误判账号失败 */
        ESP_LOGW(TAG, "[Portal] 登录后探测遇到网络/DNS 故障，不判定为认证失败");
        s_network_down = true;
    } else {
        ESP_LOGW(TAG, "[Portal] 登录后仍被重定向，认证未生效");
    }
    return false;
}

/* 逐个尝试配置里的账号，谁先认证成功就记住谁 */
static bool portal_authenticate(void)
{
    for (int i = 0; i < CFG_ACCOUNT_COUNT; i++) {
        s_login_skipped = false;
        if (portal_login_once(CFG_CAMPUS_ACCOUNTS[i], CFG_CAMPUS_PASSWORD)) {
            ESP_LOGI(TAG, "[Portal] 账号 %s 认证成功", mask_account(CFG_CAMPUS_ACCOUNTS[i]));
            return true;
        }
        if (s_network_down) break;  /* DNS 都挂了，换账号没有意义 */
    }
    return false;
}

/* --------------------------- WiFi / NAT --------------------------- */

static void apply_upstream_network(void)
{
    /* 让 AP 下的客户端使用上游 DNS，而不是停在 192.168.4.1 */
    esp_netif_dns_info_t dns;
    esp_err_t dns_err = esp_netif_get_dns_info(s_sta_netif, ESP_NETIF_DNS_MAIN, &dns);
    if (dns_err != ESP_OK || dns.ip.type != IPADDR_TYPE_V4 ||
        dns.ip.u_addr.ip4.addr == 0) {
        /* 上游没下发有效 DNS：回退公共 DNS，否则探测和手机解析都会失败 */
        ESP_LOGW(TAG, "上游 DNS 无效(%s)，回退到 %s",
                 esp_err_to_name(dns_err), CFG_DNS_FALLBACK);
        dns.ip.type = IPADDR_TYPE_V4;
        dns.ip.u_addr.ip4.addr = inet_addr(CFG_DNS_FALLBACK);
        esp_netif_set_dns_info(s_sta_netif, ESP_NETIF_DNS_MAIN, &dns);
    }

    uint8_t offer_dns = 0x02; /* DHCPS_OFFER_DNS */
    esp_netif_dhcps_stop(s_ap_netif);
    esp_netif_dhcps_option(s_ap_netif, ESP_NETIF_OP_SET,
                           ESP_NETIF_DOMAIN_NAME_SERVER, &offer_dns, sizeof(offer_dns));
    esp_netif_set_dns_info(s_ap_netif, ESP_NETIF_DNS_MAIN, &dns);
    esp_netif_dhcps_start(s_ap_netif);

    /* 默认出口走 STA，AP 侧开 NAPT（参考官方 softap_sta 示例） */
    esp_netif_set_default_netif(s_sta_netif);
#if defined(CONFIG_LWIP_IPV4_NAPT) && CONFIG_LWIP_IPV4_NAPT
    esp_err_t err = esp_netif_napt_enable(s_ap_netif);
    ESP_LOGI(TAG, "AP 侧 NAPT: %s", esp_err_to_name(err));
#endif
}

static void wifi_event_handler(void *arg, esp_event_base_t base,
                               int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        /* 统一由 relay_task 发起 esp_wifi_connect()，避免两处同时连接产生
           "sta is connecting, return error" 噪音 */
        ESP_LOGI(TAG, "STA 启动，等待 relay_task 连接 %s", CFG_STA_SSID);
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t *e = (wifi_event_sta_disconnected_t *)data;
        ESP_LOGW(TAG, "STA 断开 (reason=%d)，等待重连", e ? e->reason : -1);
        xEventGroupClearBits(s_wifi_events, STA_IP_BIT | NEED_LOGIN_BIT);
        xEventGroupSetBits(s_wifi_events, STA_DOWN_BIT);
        led_status_set(LedState::RECONNECTING);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *e = (ip_event_got_ip_t *)data;
        ESP_LOGI(TAG, "STA 拿到 IP: " IPSTR, IP2STR(&e->ip_info.ip));
        s_network_down = false;
        apply_upstream_network();
        xEventGroupClearBits(s_wifi_events, STA_DOWN_BIT);
        xEventGroupSetBits(s_wifi_events, STA_IP_BIT | NEED_LOGIN_BIT);
        led_status_set(LedState::RECONNECTING);
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_AP_STACONNECTED) {
        wifi_event_ap_staconnected_t *e = (wifi_event_ap_staconnected_t *)data;
        ESP_LOGI(TAG, "手机已连接热点 " MACSTR, MAC2STR(e->mac));
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_AP_STADISCONNECTED) {
        wifi_event_ap_stadisconnected_t *e = (wifi_event_ap_stadisconnected_t *)data;
        ESP_LOGI(TAG, "手机断开热点 " MACSTR, MAC2STR(e->mac));
    }
}

/* ------------------ STA MAC 轮换（强制开启新 Portal 会话） ------------------ */

/*
 * Portal 会话按 MAC/IP 绑定，探测返回 204 时会跳过登录；长期复用同一会话
 * 可能遇到限速/劣化。定期换一个 STA MAC 可让旧会话失效，迫使重新完整登录。
 * 安全约束：只改末字节（首字节 OUI 0x28 为单播，保持全局唯一前缀外观）；
 * 避开 eFuse 基址末位（.34）和 AP 派生 MAC（.35），从 .39 起循环 8 个。
 * AP 侧 MAC 不变，手机端无感知；重连瞬间手机会有约 10~20 秒断网。
 */
#define STA_ROTATE_POOL_SIZE 8
static uint8_t s_sta_base_mac[6] = {0};
static uint8_t s_sta_mac_seq = 0;

/* 序号持久化到 NVS：重启/重烧后继续轮换，避免反复命中刚用过的旧会话 MAC */
static void sta_load_seq(void)
{
    nvs_handle_t h;
    uint8_t v = 0;
    if (nvs_open("relay", NVS_READWRITE, &h) == ESP_OK) {
        if (nvs_get_u8(h, "mac_seq", &v) == ESP_OK) s_sta_mac_seq = v;
        nvs_close(h);
    }
}

static void sta_save_seq(void)
{
    nvs_handle_t h;
    if (nvs_open("relay", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "mac_seq", s_sta_mac_seq);
        nvs_commit(h);
        nvs_close(h);
    }
}

static esp_err_t sta_apply_next_mac(void)
{
    static const uint8_t tail[STA_ROTATE_POOL_SIZE] = {
        0x39, 0x3A, 0x3B, 0x3C, 0x3D, 0x3E, 0x3F, 0x40
    };
    uint8_t mac[6];
    memcpy(mac, s_sta_base_mac, 6);
    mac[5] = tail[s_sta_mac_seq % STA_ROTATE_POOL_SIZE];
    s_sta_mac_seq++;
    sta_save_seq();
    esp_err_t err = esp_wifi_set_mac(WIFI_IF_STA, mac);
    ESP_LOGI(TAG, "STA MAC -> " MACSTR " (%s)", MAC2STR(mac), esp_err_to_name(err));
    return err;
}

static void log_upstream_link(void)
{
    wifi_ap_record_t ap;
    if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
        ESP_LOGI(TAG, "上游链路 RSSI=%d dBm 信道=%u 带宽=%s BSSID=" MACSTR,
                 ap.rssi, ap.primary,
                 ap.bandwidth == WIFI_BW40 ? "HT40" : "HT20",
                 MAC2STR(ap.bssid));
    }
}

static void wifi_init(void)
{
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    s_wifi_events = xEventGroupCreate();
    s_ap_netif = esp_netif_create_default_wifi_ap();
    s_sta_netif = esp_netif_create_default_wifi_sta();

    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL, NULL));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL, NULL));

    wifi_init_config_t init_cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init_cfg));
    /* 中继场景常听：关闭 Modem 省电，避免 DTIM 唤醒带来的延迟与抖动 */
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));

    /* 先记住 eFuse 原始 STA MAC（之后会被轮换覆盖），再启用首个新 MAC：
       让每次烧录后首次上电也是一个干净的 Portal 会话，必须真实登录。 */
    ESP_ERROR_CHECK(esp_read_mac(s_sta_base_mac, ESP_MAC_WIFI_STA));
    sta_load_seq();
    sta_apply_next_mac();

    wifi_config_t sta_cfg = {};
    strncpy((char *)sta_cfg.sta.ssid, CFG_STA_SSID, sizeof(sta_cfg.sta.ssid) - 1);
    strncpy((char *)sta_cfg.sta.password, CFG_STA_PASS, sizeof(sta_cfg.sta.password) - 1);
    sta_cfg.sta.threshold.authmode = WIFI_AUTH_OPEN;
    sta_cfg.sta.failure_retry_cnt = 3;

    wifi_config_t ap_cfg = {};
    strncpy((char *)ap_cfg.ap.ssid, CFG_AP_SSID, sizeof(ap_cfg.ap.ssid) - 1);
    strncpy((char *)ap_cfg.ap.password, CFG_AP_PASS, sizeof(ap_cfg.ap.password) - 1);
    ap_cfg.ap.ssid_len = strlen(CFG_AP_SSID);
    ap_cfg.ap.channel = 1;
    ap_cfg.ap.max_connection = 4;
    ap_cfg.ap.authmode = WIFI_AUTH_WPA2_PSK;

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_APSTA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &sta_cfg));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap_cfg));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_LOGI(TAG, "热点已开启: %s (密码已隐藏)", CFG_AP_SSID);
}

/* 断开 STA -> 轮换 MAC -> 重连；返回时已等断开事件完成 */
static void cycle_sta_mac(TickType_t *next_retry_out)
{
    xEventGroupClearBits(s_wifi_events, NEED_LOGIN_BIT);
    led_status_set(LedState::RECONNECTING);
    esp_wifi_disconnect();
    for (int i = 0; i < 30 && (xEventGroupGetBits(s_wifi_events) & STA_IP_BIT); i++) {
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    sta_apply_next_mac();
    if (next_retry_out) *next_retry_out = xTaskGetTickCount() + pdMS_TO_TICKS(CFG_WIFI_RETRY_MS);
    esp_wifi_connect();
    vTaskDelay(pdMS_TO_TICKS(1000));
}

static void relay_task(void *arg)
{
    TickType_t next_wifi_retry = 0;
    int auth_fail_count = 0;
    /* 启动首次和定期重认证都要求拿到真正的新会话；若探测 204 复用旧会话则再换 MAC */
    bool reauth_active = true;
    int reauth_tries = 1;
    TickType_t last_probe_tick = 0;

    while (1) {
        EventBits_t bits = xEventGroupGetBits(s_wifi_events);
        TickType_t now = xTaskGetTickCount();

        /* Web「立即重连」：httpd 只置位事件，这里完成换 MAC + 完整重新登录 */
        if (bits & MANUAL_RECONNECT_BIT) {
            xEventGroupClearBits(s_wifi_events, MANUAL_RECONNECT_BIT);
            ESP_LOGI(TAG, "Web 请求立即重连：轮换 STA MAC 并重新完成 Portal 登录");
            auth_fail_count = 0;
            s_force_reauth_count++;
            s_auth_timer_valid = false;
            reauth_active = true;
            reauth_tries = 1;
            cycle_sta_mac(&next_wifi_retry);
            continue;
        }

        if (!(bits & STA_IP_BIT)) {
            if (now >= next_wifi_retry) {
                esp_wifi_connect();
                next_wifi_retry = now + pdMS_TO_TICKS(CFG_WIFI_RETRY_MS);
            }
            vTaskDelay(pdMS_TO_TICKS(200));
            continue;
        }
        next_wifi_retry = 0;

        if (bits & NEED_LOGIN_BIT) {
            ESP_LOGI(TAG, "开始 Portal 认证...");
            if (portal_authenticate()) {
                auth_fail_count = 0;
                if (reauth_active) {
                    if (s_login_skipped && reauth_tries < 4) {
                        reauth_tries++;
                        ESP_LOGW(TAG, "换会话未生效(探测 204 复用旧会话)，第 %d 次轮换 MAC 重试",
                                 reauth_tries);
                        cycle_sta_mac(&next_wifi_retry);
                        continue;
                    }
                    ESP_LOGI(TAG, "新会话就绪：%s",
                             s_login_skipped ? "多次轮换仍为旧会话(204)，暂按在线处理"
                                             : "已完成 Portal POST 重新登录");
                    reauth_active = false;
                }
                s_last_auth_tick = xTaskGetTickCount();
                s_auth_timer_valid = true;
                last_probe_tick = s_last_auth_tick;
                xEventGroupClearBits(s_wifi_events, NEED_LOGIN_BIT);
                led_status_set(LedState::NORMAL);
                ESP_LOGI(TAG, "[OK] 校园网已认证，手机可以上网");
                continue;
            }

            /*
             * DNS/链路故障不是账号问题：断 Wi-Fi 只会让手机跟着断网，
             * 且重连后 DNS 仍可能失败，形成约每 14 秒一次的断连死循环。
             */
            if (s_network_down) {
                ESP_LOGW(TAG, "网络/DNS 不可达，保持 Wi-Fi 连接，等待下个探测周期");
                last_probe_tick = xTaskGetTickCount();
                xEventGroupWaitBits(s_wifi_events,
                                    MANUAL_RECONNECT_BIT | STA_DOWN_BIT,
                                    pdFALSE, pdFALSE,
                                    pdMS_TO_TICKS(CFG_RELOGIN_INTERVAL_MS));
                continue;
            }

            /* 明确的 Portal 侧失败：连续多次才重连，避免单次抖动断网 */
            if (++auth_fail_count >= CFG_AUTH_FAIL_THRESHOLD) {
                auth_fail_count = 0;
                ESP_LOGW(TAG, "Portal 认证连续失败 %d 次，重连校园网刷新会话",
                         CFG_AUTH_FAIL_THRESHOLD);
                led_status_set(LedState::ERROR);
                esp_wifi_disconnect();
                vTaskDelay(pdMS_TO_TICKS(1000));
                esp_wifi_connect();
                next_wifi_retry = xTaskGetTickCount() + pdMS_TO_TICKS(CFG_WIFI_RETRY_MS);
                vTaskDelay(pdMS_TO_TICKS(CFG_WIFI_RETRY_MS));
            } else {
                ESP_LOGW(TAG, "Portal 认证失败(%d/%d)，暂不断网，稍后重试",
                         auth_fail_count, CFG_AUTH_FAIL_THRESHOLD);
                vTaskDelay(pdMS_TO_TICKS(CFG_WIFI_RETRY_MS));
            }
            continue;
        }

        /* 已认证状态下：到期先强制重认证 */
        now = xTaskGetTickCount();
        if (s_auth_timer_valid &&
            (uint32_t)(now - s_last_auth_tick) >= pdMS_TO_TICKS(CFG_FORCE_REAUTH_INTERVAL_MS)) {
            uint32_t age_s = (uint32_t)(now - s_last_auth_tick) / portTICK_PERIOD_MS / 1000;
            ESP_LOGI(TAG, "定期强制重认证：当前会话已持续 %lu 秒，轮换 STA MAC 重新登录",
                     (unsigned long)age_s);
            s_force_reauth_count++;
            s_auth_timer_valid = false;
            reauth_active = true;
            reauth_tries = 1;
            cycle_sta_mac(&next_wifi_retry);
            continue;
        }

        /* 在线保活：等到下次探测到期；期间可被手动重连、会话失效或掉线唤醒 */
        now = xTaskGetTickCount();
        uint32_t since_probe_ms = (uint32_t)(now - last_probe_tick) * portTICK_PERIOD_MS;
        uint32_t wait_ms = since_probe_ms >= CFG_RELOGIN_INTERVAL_MS
                               ? 0 : CFG_RELOGIN_INTERVAL_MS - since_probe_ms;
        if (s_auth_timer_valid) {
            uint32_t since_auth_ms = (uint32_t)(now - s_last_auth_tick) * portTICK_PERIOD_MS;
            uint32_t until_force = since_auth_ms >= CFG_FORCE_REAUTH_INTERVAL_MS
                                       ? 0 : CFG_FORCE_REAUTH_INTERVAL_MS - since_auth_ms;
            if (until_force < wait_ms) wait_ms = until_force;
        }
        if (wait_ms > 0) {
            EventBits_t w = xEventGroupWaitBits(
                s_wifi_events,
                MANUAL_RECONNECT_BIT | NEED_LOGIN_BIT | STA_DOWN_BIT,
                pdFALSE, pdFALSE, pdMS_TO_TICKS(wait_ms));
            if (w & (MANUAL_RECONNECT_BIT | NEED_LOGIN_BIT | STA_DOWN_BIT)) continue;
        }

        last_probe_tick = xTaskGetTickCount();
        log_upstream_link();
        ProbeResult pr = probe_online();
        if (pr == ProbeResult::NEED_LOGIN) {
            ESP_LOGW(TAG, "检测到 Portal 会话失效(HTTP 重定向)，重新认证");
            auth_fail_count = 0;
            xEventGroupSetBits(s_wifi_events, NEED_LOGIN_BIT);
            led_status_set(LedState::RECONNECTING);
        } else if (pr == ProbeResult::NETWORK_ERROR) {
            /* 刻意不置 NEED_LOGIN_BIT、不改 LED：手机侧不应感知为断网 */
            ESP_LOGW(TAG, "网络探测失败(非 Portal 重定向)，保持连接并下周期重试");
            xEventGroupClearBits(s_wifi_events, NEED_LOGIN_BIT);
        }
    }
}

extern "C" void app_main(void)
{
    ESP_LOGI(TAG, "=== 校园网中继启动 ===");
    wifi_init();
    led_status_init();
    web_status_init();
    netmon::init();   /* 网速采集：依赖 STA netif，须在 wifi_init() 之后 */
    /* Portal 登录里有多个 1KB 级 URL/页面缓冲，栈必须留足，否则溢出重启 */
    xTaskCreate(relay_task, "relay_task", 32768, NULL, 5, NULL);
}
