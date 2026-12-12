#pragma once

#include <stdint.h>

/* 三色状态灯语义：
 *   NORMAL      绿色常亮       —— STA 已认证，手机可上网
 *   RECONNECTING 橙色快闪      —— 断网/需要 Portal 认证，正在自动重连
 *   ERROR       红色慢闪       —— 认证失败或 DNS 不可达
 */
enum class LedState : uint8_t {
    NORMAL = 0,
    RECONNECTING = 1,
    ERROR = 2
};

/* 创建 RMT 通道并启动状态灯任务（幂等） */
void led_status_init(void);

/* 只写一个 volatile 字节，可在 init 之前调用 */
void led_status_set(LedState state);

/* 只读当前状态，供 Web 状态页展示 */
LedState led_status_get(void);
