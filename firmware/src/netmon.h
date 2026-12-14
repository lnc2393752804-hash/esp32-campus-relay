#pragma once

/*
 * 网速采集（基于 ESP-IDF 原生 IP_EVENT_TX_RX 流量事件）
 * ------------------------------------------------------------------
 * - 开启 STA 网卡的流量上报，事件回调里按方向累加字节数。
 * - 独立任务每秒采样一次，算出下行/上行速率（B/s），存入环形历史。
 * - Web 状态页读取当前速率 + 最近 N 秒历史，画 XY 折线图。
 * - 不 hook lwIP 内部函数，不影响 Portal/NAPT 主流程。
 */

#include <stdint.h>
#include <stddef.h>

namespace netmon {

/* 历史容量（采样间隔 1 秒 → 默认 60 个点 = 最近 60 秒） */
#define NETMON_HISTORY  60

/* 初始化：需在 wifi_init() 之后（STA netif 已创建）调用 */
void init();

/* 当前速率（字节/秒） */
uint32_t rx_rate();
uint32_t tx_rate();

/* 累计字节（自启动以来） */
uint64_t rx_total();
uint64_t tx_total();

/* 拷贝最近 count 个下行/上行速率点到调用方缓冲（旧→新）
 * 返回实际拷贝的点数（0~count）。线程安全。 */
size_t history(uint32_t *rx_out, uint32_t *tx_out, size_t count);

}  // namespace netmon
