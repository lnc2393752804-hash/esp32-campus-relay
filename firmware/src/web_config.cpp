/*
 * 每日推送 Web 配置 handler 集合。
 * httpd 实例由 web_status.cpp 统一创建（单一 80 端口），本文件只注册推送相关 URI。
 */
#include "web_config.h"

#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <string>

#include "esp_log.h"
#include "esp_http_server.h"

#include "web_status.h"
#include "push_config.h"
#include "daily_push.h"

static const char *TAG = "web_config";

static bool get_query_value(httpd_req_t *req, const char *key, std::string &out) {
    char buf[256] = {0};
    size_t len = sizeof(buf) - 1;
    esp_err_t err = httpd_req_get_url_query_str(req, buf, len);
    if (err != ESP_OK) return false;
    char val[256] = {0};
    err = httpd_query_key_value(buf, key, val, sizeof(val));
    if (err != ESP_OK) return false;
    out = val;
    return true;
}

/* URL 解码表单值（+ -> 空格, %XX -> 字符） */
static std::string url_decode(const std::string &s) {
    std::string out;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '+') out += ' ';
        else if (s[i] == '%' && i + 2 < s.size()) {
            char hex[3] = {s[i+1], s[i+2], 0};
            out += (char)strtol(hex, nullptr, 16);
            i += 2;
        } else out += s[i];
    }
    return out;
}

/* 所有推送 handler 只允许从 AP 侧（192.168.4.1）访问 */
static bool allowed(httpd_req_t *req) {
    if (!web_status_host_allowed(req)) {
        httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, "Forbidden");
        return false;
    }
    return true;
}

static esp_err_t handle_savekey(httpd_req_t *req) {
    if (!allowed(req)) return ESP_OK;
    char body[512] = {0};
    int len = httpd_req_recv(req, body, sizeof(body) - 1);
    if (len <= 0) { httpd_resp_send_500(req); return ESP_FAIL; }
    body[len] = 0;

    std::string val;
    std::string b(body);
    size_t p = b.find("key=");
    if (p != std::string::npos) {
        size_t end = b.find('&', p);
        val = url_decode(b.substr(p + 4, end == std::string::npos ? std::string::npos : end - p - 4));
    }
    push_config::set_sendkey(val);
    ESP_LOGI(TAG, "SendKey 已更新");

    httpd_resp_set_status(req, "303 SEE OTHER");
    httpd_resp_set_hdr(req, "Location", "/");
    httpd_resp_send(req, nullptr, 0);
    return ESP_OK;
}

static esp_err_t handle_savebark(httpd_req_t *req) {
    if (!allowed(req)) return ESP_OK;
    char body[1024] = {0};
    int len = httpd_req_recv(req, body, sizeof(body) - 1);
    if (len <= 0) { httpd_resp_send_500(req); return ESP_FAIL; }
    body[len] = 0;
    std::string b(body);

    auto find_val = [&](const char *key) -> std::string {
        size_t p = b.find(std::string(key) + "=");
        if (p == std::string::npos) return "";
        size_t end = b.find('&', p);
        return url_decode(b.substr(p + strlen(key) + 1,
                          end == std::string::npos ? std::string::npos : end - p - strlen(key) - 1));
    };

    push_config::set_bark_server(find_val("server"));
    push_config::set_bark_key(find_val("key"));
    ESP_LOGI(TAG, "Bark 配置已更新");

    httpd_resp_set_status(req, "303 SEE OTHER");
    httpd_resp_set_hdr(req, "Location", "/");
    httpd_resp_send(req, nullptr, 0);
    return ESP_OK;
}

static esp_err_t handle_saveopts(httpd_req_t *req) {
    if (!allowed(req)) return ESP_OK;
    char body[256] = {0};
    int len = httpd_req_recv(req, body, sizeof(body) - 1);
    if (len <= 0) { httpd_resp_send_500(req); return ESP_FAIL; }
    body[len] = 0;
    std::string b(body);
    push_config::set_push_enabled(b.find("enabled=") != std::string::npos);
    push_config::set_include_tip(b.find("tip=") != std::string::npos);

    httpd_resp_set_status(req, "303 SEE OTHER");
    httpd_resp_set_hdr(req, "Location", "/");
    httpd_resp_send(req, nullptr, 0);
    return ESP_OK;
}

static esp_err_t handle_add(httpd_req_t *req) {
    if (!allowed(req)) return ESP_OK;
    char body[512] = {0};
    int len = httpd_req_recv(req, body, sizeof(body) - 1);
    if (len <= 0) { httpd_resp_send_500(req); return ESP_FAIL; }
    body[len] = 0;
    std::string b(body);

    auto find_val = [&](const char *key) -> std::string {
        size_t p = b.find(std::string(key) + "=");
        if (p == std::string::npos) return "";
        size_t end = b.find('&', p);
        return url_decode(b.substr(p + strlen(key) + 1,
                          end == std::string::npos ? std::string::npos : end - p - strlen(key) - 1));
    };

    std::string name = find_val("name");
    int month = atoi(find_val("month").c_str());
    int day = atoi(find_val("day").c_str());
    bool lunar = b.find("lunar=") != std::string::npos;
    push_config::add_occasion(name, month, day, lunar);
    ESP_LOGI(TAG, "添加纪念日: %s %d-%d %s", name.c_str(), month, day, lunar ? "农历" : "公历");

    httpd_resp_set_status(req, "303 SEE OTHER");
    httpd_resp_set_hdr(req, "Location", "/");
    httpd_resp_send(req, nullptr, 0);
    return ESP_OK;
}

static esp_err_t handle_del(httpd_req_t *req) {
    if (!allowed(req)) return ESP_OK;
    std::string val;
    get_query_value(req, "i", val);
    int index = atoi(val.c_str());
    push_config::remove_occasion(index);

    httpd_resp_set_status(req, "303 SEE OTHER");
    httpd_resp_set_hdr(req, "Location", "/");
    httpd_resp_send(req, nullptr, 0);
    return ESP_OK;
}

static esp_err_t handle_test(httpd_req_t *req) {
    if (!allowed(req)) return ESP_OK;
    daily_push::trigger_test();
    ESP_LOGI(TAG, "收到立即测试推送请求");
    httpd_resp_set_status(req, "303 SEE OTHER");
    httpd_resp_set_hdr(req, "Location", "/");
    httpd_resp_send(req, nullptr, 0);
    return ESP_OK;
}

namespace web_config {

esp_err_t register_handlers(httpd_handle_t server)
{
    if (!server) return ESP_ERR_INVALID_ARG;

    httpd_uri_t uri_savekey  = {"/savekey",  HTTP_POST, handle_savekey,  nullptr};
    httpd_uri_t uri_savebark = {"/savebark", HTTP_POST, handle_savebark, nullptr};
    httpd_uri_t uri_saveopts = {"/saveopts", HTTP_POST, handle_saveopts, nullptr};
    httpd_uri_t uri_add      = {"/add",      HTTP_POST, handle_add,      nullptr};
    httpd_uri_t uri_del      = {"/del",      HTTP_GET,  handle_del,      nullptr};
    httpd_uri_t uri_test     = {"/test",     HTTP_POST, handle_test,     nullptr};

    httpd_uri_t *uris[] = {&uri_savekey, &uri_savebark, &uri_saveopts, &uri_add, &uri_del, &uri_test};
    for (auto u : uris) {
        esp_err_t err = httpd_register_uri_handler(server, u);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "注册 %s 失败: %s", u->uri, esp_err_to_name(err));
            return err;
        }
    }
    return ESP_OK;
}

} // namespace web_config
