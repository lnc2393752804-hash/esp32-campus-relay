#pragma once

/*
 * 校园网中继 + 每日推送 —— 配置模板
 * ============================================================
 * 使用方法：复制本文件为 portal_config.h，然后按实际情况填写。
 *
 *   cp src/portal_config.example.h src/portal_config.h
 *
 * portal_config.h 含账号密码，已在 .gitignore 中排除，永远不要提交。
 * 只改本文件，不要改 main.cpp。
 */

/* ---------------- 校园网中继 ---------------- */

/* 上游校园网：必须是 2.4GHz 开放网络（连上后由网页 Portal 强制认证） */
#define CFG_STA_SSID            "CAMPUS_WIFI_2.4G"
#define CFG_STA_PASS            ""

/* 自己手机连的热点（密码至少 8 位） */
#define CFG_AP_SSID             "MY_RELAY"
#define CFG_AP_PASS             "12345678"

/* 校园网宽带账号：按顺序尝试，谁先认证成功就用谁 */
#define CFG_CAMPUS_PASSWORD     "CHANGE_ME"
#define CFG_ACCOUNT_COUNT       1
static const char *const CFG_CAMPUS_ACCOUNTS[CFG_ACCOUNT_COUNT] = {
    "CHANGE_ME",
};

/* 探测是否已认证：校园网会把这个请求 302 到 Portal */
#define CFG_PROBE_URL           "http://connect.rom.miui.com/generate_204"

/* Portal 页面上的固定字段：不同学校不同，按抓包结果改 */
#define CFG_PORTAL_SSID         "CAMPUS-EDU"
#define CFG_PORTAL_ACNAME       "CHANGE_ME"

#define CFG_HTTP_TIMEOUT_MS     12000
#define CFG_MAX_REDIRECTS       6
#define CFG_RELOGIN_INTERVAL_MS 60000
#define CFG_WIFI_RETRY_MS       5000
/* Portal 明确认证失败连续这么多次才重连 Wi-Fi，避免单次 DNS 抖动断网 */
#define CFG_AUTH_FAIL_THRESHOLD 3
/* 上游 DHCP 未下发有效 DNS 时的兜底，Portal 探测和手机侧都依赖它 */
#define CFG_DNS_FALLBACK        "114.114.114.114"

/* ---------------- 每日推送 ---------------- */
/* 注意：SendKey 不写在这里，运行时通过 Web 页 http://192.168.4.1/ 填入并存 NVS */

#define CFG_PUSH_HOUR           8       /* 每天几点后推送 */
#define CFG_NEWS_API_URL        "https://60s.mizhoubaobei.top/v2/60s?date=%04d-%02d-%02d"
#define CFG_AI_API_URL          "https://60s.mizhoubaobei.top/v2/ai-news"
#define CFG_IT_API_URL          "https://60s.mizhoubaobei.top/v2/it-news"
#define CFG_NTP_SERVER          "ntp.aliyun.com"
