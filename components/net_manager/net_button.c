/**
 * @file net_button.c
 * @brief G-09: mode-button actions on top of button_core.h gestures.
 *        Sampling is owned by main/button_controller.c (T-06-02,
 *        dedicated task); this file is the single gesture->action
 *        dispatch so Unity tests and runtime cannot drift.
 *        Boot hold = Unity menu (main.c) and is separated from daily
 *        gestures by the core's wait-release guard.
 */
#include "net_manager_priv.h"
#include "button_core.h"

#include "esp_log.h"

static const char *TAG = "net_button";
static button_core_t s_core;

void net_button_init(bool boot_pressed)
{
    button_core_init(&s_core, boot_pressed);
}

void net_manager_button_sample(bool is_pressed, int64_t now_ms)
{
    btn_event_t ev = button_core_sample(&s_core, is_pressed, now_ms);
    switch (ev) {
    case BTN_EVENT_SHORT:
        if (net_mgr_is_audio_busy()) {
            /* Playing: barge-in takes priority over Wi-Fi toggle. */
            ESP_LOGI(TAG, "Short press while playing: barge-in");
            net_manager_abort_voice_stream();
            net_mgr_notify_barge_in();
        } else {
            bool next_wifi = !net_switch_wifi();
            ESP_LOGI(TAG, "Short press: Wi-Fi -> %s",
                     next_wifi ? "on" : "off");
            (void)net_manager_set_wifi_enabled(next_wifi);
        }
        break;
    case BTN_EVENT_WEB_TOGGLE:
        if (net_mode_is_ap_setup_active()) {
            ESP_LOGI(TAG, "3-10s release: close Web setup AP");
            (void)net_mode_exit_ap_setup();
        } else {
            ESP_LOGI(TAG, "3-10s release: open Web setup AP (manual)");
            (void)net_mode_enter_ap_setup();
        }
        break;
    case BTN_EVENT_FACTORY:
        ESP_LOGW(TAG, "Held 10s: factory reset (no Web toggle first)");
        net_mgr_request_factory_reset();
        break;
    case BTN_EVENT_NONE:
    default:
        break;
    }
}
