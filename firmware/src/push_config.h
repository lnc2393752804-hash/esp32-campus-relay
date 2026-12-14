#pragma once

#include <string>

/* 推送相关配置，存 NVS，可通过 Web 页面修改，无需重新烧录。 */

namespace push_config {

/* 最多登记的生日/纪念日条数 */
static const int MAX_ENTRIES = 20;
/* 单条名称最长字节数 */
static const int MAX_NAME_LEN = 32;

struct Occasion {
    char name[MAX_NAME_LEN];
    int month;
    int day;
    bool lunar;       /* true=农历, false=公历 */
    bool active;
};

void init();

/* Server酱 SendKey */
std::string get_sendkey();
void set_sendkey(const std::string &key);

/* Bark(iOS) 推送：服务端地址（留空=官方 api.day.app）与设备 key */
std::string get_bark_server();
void set_bark_server(const std::string &url);
std::string get_bark_key();
void set_bark_key(const std::string &key);

/* 推送开关与是否附带金句 */
bool get_push_enabled();
void set_push_enabled(bool on);
bool get_include_tip();
void set_include_tip(bool on);

/* 纪念日列表 */
int get_occasion_count();
bool get_occasion(int index, Occasion &out);
bool add_occasion(const std::string &name, int month, int day, bool lunar);
bool remove_occasion(int index);
void clear_occasions();

/* 上次成功推送的日期（YYYYMMDD），用于防重复与补发 */
int get_last_push_date();
void set_last_push_date(int yyyymmdd);

}  // namespace push_config
