#pragma once

#include "esp_http_server.h"

namespace web_config {
/* 只注册推送配置相关 handler；httpd 实例由 web_status.cpp 统一创建 */
esp_err_t register_handlers(httpd_handle_t server);
}
