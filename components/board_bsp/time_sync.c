/**
 * @file time_sync.c
 * @brief T-06-03 SNTP calibration + DS3231 write-back.
 *        Non-blocking: time_sync_start() (re)arms SNTP with the
 *        configured server primary and pool.ntp.org fallback, sets
 *        the POSIX TZ from the configured offset (default UTC+8),
 *        and returns at once; the SNTP notification callback then
 *        writes the corrected local time back to the DS3231 through
 *        the registered callback (env_sensors owns the RTC driver,
 *        board_bsp must not depend on it). Replaces the old blocking
 *        sensor_hub_sync_ntp() that hard-coded pool.ntp.org /
 *        time.google.com, ignored the Web setting, and stalled the
 *        net task (button, drain) for up to 10 s.
 */
#include "board_bsp.h"
#include "board_bsp_priv.h"
#include "time_sync_core.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_sntp.h"
#include "esp_timer.h"

static const char *TAG = "time_sync";
#define TIME_SYNC_INTERVAL_MS 3600000U /* hourly re-sync */
static SemaphoreHandle_t s_mutex = NULL;
static char s_primary[64];
static char s_fallback[64];
static time_sync_rtc_write_cb s_rtc_cb = NULL;
static void *s_rtc_ctx = NULL;
static int64_t s_start_ms = 0;
static volatile bool s_synced = false;

void time_sync_init(void)
{
    if (s_mutex == NULL) s_mutex = xSemaphoreCreateMutex();
}

bool time_sync_is_synced(void) { return s_synced; }

static void on_sntp_synced(struct timeval *tv)
{
    if (tv == NULL || !time_sync_epoch_plausible((int64_t)tv->tv_sec)) {
        ESP_LOGW(TAG, "SNTP epoch implausible, RTC not written");
        return;
    }
    int64_t elapsed = esp_timer_get_time() / 1000LL - s_start_ms;
    s_synced = true;
    ESP_LOGI(TAG, "SNTP synced in %lld ms%s", (long long)elapsed,
             elapsed > 5000LL ? " (>5s acceptance target)" : "");
    time_sync_rtc_write_cb cb = s_rtc_cb;
    if (cb != NULL) {
        esp_err_t err = cb(s_rtc_ctx); /* DS3231 write-back */
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "DS3231 write-back failed: %s",
                     esp_err_to_name(err));
        }
    }
}

esp_err_t time_sync_start(const char *ntp_server, int8_t tz_offset_hours,
                          time_sync_rtc_write_cb rtc_cb, void *rtc_ctx)
{
    time_sync_init();
    if (s_mutex == NULL) return ESP_ERR_NO_MEM;
    if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(1000)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    time_sync_servers_t srv = time_sync_select_servers(ntp_server);
    strncpy(s_primary, srv.primary, sizeof(s_primary) - 1U);
    s_primary[sizeof(s_primary) - 1U] = '\0';
    strncpy(s_fallback, srv.fallback, sizeof(s_fallback) - 1U);
    s_fallback[sizeof(s_fallback) - 1U] = '\0';
    s_rtc_cb = rtc_cb;
    s_rtc_ctx = rtc_ctx;

    char tz[16];
    (void)time_sync_format_tz(tz_offset_hours, tz, sizeof(tz));
    setenv("TZ", tz, 1);
    tzset();

    if (esp_sntp_enabled()) esp_sntp_stop();
    esp_sntp_setoperatingmode(ESP_SNTP_OPMODE_POLL);
    esp_sntp_setservername(0, s_primary);
    esp_sntp_setservername(1, s_fallback);
    esp_sntp_set_time_sync_notification_cb(on_sntp_synced);
    esp_sntp_set_sync_interval(TIME_SYNC_INTERVAL_MS);
    s_start_ms = esp_timer_get_time() / 1000LL;
    esp_sntp_init();
    xSemaphoreGive(s_mutex);
    ESP_LOGI(TAG, "SNTP armed: %s (fallback %s), TZ=%s", s_primary,
             s_fallback, tz);
    return ESP_OK;
}
