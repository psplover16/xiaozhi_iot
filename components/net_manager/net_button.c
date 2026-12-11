/**
 * @file net_button.c
 * @brief Mode-button handling split out of net_mode_ctrl.c (G-11 spirit).
 *        Gesture semantics unchanged in G-01; new gestures belong to G-09.
 */
#include "net_manager_priv.h"

#include <stdatomic.h>
#include "esp_log.h"

static const char *TAG = "net_button";
#define BTN_SHORT_DEBOUNCE_MS 50LL
#define BTN_LONG_PRESS_MS     1500LL

static bool    s_btn_tracking = false;
static bool    s_btn_long_handled = false;
static bool    s_wait_boot_release = false;
static int64_t s_btn_press_ms = 0;

void net_button_init(bool wait_boot_release)
{
    s_btn_tracking = false;
    s_btn_long_handled = false;
    s_wait_boot_release = wait_boot_release;
}

void net_mode_ctrl_process_button(bool is_pressed, int64_t now_ms)
{
    if (s_wait_boot_release) {
        if (!is_pressed) {
            s_wait_boot_release = false;
        }
        return;
    }
    if (is_pressed) {
        if (!s_btn_tracking) {
            s_btn_tracking = true;
            s_btn_long_handled = false;
            s_btn_press_ms = now_ms;
        } else if (!s_btn_long_handled &&
                   (now_ms - s_btn_press_ms) >= BTN_LONG_PRESS_MS) {
            s_btn_long_handled = true;
            ESP_LOGI(TAG, "長按滿 1.5s，立即強制啟動 SoftAP 熱點配網");
            net_mode_ctrl_force_ap_setup();
        }
    } else if (s_btn_tracking) {
        int64_t held_ms = now_ms - s_btn_press_ms;
        bool was_long = s_btn_long_handled;
        s_btn_tracking = false;
        s_btn_long_handled = false;
        if (!was_long && held_ms >= BTN_SHORT_DEBOUNCE_MS) {
            bool next_wifi = !net_switch_wifi();
            ESP_LOGI(TAG, "短按切換 Wi-Fi -> %s", next_wifi ? "開啟" : "關閉");
            (void)net_manager_set_wifi_enabled(next_wifi);
        }
    }
}
