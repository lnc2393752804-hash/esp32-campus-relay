#include "daily_push.h"

#include <cstdio>
#include <cstring>
#include <ctime>
#include <cctype>
#include <string>
#include <vector>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "esp_log.h"
#include "esp_sntp.h"
#include "esp_http_client.h"

#include "portal_config.h"
#include "push_config.h"
#include "lunar.h"
#include "bark_push.h"

/* main.cpp 里的 WiFi 事件组（非 static）：Portal 未认证时外网不可用，跳过自动推送 */
extern EventGroupHandle_t s_wifi_events;
#define STA_IP_BIT      BIT0
#define NEED_LOGIN_BIT  BIT1

static const char *TAG = "daily_push";

static bool s_time_synced = false;
static volatile bool s_test_requested = false;

namespace daily_push {

/* ---------------- NTP 时间 ---------------- */

static void time_sync_notification_cb(struct timeval *tv) {
    s_time_synced = true;
    ESP_LOGI(TAG, "NTP 时间同步完成");
}

static void init_time() {
    esp_sntp_setoperatingmode(ESP_SNTP_OPMODE_POLL);
    esp_sntp_setservername(0, CFG_NTP_SERVER);
    esp_sntp_setservername(1, "pool.ntp.org");
    sntp_set_time_sync_notification_cb(time_sync_notification_cb);
    esp_sntp_init();

    /* 等待最多 15 秒 */
    for (int i = 0; i < 30 && !s_time_synced; i++) {
        vTaskDelay(pdMS_TO_TICKS(500));
    }
    if (!s_time_synced) {
        ESP_LOGW(TAG, "NTP 尚未同步，推送将等待下次 tick");
    }
}

/* 取本地时间（UTC+8） */
static void now_local(int &year, int &mon, int &day, int &hour, int &wday) {
    time_t now = time(nullptr);
    now += 8 * 3600;  /* 北京时间 */
    struct tm tmv;
    gmtime_r(&now, &tmv);
    year = tmv.tm_year + 1900;
    mon = tmv.tm_mon + 1;
    day = tmv.tm_mday;
    hour = tmv.tm_hour;
    wday = tmv.tm_wday;
}

static int date_int(int y, int m, int d) {
    return y * 10000 + m * 100 + d;
}

/* ---------------- HTTP ---------------- */

struct HttpResult {
    int status;
    std::string body;
};

static esp_err_t http_event_handler(esp_http_client_event_t *evt) {
    if (evt->event_id == HTTP_EVENT_ON_DATA && evt->data && evt->data_len > 0) {
        std::string *buf = (std::string *)evt->user_data;
        if (buf) buf->append((const char *)evt->data, evt->data_len);
    }
    return ESP_OK;
}

static HttpResult http_get(const std::string &url, int timeout_ms) {
    HttpResult res;
    res.status = -1;
    std::string buf;

    esp_http_client_config_t cfg = {};
    cfg.url = url.c_str();
    cfg.method = HTTP_METHOD_GET;
    cfg.timeout_ms = timeout_ms;
    cfg.event_handler = http_event_handler;
    cfg.user_data = &buf;
    cfg.skip_cert_common_name_check = true;
    cfg.is_async = false;

    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) return res;

    /* 部分 CDN 对无 User-Agent 的请求返回 421 */
    esp_http_client_set_header(client, "User-Agent", "ESP32-DailyPush/1.0");
    esp_http_client_set_header(client, "Accept", "application/json, text/plain, */*");

    esp_err_t err = esp_http_client_perform(client);
    res.status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);

    if (err != ESP_OK && err != ESP_ERR_HTTP_INCOMPLETE_DATA) {
        ESP_LOGW(TAG, "HTTP GET 失败: %s", esp_err_to_name(err));
    }
    res.body = buf;
    return res;
}

static bool http_post_form(const std::string &url, const std::string &form, int timeout_ms) {
    esp_http_client_config_t cfg = {};
    cfg.url = url.c_str();
    cfg.method = HTTP_METHOD_POST;
    cfg.timeout_ms = timeout_ms;
    cfg.skip_cert_common_name_check = true;

    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) return false;

    esp_http_client_set_header(client, "User-Agent", "ESP32-DailyPush/1.0");
    esp_http_client_set_header(client, "Content-Type", "application/x-www-form-urlencoded");
    esp_http_client_set_post_field(client, form.c_str(), (int)form.size());

    esp_err_t err = esp_http_client_perform(client);
    int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);

    if (err != ESP_OK && err != ESP_ERR_HTTP_INCOMPLETE_DATA) {
        ESP_LOGW(TAG, "HTTP POST 失败: %s", esp_err_to_name(err));
        return false;
    }
    return status == 200;
}

/* ---------------- 轻量 JSON 解析 ----------------
 * 只需要从这个固定 API 里取 "news" 字符串数组和 "tip" 字符串，
 * 不引入 cJSON 依赖，自己实现转义处理（含 \uXXXX -> UTF-8）。 */

static void append_utf8(std::string &out, unsigned int cp) {
    if (cp < 0x80) out += (char)cp;
    else if (cp < 0x800) {
        out += (char)(0xC0 | (cp >> 6));
        out += (char)(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += (char)(0xE0 | (cp >> 12));
        out += (char)(0x80 | ((cp >> 6) & 0x3F));
        out += (char)(0x80 | (cp & 0x3F));
    } else {
        out += (char)(0xF0 | (cp >> 18));
        out += (char)(0x80 | ((cp >> 12) & 0x3F));
        out += (char)(0x80 | ((cp >> 6) & 0x3F));
        out += (char)(0x80 | (cp & 0x3F));
    }
}

static unsigned int hex4(const char *p) {
    unsigned int v = 0;
    for (int i = 0; i < 4; i++) {
        char c = p[i];
        v <<= 4;
        if (c >= '0' && c <= '9') v |= c - '0';
        else if (c >= 'a' && c <= 'f') v |= c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') v |= c - 'A' + 10;
    }
    return v;
}

/* 解析从 p 指向的 JSON 字符串（p 指向开头引号），结果写入 out，返回结尾后一位 */
static const char *parse_json_string(const char *p, std::string &out) {
    out.clear();
    if (!p || *p != '"') return p;
    p++;
    while (*p && *p != '"') {
        if (*p == '\\') {
            p++;
            switch (*p) {
                case '"': out += '"'; p++; break;
                case '\\': out += '\\'; p++; break;
                case '/': out += '/'; p++; break;
                case 'b': out += '\b'; p++; break;
                case 'f': out += '\f'; p++; break;
                case 'n': out += '\n'; p++; break;
                case 'r': out += '\r'; p++; break;
                case 't': out += '\t'; p++; break;
                case 'u': {
                    unsigned int cp = hex4(p + 1);
                    p += 5;
                    /* 代理对：高位 D800-DBFF 后跟 \uDC00-DFFF */
                    if (cp >= 0xD800 && cp <= 0xDBFF && p[0] == '\\' && p[1] == 'u') {
                        unsigned int low = hex4(p + 2);
                        if (low >= 0xDC00 && low <= 0xDFFF) {
                            cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                            p += 6;
                        }
                    }
                    append_utf8(out, cp);
                    break;
                }
                default: out += *p; p++; break;
            }
        } else {
            out += *p;
            p++;
        }
    }
    if (*p == '"') p++;
    return p;
}

/* 取顶层字符串数组，如 "news": ["...", "..."] */
static bool json_get_string_array(const std::string &json, const char *key,
                                  std::vector<std::string> &out) {
    out.clear();
    char keybuf[64];
    snprintf(keybuf, sizeof(keybuf), "\"%s\"", key);
    size_t kp = json.find(keybuf);
    if (kp == std::string::npos) return false;
    size_t bp = json.find('[', kp + strlen(keybuf));
    if (bp == std::string::npos) return false;

    const char *p = json.c_str() + bp + 1;
    while (*p) {
        while (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t') p++;
        if (*p == ']') break;
        if (*p == ',') { p++; continue; }
        if (*p != '"') { p++; continue; }
        std::string s;
        p = parse_json_string(p, s);
        out.push_back(s);
    }
    return !out.empty();
}

/* 取顶层字符串，如 "tip": "..." */
static bool json_get_string(const std::string &json, const char *key, std::string &out) {
    char keybuf[64];
    snprintf(keybuf, sizeof(keybuf), "\"%s\"", key);
    size_t kp = json.find(keybuf);
    if (kp == std::string::npos) return false;
    size_t cp = json.find(':', kp + strlen(keybuf));
    if (cp == std::string::npos) return false;
    const char *p = json.c_str() + cp + 1;
    while (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t') p++;
    if (*p != '"') return false;
    parse_json_string(p, out);
    return true;
}

/* 从对象数组里收集所有 "title" 字符串，如 [{"title":"..."}, {"title":"..."}]
 * 用于 AI / IT 新闻端点（title 是唯一关心的字段） */
static bool json_collect_titles(const std::string &json, std::vector<std::string> &out, int max_count) {
    out.clear();
    const char *key = "\"title\"";
    const char *p = json.c_str();
    while (*p && (int)out.size() < max_count) {
        const char *kp = strstr(p, key);
        if (!kp) break;
        const char *cp = strchr(kp + strlen(key), ':');
        if (!cp) break;
        cp++;
        while (*cp == ' ' || *cp == '\n' || *cp == '\r' || *cp == '\t') cp++;
        if (*cp == '"') {
            std::string s;
            const char *end = parse_json_string(cp, s);
            if (!s.empty()) out.push_back(s);
            p = end ? end : cp + 1;
        } else {
            p = cp + 1;
        }
    }
    return !out.empty();
}

/* ---------------- 昨日速览：实时 4 + AI 3 + 科技 3 ---------------- */

/* 抓取单一来源并把标题追加到 md；返回成功条数 */
static int append_section(const char *name, const std::string &url, int limit,
                          bool object_titles, std::string &md) {
    ESP_LOGI(TAG, "拉取 %s: %s", name, url.c_str());
    HttpResult res = http_get(url, 15000);
    if (res.status != 200 || res.body.empty()) {
        ESP_LOGW(TAG, "%s API 返回 HTTP %d, body %d 字节: %.160s",
                 name, res.status, (int)res.body.size(), res.body.c_str());
        return 0;
    }

    std::vector<std::string> items;
    if (object_titles) {
        if (!json_collect_titles(res.body, items, limit)) {
            ESP_LOGW(TAG, "%s JSON 解析失败（未找到 title）", name);
            return 0;
        }
    } else {
        if (!json_get_string_array(res.body, "news", items)) {
            ESP_LOGW(TAG, "%s JSON 解析失败（未找到 news 数组）", name);
            return 0;
        }
    }

    char buf[32];
    md += "## ";
    md += name;
    md += "\n";
    int n = 0;
    for (size_t i = 0; i < items.size() && n < limit; i++) {
        if (items[i].empty()) continue;
        snprintf(buf, sizeof(buf), "%d. ", ++n);
        md += buf;
        md += items[i];
        md += "\n";
    }

    /* 实时源附带金句 */
    if (!object_titles && push_config::get_include_tip()) {
        std::string tip;
        if (json_get_string(res.body, "tip", tip) && !tip.empty()) {
            md += "\n> ";
            md += tip;
            md += "\n";
        }
    }
    return n;
}

static bool fetch_news(int year, int mon, int day, std::string &out_md) {
    /* 计算昨日 */
    time_t t = time(nullptr) + 8 * 3600 - 24 * 3600;
    struct tm tmv;
    gmtime_r(&t, &tmv);
    int y = tmv.tm_year + 1900;
    int m = tmv.tm_mon + 1;
    int d = tmv.tm_mday;

    char url[192];
    std::string md;
    int total = 0;

    /* 1. 实时大事 4 条 */
    snprintf(url, sizeof(url), CFG_NEWS_API_URL, y, m, d);
    total += append_section("实时大事", url, 4, false, md);

    /* 2. AI 进展 3 条 */
    total += append_section("AI 进展", CFG_AI_API_URL, 3, true, md);

    /* 3. 科技 / 数码 / 游戏 3 条 */
    total += append_section("科技 · 数码 · 游戏", CFG_IT_API_URL, 3, true, md);

    if (total == 0) {
        ESP_LOGW(TAG, "三个新闻源全部失败");
        return false;
    }

    /* 一级标题，字号比原来的二级标题大 */
    char header[64];
    snprintf(header, sizeof(header), "# %d-%02d-%02d 昨日速览\n\n", y, m, d);
    out_md = std::string(header) + md;
    ESP_LOGI(TAG, "速览共 %d 条", total);
    return true;
}

/* ---------------- 节日/纪念日提醒 ---------------- */

static std::string build_occasion_section(int year, int mon, int day) {
    std::string names;

    /* 固定公历节日 */
    const char *sf = solar_festival(mon, day);
    if (sf) {
        names += sf;
    }

    /* 农历节日 */
    const char *lf = lunar_festival(year, mon, day);
    if (lf) {
        if (!names.empty()) names += "、";
        names += lf;
    }

    /* 母亲节(5月第2个周日) / 父亲节(6月第3个周日) */
    time_t t = time(nullptr) + 8 * 3600;
    struct tm tmv;
    gmtime_r(&t, &tmv);
    int wday = tmv.tm_wday;  /* 0=周日 */
    /* 第 N 个周日 = ((day-1)/7)+1 */
    int nth_sunday = ((day - 1) / 7) + 1;
    if (wday == 0 && mon == 5 && nth_sunday == 2) {
        if (!names.empty()) names += "、";
        names += "母亲节";
    }
    if (wday == 0 && mon == 6 && nth_sunday == 3) {
        if (!names.empty()) names += "、";
        names += "父亲节";
    }

    /* 用户登记的纪念日 */
    LunarDate lunar;
    bool lunar_ok = solar_to_lunar(year, mon, day, lunar);
    int count = push_config::get_occasion_count();
    for (int i = 0; i < count; i++) {
        push_config::Occasion occ;
        if (!push_config::get_occasion(i, occ)) continue;
        bool hit = false;
        if (occ.lunar) {
            if (lunar_ok && lunar.month > 0 &&
                lunar.month == occ.month && lunar.day == occ.day) hit = true;
        } else {
            if (occ.month == mon && occ.day == day) hit = true;
        }
        if (hit) {
            if (!names.empty()) names += "、";
            names += occ.name;
        }
    }

    if (names.empty()) return "";
    return std::string("\n### 今天是 ") + names + "\n";
}

/* ---------------- 推送执行 ---------------- */

/* 表单 URL 编码（+ 代替空格，保留 URL 安全字符） */
static std::string url_encode(const std::string &s) {
    std::string out;
    const char *hex = "0123456789ABCDEF";
    for (unsigned char c : s) {
        if (c == ' ') out += '+';
        else if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') out += (char)c;
        else { out += '%'; out += hex[c >> 4]; out += hex[c & 0xf]; }
    }
    return out;
}

static void do_push(bool manual) {
    std::string sendkey = push_config::get_sendkey();
    std::string bark_key = push_config::get_bark_key();
    if (sendkey.empty() && bark_key.empty()) {
        ESP_LOGW(TAG, "未配置 SendKey 或 Bark Key，跳过推送");
        return;
    }

    int year, mon, day, hour, wday;
    now_local(year, mon, day, hour, wday);

    std::string news_md;
    bool news_ok = fetch_news(year, mon, day, news_md);
    if (!news_ok) {
        ESP_LOGW(TAG, "新闻拉取失败");
        if (!manual) {
            ESP_LOGW(TAG, "自动推送中止，下次 tick 会重试");
            return;
        }
        /* 手动测试：新闻拉取失败也要发出一条，验证推送链路 */
        ESP_LOGW(TAG, "手动测试降级：发送不带新闻的测试消息");
        news_md = "## ESP32 推送测试\n\n推送链路正常，Bark 已送达 iPhone 通知栏。\n"
                  "但新闻 API 拉取失败，请查看串口日志或检查网络。\n";
    }

    std::string occasion = build_occasion_section(year, mon, day);
    std::string desp = news_md + occasion;

    char title[128];
    if (!news_ok) {
        snprintf(title, sizeof(title), "推送测试 · %02d-%02d（新闻未拉取）", mon, day);
    } else if (!occasion.empty()) {
        snprintf(title, sizeof(title), "昨日速览 · %02d-%02d（今日有特殊日子）", mon, day);
    } else {
        snprintf(title, sizeof(title), "昨日速览 · %02d-%02d", mon, day);
    }

    bool any_ok = false;

    /* 渠道 1：Server酱 -> 微信 */
    if (!sendkey.empty()) {
        std::string form = "title=" + url_encode(title) + "&desp=" + url_encode(desp);
        std::string url = "https://sctapi.ftqq.com/" + sendkey + ".send";
        ESP_LOGI(TAG, "推送到微信: %s", title);
        if (http_post_form(url, form, 15000)) {
            ESP_LOGI(TAG, "Server酱推送成功");
            any_ok = true;
        } else {
            ESP_LOGW(TAG, "Server酱推送失败");
        }
    }

    /* 渠道 2：Bark -> iPhone 通知栏（正文去掉 Markdown 标记，更适合通知栏） */
    if (!bark_key.empty()) {
        std::string body = bark::plain_text(desp);
        ESP_LOGI(TAG, "推送到 Bark: %s", title);
        if (bark::send(push_config::get_bark_server(), bark_key, title, body, "每日速览")) {
            ESP_LOGI(TAG, "Bark 推送成功");
            any_ok = true;
        } else {
            ESP_LOGW(TAG, "Bark 推送失败");
        }
    }

    if (any_ok) {
        if (!manual) push_config::set_last_push_date(date_int(year, mon, day));
    } else {
        ESP_LOGW(TAG, "所有推送渠道均失败，下次 tick 会重试");
    }
}

/* ---------------- 网络异常/恢复告警 ----------------
 * 只走 Bark（iPhone 系统通知），避免微信被刷屏。
 * 开机 3 分钟宽限期 + 异常需持续 60 秒才上报，避免开机认证和瞬间抖动误报。
 * 断网瞬间外网不通发不出去，所以异常告警是 best-effort；重点在恢复通知。 */
static bool s_alert_ready = false;
static bool s_abnormal_prev = false;
static uint32_t s_abnormal_start_ms = 0;
static uint32_t s_last_alert_ms = 0;
static const uint32_t ALERT_COOLDOWN_MS = 300000;  /* 两次告警至少间隔 5 分钟 */

static void alert_send(const std::string &key, const char *title, const char *body) {
    uint32_t now = (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
    if (s_last_alert_ms && (now - s_last_alert_ms) < ALERT_COOLDOWN_MS) return;
    if (bark::send(push_config::get_bark_server(), key, title, body, "中继告警")) {
        s_last_alert_ms = now;
    }
}

static void check_network_alert() {
    std::string bark_key = push_config::get_bark_key();
    if (bark_key.empty()) return;  /* 没配 Bark 就不做告警 */

    uint32_t uptime_ms = (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
    if (!s_alert_ready) {
        if (uptime_ms < 180000) return;
        s_alert_ready = true;
    }

    EventBits_t bits = s_wifi_events ? xEventGroupGetBits(s_wifi_events) : 0;
    bool abnormal = !(bits & STA_IP_BIT) || (bits & NEED_LOGIN_BIT);

    if (abnormal && !s_abnormal_prev) {
        s_abnormal_prev = true;
        s_abnormal_start_ms = uptime_ms;
        /* best-effort：此时可能已无外网，发不出去也正常 */
        alert_send(bark_key, "校园网中继异常", "校园网连接中断或需要重新认证，正在自动恢复。");
    } else if (!abnormal && s_abnormal_prev) {
        s_abnormal_prev = false;
        uint32_t dur = (uptime_ms - s_abnormal_start_ms) / 1000;
        if (dur >= 60) {
            char b[128];
            snprintf(b, sizeof(b), "网络中断约 %u 秒，现已恢复，手机可正常上网。", (unsigned)dur);
            alert_send(bark_key, "校园网中继已恢复", b);
        }
    }
}

/* ---------------- 任务 ---------------- */

static void push_task(void *arg) {
    /* 等待网络就绪 */
    vTaskDelay(pdMS_TO_TICKS(3000));

    while (1) {
        check_network_alert();

        bool want = false;
        bool manual = false;

        if (s_test_requested) {
            s_test_requested = false;
            want = true;
            manual = true;
            ESP_LOGI(TAG, "收到手动测试推送请求");
        } else if (s_time_synced && push_config::get_push_enabled()) {
            /* Portal 未认证时外网不可用，跳过本次自动推送（手动测试不受此门禁限制） */
            EventBits_t bits = s_wifi_events ? xEventGroupGetBits(s_wifi_events) : 0;
            if (!(bits & NEED_LOGIN_BIT)) {
                int year, mon, day, hour, wday;
                now_local(year, mon, day, hour, wday);
                int today = date_int(year, mon, day);
                int last = push_config::get_last_push_date();

                /* 到点且今天没推过 -> 推；过了点也没推过 -> 补发 */
                if (last != today && hour >= CFG_PUSH_HOUR) {
                    want = true;
                    ESP_LOGI(TAG, "到点/补发推送: %04d-%02d-%02d %02d:00", year, mon, day, hour);
                }
            }
        }

        if (want) do_push(manual);

        vTaskDelay(pdMS_TO_TICKS(30000));  /* 每 30 秒检查一次 */
    }
}

void init() {
    push_config::init();
    init_time();
    xTaskCreate(push_task, "push_task", 8192, nullptr, 4, nullptr);
}

void tick() {
    /* 保留接口，逻辑都在 push_task 内 */
}

void trigger_test() {
    s_test_requested = true;
}

}  // namespace daily_push
