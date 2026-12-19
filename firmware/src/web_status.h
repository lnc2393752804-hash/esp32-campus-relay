#pragma once

#include "esp_http_server.h"

/* 启动本地 Web 状态页：手机连 CTV 后访问 http://192.168.4.1/ */
void web_status_init(void);

/* Host 白名单校验（只接受 AP 网关 192.168.4.1） */
bool web_status_host_allowed(httpd_req_t *req);
