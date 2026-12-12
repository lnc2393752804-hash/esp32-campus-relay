#pragma once

#include "esp_http_server.h"

/* 启动本地 Web 状态+配置页：手机连 SoftAP 后访问 http://192.168.4.1/ */
void web_status_init(void);

/* Host 白名单校验（只接受 AP 网关 192.168.4.1），供 web_config 的推送 handler 复用 */
bool web_status_host_allowed(httpd_req_t *req);
