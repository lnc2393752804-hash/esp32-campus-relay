#include "push_config.h"

#include <cstdio>
#include <cstring>
#include <string>

#include "nvs_flash.h"
#include "nvs.h"
#include "esp_log.h"

static const char *TAG = "push_config";

static const char *NVS_NS = "daily_push";

/* 纪念日以紧凑文本存 NVS，每行: name|month|day|lunar(0/1) */
static const char *KEY_SENDKEY = "sendkey";
static const char *KEY_BARK_SERVER = "barksrv";
static const char *KEY_BARK_KEY = "barkkey";
static const char *KEY_OCCASIONS = "occasions";
static const char *KEY_ENABLED = "enabled";
static const char *KEY_TIP = "tip";
static const char *KEY_LASTDATE = "lastdate";

namespace push_config {

void init() {
    /* nvs_flash_init() 由主程序负责，这里只打开命名空间 */
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs_open 失败: %s", esp_err_to_name(err));
        return;
    }
    nvs_close(h);
}

static bool open_rw(nvs_handle_t &h) {
    return nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK;
}

std::string get_sendkey() {
    nvs_handle_t h;
    if (!open_rw(h)) return "";
    char buf[256] = {0};
    size_t len = sizeof(buf);
    esp_err_t err = nvs_get_str(h, KEY_SENDKEY, buf, &len);
    nvs_close(h);
    return (err == ESP_OK) ? std::string(buf) : std::string("");
}

void set_sendkey(const std::string &key) {
    nvs_handle_t h;
    if (!open_rw(h)) return;
    nvs_set_str(h, KEY_SENDKEY, key.c_str());
    nvs_commit(h);
    nvs_close(h);
}

static std::string get_str(const char *key) {
    nvs_handle_t h;
    if (!open_rw(h)) return "";
    char buf[256] = {0};
    size_t len = sizeof(buf);
    esp_err_t err = nvs_get_str(h, key, buf, &len);
    nvs_close(h);
    return (err == ESP_OK) ? std::string(buf) : std::string("");
}

static void set_str(const char *key, const std::string &val) {
    nvs_handle_t h;
    if (!open_rw(h)) return;
    nvs_set_str(h, key, val.c_str());
    nvs_commit(h);
    nvs_close(h);
}

std::string get_bark_server() { return get_str(KEY_BARK_SERVER); }
void set_bark_server(const std::string &url) { set_str(KEY_BARK_SERVER, url); }
std::string get_bark_key() { return get_str(KEY_BARK_KEY); }
void set_bark_key(const std::string &key) { set_str(KEY_BARK_KEY, key); }

bool get_push_enabled() {
    nvs_handle_t h;
    if (!open_rw(h)) return true;
    uint8_t v = 1;
    nvs_get_u8(h, KEY_ENABLED, &v);
    nvs_close(h);
    return v != 0;
}

void set_push_enabled(bool on) {
    nvs_handle_t h;
    if (!open_rw(h)) return;
    nvs_set_u8(h, KEY_ENABLED, on ? 1 : 0);
    nvs_commit(h);
    nvs_close(h);
}

bool get_include_tip() {
    nvs_handle_t h;
    if (!open_rw(h)) return true;
    uint8_t v = 1;
    nvs_get_u8(h, KEY_TIP, &v);
    nvs_close(h);
    return v != 0;
}

void set_include_tip(bool on) {
    nvs_handle_t h;
    if (!open_rw(h)) return;
    nvs_set_u8(h, KEY_TIP, on ? 1 : 0);
    nvs_commit(h);
    nvs_close(h);
}

static int parse_occasions(const std::string &text, Occasion *out, int cap) {
    int count = 0;
    size_t start = 0;
    while (start < text.size() && count < cap) {
        size_t end = text.find('\n', start);
        if (end == std::string::npos) end = text.size();
        std::string line = text.substr(start, end - start);
        start = end + 1;
        if (line.empty()) continue;

        /* 格式: name|month|day|lunar */
        size_t p1 = line.find('|');
        if (p1 == std::string::npos) continue;
        size_t p2 = line.find('|', p1 + 1);
        if (p2 == std::string::npos) continue;
        size_t p3 = line.find('|', p2 + 1);
        if (p3 == std::string::npos) continue;

        std::string name = line.substr(0, p1);
        int month = atoi(line.substr(p1 + 1, p2 - p1 - 1).c_str());
        int day = atoi(line.substr(p2 + 1, p3 - p2 - 1).c_str());
        bool lunar = line.substr(p3 + 1) == "1";
        if (month < 1 || month > 12 || day < 1 || day > 31) continue;

        snprintf(out[count].name, MAX_NAME_LEN, "%s", name.c_str());
        out[count].month = month;
        out[count].day = day;
        out[count].lunar = lunar;
        out[count].active = true;
        count++;
    }
    return count;
}

static std::string serialize_occasions(const Occasion *items, int count) {
    std::string text;
    char line[128];
    for (int i = 0; i < count; i++) {
        if (!items[i].active) continue;
        snprintf(line, sizeof(line), "%s|%d|%d|%d\n",
                 items[i].name, items[i].month, items[i].day, items[i].lunar ? 1 : 0);
        text += line;
    }
    return text;
}

/* 内部复用：读取全部到数组并返回条数 */
static int load_all(Occasion *items, int cap) {
    nvs_handle_t h;
    if (!open_rw(h)) return 0;
    char buf[4096] = {0};
    size_t len = sizeof(buf);
    esp_err_t err = nvs_get_str(h, KEY_OCCASIONS, buf, &len);
    nvs_close(h);
    if (err != ESP_OK) return 0;
    return parse_occasions(buf, items, cap);
}

int get_occasion_count() {
    Occasion items[MAX_ENTRIES];
    return load_all(items, MAX_ENTRIES);
}

bool get_occasion(int index, Occasion &out) {
    Occasion items[MAX_ENTRIES];
    int count = load_all(items, MAX_ENTRIES);
    if (index < 0 || index >= count) return false;
    out = items[index];
    return true;
}

bool add_occasion(const std::string &name, int month, int day, bool lunar) {
    if (name.empty() || month < 1 || month > 12 || day < 1 || day > 31) return false;
    Occasion items[MAX_ENTRIES];
    int count = load_all(items, MAX_ENTRIES);
    if (count >= MAX_ENTRIES) return false;
    snprintf(items[count].name, MAX_NAME_LEN, "%s", name.c_str());
    items[count].month = month;
    items[count].day = day;
    items[count].lunar = lunar;
    items[count].active = true;
    count++;

    std::string text = serialize_occasions(items, count);
    nvs_handle_t h;
    if (!open_rw(h)) return false;
    esp_err_t err = nvs_set_str(h, KEY_OCCASIONS, text.c_str());
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err == ESP_OK;
}

bool remove_occasion(int index) {
    Occasion items[MAX_ENTRIES];
    int count = load_all(items, MAX_ENTRIES);
    if (index < 0 || index >= count) return false;
    for (int i = index; i < count - 1; i++) items[i] = items[i + 1];
    count--;

    std::string text = serialize_occasions(items, count);
    nvs_handle_t h;
    if (!open_rw(h)) return false;
    esp_err_t err = nvs_set_str(h, KEY_OCCASIONS, text.c_str());
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err == ESP_OK;
}

void clear_occasions() {
    nvs_handle_t h;
    if (!open_rw(h)) return;
    nvs_set_str(h, KEY_OCCASIONS, "");
    nvs_commit(h);
    nvs_close(h);
}

int get_last_push_date() {
    nvs_handle_t h;
    if (!open_rw(h)) return 0;
    uint32_t v = 0;
    nvs_get_u32(h, KEY_LASTDATE, &v);
    nvs_close(h);
    return (int)v;
}

void set_last_push_date(int yyyymmdd) {
    nvs_handle_t h;
    if (!open_rw(h)) return;
    nvs_set_u32(h, KEY_LASTDATE, (uint32_t)yyyymmdd);
    nvs_commit(h);
    nvs_close(h);
}

}  // namespace push_config
