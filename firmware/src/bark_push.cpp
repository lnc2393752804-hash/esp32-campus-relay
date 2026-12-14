#include "bark_push.h"

#include <cstdio>
#include <cstring>
#include <string>

#include "esp_log.h"
#include "esp_http_client.h"

static const char *TAG = "bark_push";

static const char *DEFAULT_SERVER = "https://api.day.app";

/* JSON 字符串转义：控制字符用 \uXXXX，引号/反斜杠加转义。 */
static std::string json_escape(const std::string &s) {
    std::string out;
    char buf[8];
    for (unsigned char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b";  break;
            case '\f': out += "\\f";  break;
            case '\n': out += "\\n";  break;
            case '\r': out += "\\r";  break;
            case '\t': out += "\\t";  break;
            default:
                if (c < 0x20) {
                    snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out += (char)c;
                }
        }
    }
    return out;
}

static esp_err_t bark_event_handler(esp_http_client_event_t *evt) {
    /* 不关心响应体，只取状态码 */
    return ESP_OK;
}

bool bark::send(const std::string &server_in, const std::string &device_key,
                const std::string &title, const std::string &body,
                const std::string &group) {
    if (device_key.empty()) return false;

    std::string server = server_in.empty() ? DEFAULT_SERVER : server_in;
    /* 去掉结尾斜杠，统一拼 /push */
    while (!server.empty() && server.back() == '/') server.pop_back();
    std::string url = server + "/push";

    /* 构造 JSON: {"title":"..","body":"..","device_key":"..","group":"..","sound":".."} */
    std::string json = "{\"title\":\"" + json_escape(title) +
                       "\",\"body\":\"" + json_escape(body) +
                       "\",\"device_key\":\"" + json_escape(device_key) +
                       "\",\"sound\":\"alert\"";
    if (!group.empty()) {
        json += ",\"group\":\"" + json_escape(group) + "\"";
    }
    json += "}";

    esp_http_client_config_t cfg = {};
    cfg.url = url.c_str();
    cfg.method = HTTP_METHOD_POST;
    cfg.timeout_ms = 15000;
    cfg.event_handler = bark_event_handler;
    cfg.skip_cert_common_name_check = true;  /* 与 Server酱 一致，配合 insecure TLS */

    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) {
        ESP_LOGW(TAG, "http_client 初始化失败");
        return false;
    }

    esp_http_client_set_header(client, "User-Agent", "ESP32-DailyPush/1.0");
    esp_http_client_set_header(client, "Content-Type", "application/json; charset=utf-8");
    esp_http_client_set_post_field(client, json.c_str(), (int)json.size());

    esp_err_t err = esp_http_client_perform(client);
    int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);

    if (err != ESP_OK && err != ESP_ERR_HTTP_INCOMPLETE_DATA) {
        ESP_LOGW(TAG, "Bark POST 失败: %s", esp_err_to_name(err));
        return false;
    }
    if (status != 200) {
        ESP_LOGW(TAG, "Bark 返回 HTTP %d", status);
        return false;
    }
    return true;
}

std::string bark::plain_text(const std::string &md) {
    std::string out;
    int empty_runs = 0;
    for (size_t i = 0; i < md.size(); i++) {
        char c = md[i];
        /* 行首的 # / > 及后面一个空格跳过 */
        if ((c == '#' || c == '>') && (out.empty() || out.back() == '\n')) {
            while (i < md.size() && (md[i] == '#' || md[i] == '>' || md[i] == ' ')) i++;
            if (i >= md.size()) break;
            c = md[i];
        }
        if (c == '\n') {
            empty_runs++;
            if (empty_runs > 2) continue;  /* 最多保留一个空行 */
        } else {
            empty_runs = 0;
        }
        out += c;
    }
    return out;
}
