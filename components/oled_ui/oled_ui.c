#include "oled_ui.h"
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "oled_ssd1306.h"
#include "oled_render.h"
#include "oled_dimmer.h"

static const char *TAG = "oled_ui";
#define OLED_UI_FRAME_MS 100U /* 10 FPS */
static SemaphoreHandle_t s_mutex;
static TaskHandle_t s_task;
static oled_ui_state_t s_ui;
static bool s_dirty = true;
static uint32_t s_raw_lux = 100;
static bool s_lux_valid;      /* dimmer only consumes valid GY-30 lux */
static bool s_auto_dimming = true;

static void compose_locked(void)
{
    oled_fb_clear();
    oled_render_top(&s_ui);
    oled_render_middle(&s_ui);
    oled_render_bottom(&s_ui);
    s_dirty = false;
}

static void task_oled_ui(void *arg)
{
    (void)arg;
    TickType_t last = xTaskGetTickCount();
    ESP_LOGI(TAG, "task_oled_ui on Core %d (10 FPS)", xPortGetCoreID());
    while (1) {
        bool flush = false;
        if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(20)) == pdTRUE) {
            s_ui.frame++;
            /* 500 ms animation/blink cadence + dirty updates. */
            if (s_dirty || (s_ui.frame % 5U) == 0U) {
                compose_locked();
                flush = true;
            }
            if ((s_ui.frame % 10U) == 0U && s_auto_dimming && s_lux_valid)
                oled_dimmer_update_lux(s_raw_lux);
            xSemaphoreGive(s_mutex);
        }
        if (flush && oled_ssd1306_is_online()) (void)oled_ssd1306_flush();
        vTaskDelayUntil(&last, pdMS_TO_TICKS(OLED_UI_FRAME_MS));
    }
}

esp_err_t oled_ui_init(void)
{
    if (s_mutex == NULL) {
        s_mutex = xSemaphoreCreateMutex();
        if (s_mutex == NULL) return ESP_ERR_NO_MEM;
    }
    esp_err_t hw = oled_ssd1306_init();
    if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        memset(&s_ui, 0, sizeof(s_ui));
        s_ui.net_mode = NET_MODE_OFFLINE;
        s_ui.voice_icon = XIAOZHI_ICON_IDLE;
        s_dirty = true;
        compose_locked();
        xSemaphoreGive(s_mutex);
    }
    if (oled_ssd1306_is_online()) (void)oled_ssd1306_flush();
    else ESP_LOGW(TAG, "OLED offline; framebuffer degraded mode");
    if (s_task == NULL) {
        if (xTaskCreatePinnedToCore(task_oled_ui, "task_oled_ui", 3072,
                                    NULL, 4, &s_task, 1) != pdPASS) {
            s_task = NULL;
            return ESP_ERR_NO_MEM;
        }
    }
    return hw;
}

#define UI_LOCK() (s_mutex && xSemaphoreTake(s_mutex, pdMS_TO_TICKS(50)) == pdTRUE)
#define UI_UNLOCK() do { s_dirty = true; xSemaphoreGive(s_mutex); } while (0)

void oled_ui_update_sensor(const sensor_record_t *rec, const env_stats_t *stats)
{
    if (!UI_LOCK()) return;
    if (rec) {
        s_ui.record = *rec;
        s_ui.has_record = true;
        if (rec->status_flags & REC_FLAG_GY30_VALID) {
            s_raw_lux = rec->lux; s_lux_valid = true;
        }
    }
    if (stats) { s_ui.stats = *stats; s_ui.has_stats = true; }
    UI_UNLOCK();
}

void oled_ui_update_live(const sensor_live_cache_t *live)
{
    if (!live || !UI_LOCK()) return;
    s_ui.live = *live;
    s_ui.live.cache_mutex = NULL;
    s_ui.has_live = true;
    if (live->sensor_status_mask & SENSOR_STATUS_GY30_VALID) {
        s_raw_lux = live->current_lux; s_lux_valid = true;
    }
    UI_UNLOCK();
}

void oled_ui_set_alert_flags(uint8_t f)
{
    if (!UI_LOCK()) return;
    s_ui.alert_flags = f;
    UI_UNLOCK();
}

void oled_ui_set_net_status(net_mode_t mode, const char *label)
{
    if (!UI_LOCK()) return;
    s_ui.net_mode = mode;
    snprintf(s_ui.net_label, sizeof(s_ui.net_label), "%s", label ? label : "");
    UI_UNLOCK();
}

void oled_ui_adjust_contrast_by_lux(uint32_t lux)
{
    if (!UI_LOCK()) return;
    s_raw_lux = lux;
    s_lux_valid = true; /* caller passes valid GY-30 lux only */
    xSemaphoreGive(s_mutex);
}

void oled_ui_set_auto_dimming(bool enabled)
{
    if (!UI_LOCK()) return;
    s_auto_dimming = enabled;
    oled_dimmer_set_enabled(enabled); /* I2C under UI lock, as in task */
    xSemaphoreGive(s_mutex);
}

void oled_ui_set_sync_pending(uint16_t n)
{
    if (!UI_LOCK()) return;
    s_ui.sync_pending = n;
    UI_UNLOCK();
}

void oled_ui_set_sd_present(bool p)
{
    if (!UI_LOCK()) return;
    s_ui.sd_present = p;
    UI_UNLOCK();
}

void oled_ui_set_sgp41_warning(bool w)
{
    if (!UI_LOCK()) return;
    s_ui.sgp41_warning = w;
    UI_UNLOCK();
}

void oled_ui_set_voice_icon(xiaozhi_icon_t icon)
{
    if (!UI_LOCK()) return;
    s_ui.voice_icon = icon;
    UI_UNLOCK();
}

void oled_ui_set_recording(bool recording, uint32_t elapsed_s)
{
    if (!UI_LOCK()) return;
    s_ui.recording = recording;
    s_ui.rec_elapsed_s = elapsed_s;
    if (recording) s_ui.voice_icon = XIAOZHI_ICON_RECORDING;
    UI_UNLOCK();
}
