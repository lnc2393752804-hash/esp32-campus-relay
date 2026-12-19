#include "netmon.h"

#include <string.h>

#include "esp_log.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_netif.h"
#include "esp_netif_types.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

static const char *TAG = "netmon";

/* main.cpp 里的 STA 网卡句柄（只读引用） */
extern esp_netif_t *s_sta_netif;

/* ------- 累计字节（事件回调与采样任务跨核访问，用自旋锁防撕裂）------- */
static portMUX_TYPE s_bytes_mux = portMUX_INITIALIZER_UNLOCKED;
static uint64_t s_rx_bytes = 0;
static uint64_t s_tx_bytes = 0;

/* ------- 速率与历史 ------- */
static uint32_t s_rx_rate = 0;
static uint32_t s_tx_rate = 0;
static uint32_t s_hist_rx[NETMON_HISTORY] = {0};
static uint32_t s_hist_tx[NETMON_HISTORY] = {0};
static size_t   s_hist_count = 0;   /* 已填充点数（0~NETMON_HISTORY） */
static SemaphoreHandle_t s_hist_mutex = NULL;

/* ------- 流量事件回调（运行在 tcpip 任务上下文，必须极简）------- */
static void on_tx_rx(void *arg, esp_event_base_t base,
                     int32_t id, void *data)
{
    ip_event_tx_rx_t *evt = (ip_event_tx_rx_t *)data;
    if (!evt) return;
    /* 只统计 STA 网卡：手机经中继上网的流量都走这里 */
    if (evt->esp_netif != s_sta_netif) return;

    portENTER_CRITICAL(&s_bytes_mux);
    if (evt->dir == ESP_NETIF_RX) {
        s_rx_bytes += evt->len;   /* 网卡收到 = 下载 */
    } else if (evt->dir == ESP_NETIF_TX) {
        s_tx_bytes += evt->len;   /* 网卡发出 = 上传 */
    }
    portEXIT_CRITICAL(&s_bytes_mux);
}

/* ------- 采样任务：每秒算一次速率并写入历史 ------- */
static void sample_task(void *arg)
{
    uint64_t prev_rx = s_rx_bytes;
    uint64_t prev_tx = s_tx_bytes;
    TickType_t prev_tick = xTaskGetTickCount();
    uint32_t tick_count = 0;

    while (1) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        tick_count++;

        portENTER_CRITICAL(&s_bytes_mux);
        uint64_t cur_rx = s_rx_bytes;
        uint64_t cur_tx = s_tx_bytes;
        portEXIT_CRITICAL(&s_bytes_mux);
        TickType_t now = xTaskGetTickCount();
        uint32_t elapsed_ms = (uint32_t)((now - prev_tick) * portTICK_PERIOD_MS);
        if (elapsed_ms == 0) elapsed_ms = 1000;

        /* 字节差 / 秒；避免 64→32 溢出，先算再钳位 */
        uint64_t drx = (cur_rx >= prev_rx) ? (cur_rx - prev_rx) : 0;
        uint64_t dtx = (cur_tx >= prev_tx) ? (cur_tx - prev_tx) : 0;
        uint32_t rx_bps = (uint32_t)((drx * 1000) / elapsed_ms);
        uint32_t tx_bps = (uint32_t)((dtx * 1000) / elapsed_ms);

        s_rx_rate = rx_bps;
        s_tx_rate = tx_bps;

        /* 每 15 秒打一次汇总，便于串口确认流量事件确实在工作 */
        if (tick_count % 15 == 0) {
            ESP_LOGI(TAG, "累计 RX=%llu TX=%llu 字节 | 当前 ▼%u ▲%u B/s | 空闲内存=%uKB",
                     (unsigned long long)cur_rx, (unsigned long long)cur_tx,
                     (unsigned)rx_bps, (unsigned)tx_bps,
                     (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024));
        }

        prev_rx = cur_rx;
        prev_tx = cur_tx;
        prev_tick = now;

        /* 写入环形历史（前移覆盖） */
        if (s_hist_mutex && xSemaphoreTake(s_hist_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
            if (s_hist_count < NETMON_HISTORY) {
                s_hist_rx[s_hist_count] = rx_bps;
                s_hist_tx[s_hist_count] = tx_bps;
                s_hist_count++;
            } else {
                memmove(s_hist_rx, s_hist_rx + 1, (NETMON_HISTORY - 1) * sizeof(uint32_t));
                memmove(s_hist_tx, s_hist_tx + 1, (NETMON_HISTORY - 1) * sizeof(uint32_t));
                s_hist_rx[NETMON_HISTORY - 1] = rx_bps;
                s_hist_tx[NETMON_HISTORY - 1] = tx_bps;
            }
            xSemaphoreGive(s_hist_mutex);
        }
    }
}

namespace netmon {

void init()
{
    s_hist_mutex = xSemaphoreCreateMutex();
    if (!s_hist_mutex) {
        ESP_LOGE(TAG, "创建历史 mutex 失败");
        return;
    }

    if (!s_sta_netif) {
        ESP_LOGW(TAG, "STA netif 尚未就绪，跳过流量上报");
        return;
    }

    esp_err_t err = esp_netif_tx_rx_event_enable(s_sta_netif);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "开启流量上报失败: %s（网速图可能无数据）",
                 esp_err_to_name(err));
    }

    err = esp_event_handler_instance_register(
        IP_EVENT, IP_EVENT_TX_RX, &on_tx_rx, NULL, NULL);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "注册流量事件失败: %s", esp_err_to_name(err));
        return;
    }

    /* 放大采样任务栈：回调在 tcpip 上下文触发，栈不足会写坏堆 */
    xTaskCreate(sample_task, "netmon", 4096, NULL, 3, NULL);
    ESP_LOGI(TAG, "网速采集就绪（STA 流量事件 + 1s 采样）");
}

uint32_t rx_rate() { return s_rx_rate; }
uint32_t tx_rate() { return s_tx_rate; }

uint64_t rx_total()
{
    portENTER_CRITICAL(&s_bytes_mux);
    uint64_t v = s_rx_bytes;
    portEXIT_CRITICAL(&s_bytes_mux);
    return v;
}

uint64_t tx_total()
{
    portENTER_CRITICAL(&s_bytes_mux);
    uint64_t v = s_tx_bytes;
    portEXIT_CRITICAL(&s_bytes_mux);
    return v;
}

size_t history(uint32_t *rx_out, uint32_t *tx_out, size_t count)
{
    if (!s_hist_mutex || !rx_out || !tx_out) return 0;
    if (xSemaphoreTake(s_hist_mutex, pdMS_TO_TICKS(100)) != pdTRUE) return 0;

    size_t n = s_hist_count < count ? s_hist_count : count;
    /* 拷贝最近 n 个点 */
    size_t start = s_hist_count - n;
    memcpy(rx_out, s_hist_rx + start, n * sizeof(uint32_t));
    memcpy(tx_out, s_hist_tx + start, n * sizeof(uint32_t));

    xSemaphoreGive(s_hist_mutex);
    return n;
}

}  // namespace netmon
