/*
 * 板载 WS2812/SK6812 三色状态灯
 * 用 IDF 内置 RMT + simple encoder 驱动，无需外部 led_strip 组件。
 * 参考同版本 IDF 示例：examples/peripherals/rmt/led_strip_simple_encoder
 */
#include "led_status.h"

#include "driver/rmt_tx.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

/* ===== 若板载 RGB 不在 GPIO48，只改这一行（常见替代 38 / 39）===== */
#define LED_GPIO_PIN            48
#define LED_PIXEL_COUNT         1
#define LED_RMT_RESOLUTION_HZ   10000000  // 10MHz -> 1 tick = 0.1us

static const char *TAG = "led_status";
static volatile LedState s_led_state = LedState::RECONNECTING;

static rmt_channel_handle_t s_chan = NULL;
static rmt_encoder_handle_t s_enc = NULL;

/* WS2812 单线时序：T0H=0.3us/T0L=0.9us，T1H=0.9us/T1L=0.3us，RESET≈50us
 * 本版 IDF 的 rmt_symbol_word_t 字段顺序为 duration0, level0, duration1, level1。
 * 用 .val 直接按位构造，避免 -Werror=missing-field-initializers。
 */
/* bit[14:0]=duration0, bit[15]=level0, bit[30:16]=duration1, bit[31]=level1 */
#define WS_SYMBOL(d0, l0, d1, l1) \
    ((uint32_t)(d0) | ((uint32_t)(l0) << 15) | ((uint32_t)(d1) << 16) | ((uint32_t)(l1) << 31))

static const rmt_symbol_word_t WS_ZERO  = { .val = WS_SYMBOL(3,   1, 9,   0) };
static const rmt_symbol_word_t WS_ONE   = { .val = WS_SYMBOL(9,   1, 3,   0) };
static const rmt_symbol_word_t WS_RESET = { .val = WS_SYMBOL(250, 0, 250, 0) };

static size_t led_encoder_cb(const void *data, size_t data_size,
                             size_t symbols_written, size_t symbols_free,
                             rmt_symbol_word_t *symbols, bool *done, void *arg)
{
    if (symbols_free < 8) return 0;

    size_t data_pos = symbols_written / 8;
    const uint8_t *bytes = (const uint8_t *)data;
    if (data_pos < data_size) {
        /* MSB first，与 IDF 官方示例一致 */
        size_t symbol_pos = 0;
        for (int bitmask = 0x80; bitmask != 0; bitmask >>= 1) {
            symbols[symbol_pos++] = (bytes[data_pos] & bitmask) ? WS_ONE : WS_ZERO;
        }
        return symbol_pos;
    }
    symbols[0] = WS_RESET;
    *done = true;
    return 1;
}

/* 入参为 GRB 字节序（WS2812 惯例） */
static void led_write(const uint8_t grb[3])
{
    if (!s_chan || !s_enc) return;
    rmt_transmit_config_t tx_cfg = {};
    tx_cfg.loop_count = 0;
    esp_err_t err = rmt_transmit(s_chan, s_enc, grb, 3, &tx_cfg);
    if (err == ESP_OK) {
        rmt_tx_wait_all_done(s_chan, 20);
    } else {
        ESP_LOGW(TAG, "rmt_transmit 失败: %s", esp_err_to_name(err));
    }
}

static void led_status_task(void *arg)
{
    const uint32_t TICK_MS = 50;
    uint32_t tick = 0;
    LedState last_state = LedState::NORMAL;
    bool last_on = false;
    uint8_t grb[3] = {0, 0, 0};

    for (;;) {
        LedState s = led_status_get();
        bool on = true;  // NORMAL 常亮
        if (s == LedState::RECONNECTING) {
            on = (tick % 8) < 4;   // 400ms 周期，亮 200 / 灭 200（快闪）
        } else if (s == LedState::ERROR) {
            on = (tick % 32) < 16; // 1600ms 周期，亮 800 / 灭 800（慢闪）
        }

        if (s != last_state || on != last_on) {
            if (!on) {
                grb[0] = grb[1] = grb[2] = 0;
            } else if (s == LedState::NORMAL) {
                grb[0] = 2; grb[1] = 0;  grb[2] = 0;   // 绿（最暗：2/255 ≈ 0.8%，WS2812 稳定显示下限）
            } else if (s == LedState::RECONNECTING) {
                grb[0] = 48; grb[1] = 96; grb[2] = 0;   // 橙（R+G）
            } else {
                grb[0] = 0;  grb[1] = 64; grb[2] = 0;   // 红
            }
            led_write(grb);
            last_state = s;
            last_on = on;
        }
        ++tick;
        vTaskDelay(pdMS_TO_TICKS(TICK_MS));
    }
}

void led_status_set(LedState s) { s_led_state = s; }
LedState led_status_get(void) { return s_led_state; }

void led_status_init(void)
{
    rmt_tx_channel_config_t chan_cfg = {};
    chan_cfg.gpio_num = (gpio_num_t)LED_GPIO_PIN;
    chan_cfg.clk_src = RMT_CLK_SRC_DEFAULT;
    chan_cfg.resolution_hz = LED_RMT_RESOLUTION_HZ;
    chan_cfg.mem_block_symbols = 64;
    chan_cfg.trans_queue_depth = 4;
    esp_err_t err = rmt_new_tx_channel(&chan_cfg, &s_chan);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "RMT 通道创建失败: %s", esp_err_to_name(err));
        return;
    }

    rmt_simple_encoder_config_t enc_cfg = {};
    enc_cfg.callback = led_encoder_cb;
    err = rmt_new_simple_encoder(&enc_cfg, &s_enc);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "RMT 编码器创建失败: %s", esp_err_to_name(err));
        return;
    }

    err = rmt_enable(s_chan);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "RMT 使能失败: %s", esp_err_to_name(err));
        return;
    }

    /* 优先级 4，严格低于 relay_task 的 5；栈 2048 足够（只做 RMT + delay） */
    xTaskCreate(led_status_task, "led_status_task", 2048, NULL, 4, NULL);
    ESP_LOGI(TAG, "LED 状态任务已启动, GPIO=%d", LED_GPIO_PIN);
}
