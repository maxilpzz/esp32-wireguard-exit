#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "led_strip.h"
#include "sdkconfig.h"
#include "status_led.h"

static const char *TAG = "led";
static led_strip_handle_t s_strip;
static volatile led_state_t s_state = LED_NEEDS_CONFIG;

#define BRIGHT 24 /* 0-255; kept low so it isn't blinding */

static void show(uint8_t r, uint8_t g, uint8_t b)
{
    if (!s_strip) {
        return;
    }
    if (r == 0 && g == 0 && b == 0) {
        led_strip_clear(s_strip);
    } else {
        led_strip_set_pixel(s_strip, 0, r, g, b);
        led_strip_refresh(s_strip);
    }
}

static void led_task(void *arg)
{
    uint32_t tick = 0; /* 1 tick = 100 ms */
    for (;;) {
        switch (s_state) {
        case LED_NEEDS_CONFIG:
            (tick % 20) < 10 ? show(0, 0, BRIGHT) : show(0, 0, 0);
            break;
        case LED_CONNECTING:
            (tick % 4) < 2 ? show(BRIGHT, BRIGHT / 2, 0) : show(0, 0, 0);
            break;
        case LED_CONNECTED:
            show(0, BRIGHT, 0);
            break;
        case LED_TUNNEL_DOWN:
            (tick % 10) < 5 ? show(0, BRIGHT, BRIGHT) : show(0, 0, 0);
            break;
        case LED_ERROR: {
            uint32_t t = tick % 15;
            (t == 0 || t == 2) ? show(BRIGHT, 0, 0) : show(0, 0, 0);
            break;
        }
        }
        tick++;
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}

void status_led_init(void)
{
    led_strip_config_t strip_cfg = {
        .strip_gpio_num = CONFIG_ROUTER_LED_GPIO,
        .max_leds = 1,
        .led_pixel_format = LED_PIXEL_FORMAT_GRB,
        .led_model = LED_MODEL_WS2812,
        .flags.invert_out = false,
    };
    led_strip_rmt_config_t rmt_cfg = {
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = 10 * 1000 * 1000,
        .flags.with_dma = false,
    };
    if (led_strip_new_rmt_device(&strip_cfg, &rmt_cfg, &s_strip) != ESP_OK) {
        ESP_LOGW(TAG, "Could not start the LED on GPIO%d", CONFIG_ROUTER_LED_GPIO);
        s_strip = NULL;
    }
    show(0, 0, 0);
    xTaskCreate(led_task, "led", 2048, NULL, 2, NULL);
}

void status_led_set(led_state_t state)
{
    s_state = state;
}
