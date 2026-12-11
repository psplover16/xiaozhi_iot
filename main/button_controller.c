/**
 * @file button_controller.c
 * @brief T-06-02 runtime/boot owner for the GPIO 1 mode button.
 *        Gesture judgement and actions stay in net_manager's
 *        button_core.h/net_button.c (Unity-tested there); this file
 *        owns sampling: the debounced >300 ms boot-hold check and
 *        the 20 ms runtime polling task.
 */
#include "button_controller.h"
#include "button_core.h"
#include "board_bsp.h"
#include "net_manager.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "button_ctrl";
#define BTN_POLL_MS      20U
#define BTN_BOOT_POLL_MS 10U
#define BTN_BOOT_MAX_MS  1000LL /* safety cap; core settles earlier */
static TaskHandle_t s_task = NULL;

bool button_controller_boot_unity_requested(void)
{
    button_boot_core_t core;
    int64_t start = esp_timer_get_time() / 1000LL;
    button_boot_core_init(&core, start);
    while (1) {
        int64_t now = esp_timer_get_time() / 1000LL;
        btn_boot_decision_t d =
            button_boot_core_sample(&core, board_btn_is_pressed(), now);
        if (d == BTN_BOOT_UNITY) return true;
        if (d == BTN_BOOT_NORMAL) return false;
        if ((now - start) >= BTN_BOOT_MAX_MS) return false;
        vTaskDelay(pdMS_TO_TICKS(BTN_BOOT_POLL_MS));
    }
}

static void button_task(void *arg)
{
    (void)arg;
    TickType_t last = xTaskGetTickCount();
    while (1) {
        net_manager_button_sample(board_btn_is_pressed(),
                                  esp_timer_get_time() / 1000LL);
        vTaskDelayUntil(&last, pdMS_TO_TICKS(BTN_POLL_MS));
    }
}

esp_err_t button_controller_start(void)
{
    if (s_task != NULL) return ESP_OK;
    if (xTaskCreatePinnedToCore(button_task, "button_ctrl", 3072, NULL,
                                5, &s_task, 0) != pdPASS) {
        s_task = NULL;
        ESP_LOGE(TAG, "button task create failed");
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "button controller started (20 ms poll, core 0)");
    return ESP_OK;
}
