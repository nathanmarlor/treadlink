#include "sdkconfig.h"
#include "led_status.h"
#if CONFIG_IDF_TARGET_ESP32C3
#include "driver/rmt_tx.h"
#else
#include "driver/gpio.h"
#endif
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"

#if CONFIG_IDF_TARGET_ESP32C3
// Elecrow ESP32-C3 Mini has a WS2812 RGB LED on GPIO 8
#define LED_GPIO        8
#define RMT_HZ          (10 * 1000 * 1000)  // 0.1 us per tick
#else
// XIAO ESP32-S3 has a single-color orange LED on GPIO 21 (active low)
#define LED_GPIO        21
#endif
#define TASK_STACK_SIZE 2048

// Short delay slice for responsive state transitions
#define TICK_MS 50

static const char *TAG = "led_status";

static volatile led_state_t s_state = LED_STATE_NO_CONNECTION;
static TaskHandle_t s_task_handle;

#if CONFIG_IDF_TARGET_ESP32C3

static rmt_channel_handle_t s_rmt_chan;
static rmt_encoder_handle_t s_rmt_encoder;

static void ws2812_write(uint8_t red, uint8_t green, uint8_t blue)
{
    const uint8_t grb[3] = { green, red, blue };
    const rmt_transmit_config_t tx_cfg = { .loop_count = 0 };

    if (rmt_transmit(s_rmt_chan, s_rmt_encoder, grb, sizeof(grb), &tx_cfg) == ESP_OK) {
        // grb is on the stack, so wait until it has been sent
        rmt_tx_wait_all_done(s_rmt_chan, 100);
    }
}

static void led_on(void)  { ws2812_write(24, 6, 0); }  // dim orange
static void led_off(void) { ws2812_write(0, 0, 0); }

static esp_err_t led_hw_init(void)
{
    const rmt_tx_channel_config_t chan_cfg = {
        .gpio_num = LED_GPIO,
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = RMT_HZ,
        .mem_block_symbols = 48,  // one LED (24 bits) fits without refills
        .trans_queue_depth = 1,
    };
    esp_err_t err = rmt_new_tx_channel(&chan_cfg, &s_rmt_chan);
    if (err != ESP_OK) return err;

    // WS2812 bit timing: 0 = 0.3 us high + 0.9 us low, 1 = 0.9 us high + 0.3 us low
    const rmt_bytes_encoder_config_t enc_cfg = {
        .bit0 = { .level0 = 1, .duration0 = 3, .level1 = 0, .duration1 = 9 },
        .bit1 = { .level0 = 1, .duration0 = 9, .level1 = 0, .duration1 = 3 },
        .flags.msb_first = 1,
    };
    err = rmt_new_bytes_encoder(&enc_cfg, &s_rmt_encoder);
    if (err != ESP_OK) return err;

    return rmt_enable(s_rmt_chan);
}

#else

static void led_on(void)  { gpio_set_level(LED_GPIO, 0); }
static void led_off(void) { gpio_set_level(LED_GPIO, 1); }

static esp_err_t led_hw_init(void)
{
    gpio_config_t io_conf = {
        .pin_bit_mask = (1ULL << LED_GPIO),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    return gpio_config(&io_conf);
}

#endif

// Sleep in small slices so state changes take effect quickly
static bool delay_check(int ms, led_state_t expected)
{
    while (ms > 0) {
        int slice = ms > TICK_MS ? TICK_MS : ms;
        vTaskDelay(pdMS_TO_TICKS(slice));
        ms -= slice;
        if (s_state != expected) return false; // state changed, abort pattern
    }
    return true;
}

static void led_task(void *arg)
{
    while (1) {
        led_state_t state = s_state;

        switch (state) {
        case LED_STATE_NO_CONNECTION:
            // Slow blink: 1s on / 1s off
            led_on();
            if (!delay_check(1000, state)) break;
            led_off();
            delay_check(1000, state);
            break;

        case LED_STATE_SCANNING:
            // Fast blink: 100ms on / 100ms off
            led_on();
            if (!delay_check(100, state)) break;
            led_off();
            delay_check(100, state);
            break;

        case LED_STATE_TREADMILL_ONLY:
            // Double blink: on-off-on then long off
            led_on();
            if (!delay_check(200, state)) break;
            led_off();
            if (!delay_check(200, state)) break;
            led_on();
            if (!delay_check(200, state)) break;
            led_off();
            delay_check(1000, state);
            break;

        case LED_STATE_BOTH_CONNECTED:
            // Solid on
            led_on();
            delay_check(500, state);
            break;

        case LED_STATE_WIFI_AP:
            // Triple quick blink
            for (int i = 0; i < 3; i++) {
                led_on();
                if (!delay_check(100, state)) break;
                led_off();
                if (!delay_check(100, state)) break;
            }
            delay_check(800, state);
            break;
        }
    }
}

esp_err_t led_status_init(void)
{
    esp_err_t err = led_hw_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "LED init failed: %s", esp_err_to_name(err));
        return err;
    }

    led_off();

    xTaskCreate(led_task, "led_task", TASK_STACK_SIZE, NULL, 1, &s_task_handle);
    ESP_LOGI(TAG, "LED status initialized on GPIO %d", LED_GPIO);
    return ESP_OK;
}

void led_status_set(led_state_t state)
{
    if (s_state != state) {
        s_state = state;
        ESP_LOGD(TAG, "LED state -> %d", state);
    }
}

led_state_t led_status_get(void)
{
    return s_state;
}
