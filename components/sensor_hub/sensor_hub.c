/**
 * @file sensor_hub.c
 * @brief T-01-05 async sampling hub (Core 0, prio 5, 1s tick):
 *        SGP41 fixed 1s, SHT41/GY-30 per config, live cache + peaks,
 *        archive record every log_interval_sec via callback.
 *        Sensor failure degrades that channel only (status mask).
 */
#include "sensor_hub.h"
#include "sensor_snapshot.h"
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_sntp.h"
#include "esp_log.h"
#include "board_config.h"
#include "board_bsp.h"
#include "env_sensors_drv.h"
#include "sht41.h"
#include "sgp41.h"

static const char *TAG = "sensor_hub";
#define HUB_TICK_MS            1000U
#define HUB_TASK_STACK         5120U
#define HUB_TASK_PRIO          5U
#define HUB_TASK_CORE          0
#define SGP41_WARMUP_SEC       45U
#define SNTP_TIMEOUT_MS        10000U

static sensor_new_record_cb s_cb = NULL;
static TaskHandle_t s_task = NULL;
static bool s_init = false, s_ds3231 = false, s_gy30 = false;
static bool s_sht41 = false, s_sgp41 = false;
static sensor_live_cache_t s_cache = {0};
static sensor_snapshot_state_t s_snap = {0};
static volatile uint16_t s_sht_sec = SYS_CONFIG_DEFAULT_SHT41_SEC;
static volatile uint16_t s_gy_sec = SYS_CONFIG_DEFAULT_GY30_SEC;
static volatile uint16_t s_log_sec = SYS_CONFIG_DEFAULT_LOG_SEC;
static uint32_t s_sgp_ticks = 0;

void sensor_hub_set_intervals(uint16_t sht41_sec, uint16_t gy30_sec, uint16_t log_sec)
{
    s_sht_sec = sht41_sec ? sht41_sec : SYS_CONFIG_DEFAULT_SHT41_SEC;
    s_gy_sec = gy30_sec ? gy30_sec : SYS_CONFIG_DEFAULT_GY30_SEC;
    s_log_sec = log_sec ? log_sec : SYS_CONFIG_DEFAULT_LOG_SEC;
}

esp_err_t sensor_hub_get_live_cache(sensor_live_cache_t *out)
{
    if (out == NULL) return ESP_ERR_INVALID_ARG;
    if (!s_init || s_cache.cache_mutex == NULL) return ESP_ERR_INVALID_STATE;
    sensor_cache_copy_snapshot(&s_cache, out);
    return ESP_OK;
}

static void cache_lock(void) { xSemaphoreTake(s_cache.cache_mutex, portMAX_DELAY); }
static void cache_unlock(void) { xSemaphoreGive(s_cache.cache_mutex); }
/* seq state is shared with snapshot allocation: serialize on
 * cache_mutex once it exists (boot scan runs after hub init). */
static bool seq_lock(void)
{
    if (s_cache.cache_mutex == NULL) return false;
    cache_lock();
    return true;
}

void sensor_hub_seq_observe(const sensor_record_t *rec)
{
    bool locked = seq_lock();
    seq_state_observe_record(&s_snap.seq, rec);
    if (locked) cache_unlock();
}

void sensor_hub_seq_init_from_scan(const sensor_record_t *recs, size_t count,
                                   const synced_watermark_t *wm)
{
    size_t skipped = 0;
    bool locked = seq_lock();
    seq_state_init_from_scan(&s_snap.seq, recs, count, wm, &skipped);
    uint32_t epoch = s_snap.seq.seq_epoch;
    uint16_t next = s_snap.seq.next_seq;
    if (locked) cache_unlock();
    ESP_LOGI(TAG, "seq continuation: epoch=%lu next=%u scanned=%u skipped_crc=%u",
             (unsigned long)epoch, next,
             (unsigned)count, (unsigned)skipped);
}

static void sample_sht41(uint32_t now)
{
    float t = 0, h = 0;
    if (s_sht41 && sht41_read(&t, &h) == ESP_OK) {
        cache_lock();
        s_cache.current_temp = t; s_cache.current_humi = h;
        s_cache.last_update_sht41 = now;
        s_cache.sensor_status_mask |= SENSOR_STATUS_SHT41_VALID;
        cache_unlock();
    } else {
        cache_lock(); /* 失敗沿用上次值，僅清 valid 標記 */
        s_cache.sensor_status_mask &= (uint16_t)~SENSOR_STATUS_SHT41_VALID;
        cache_unlock();
    }
}

static void sample_gy30(uint32_t now)
{
    uint16_t lux = 0;
    if (s_gy30 && env_gy30_read_lux(&lux) == ESP_OK) {
        cache_lock();
        s_cache.current_lux = lux; s_cache.last_update_gy30 = now;
        s_cache.sensor_status_mask |= SENSOR_STATUS_GY30_VALID;
        cache_unlock();
    } else {
        cache_lock();
        s_cache.sensor_status_mask &= (uint16_t)~SENSOR_STATUS_GY30_VALID;
        cache_unlock();
    }
}

static void sample_sgp41(uint32_t now)
{
    s_sgp_ticks++;
    float t = SGP41_DEFAULT_COMP_TEMP_C, h = SGP41_DEFAULT_COMP_HUMI_RH;
    cache_lock();
    if (s_cache.sensor_status_mask & SENSOR_STATUS_SHT41_VALID) {
        t = s_cache.current_temp; h = s_cache.current_humi;
    }
    cache_unlock();
    int32_t voc = 0, nox = 0;
    bool warmup = (s_sgp_ticks <= SGP41_WARMUP_SEC);
    if (s_sgp41 && sgp41_get_indices(t, h, &voc, &nox) == ESP_OK) {
        voc = (voc < 0) ? 0 : ((voc > 500) ? 500 : voc);
        nox = (nox < 0) ? 0 : ((nox > 500) ? 500 : nox);
        cache_lock();
        s_cache.current_voc = (uint16_t)voc;
        s_cache.current_nox = (uint16_t)nox;
        /* Warmup values are live-display only: they must not raise
         * the archive peak (T-01-06). Mirror peaks for live readers. */
        sensor_snapshot_note_sgp41(&s_snap, (uint16_t)voc, (uint16_t)nox, !warmup);
        s_cache.window_peak_voc = s_snap.peak_voc;
        s_cache.window_peak_nox = s_snap.peak_nox;
        s_cache.last_update_sgp41 = now;
        s_cache.sensor_status_mask &= (uint16_t)~SENSOR_STATUS_SGP41_VALID;
        if (warmup) s_cache.sensor_status_mask |= SENSOR_STATUS_SGP41_WARMUP;
        else {
            s_cache.sensor_status_mask &= (uint16_t)~SENSOR_STATUS_SGP41_WARMUP;
            s_cache.sensor_status_mask |= SENSOR_STATUS_SGP41_VALID;
        }
        cache_unlock();
    } else {
        cache_lock();
        s_cache.sensor_status_mask &= (uint16_t)~(SENSOR_STATUS_SGP41_VALID |
                                                  SENSOR_STATUS_SGP41_WARMUP);
        cache_unlock();
    }
}

esp_err_t sensor_hub_build_record_snapshot(sensor_record_t *out)
{
    if (out == NULL) return ESP_ERR_INVALID_ARG;
    /* Before init there is no mutex to take: fail without consuming
     * a seq or resetting the peak window. */
    if (!s_init || s_cache.cache_mutex == NULL) return ESP_ERR_INVALID_STATE;
    time_t now = time(NULL);
    if (s_ds3231 && now < (time_t)SENSOR_SNAPSHOT_VALID_EPOCH_MIN) {
        /* I2C resync outside the mutex so sampling is not blocked. */
        if (env_ds3231_sync_to_system() == ESP_OK) now = time(NULL);
    }
    cache_lock();
    now = time(NULL); /* align timestamp with the snapshot instant */
    bool synced = now >= (time_t)SENSOR_SNAPSHOT_VALID_EPOCH_MIN &&
                  now <= (time_t)UINT32_MAX;
    uint32_t ts = synced ? (uint32_t)now : 0U;
    /* RTC flag = clock believed synced (DS3231/NTP) with a plausible
     * epoch, not merely "DS3231 present" (OSF/garbage time excluded
     * by the epoch floor in sensor_snapshot_build). */
    bool ok = sensor_snapshot_build(&s_snap, &s_cache, ts, synced, out);
    s_cache.window_peak_voc = s_snap.peak_voc;
    s_cache.window_peak_nox = s_snap.peak_nox;
    cache_unlock();
    return ok ? ESP_OK : ESP_FAIL;
}

static void sensor_hub_task(void *arg)
{
    (void)arg;
    TickType_t last = xTaskGetTickCount();
    uint32_t tick = 0;
    ESP_LOGI(TAG, "sensor_hub_task Core %d prio %d (SGP41 1s, SHT41 %us, GY30 %us, log %us)",
             xPortGetCoreID(), HUB_TASK_PRIO, s_sht_sec, s_gy_sec, s_log_sec);
    while (1) {
        uint32_t now = (uint32_t)time(NULL);
        if (tick % s_sht_sec == 0U) sample_sht41(now);
        sample_sgp41(now); /* 固定 1 秒，不受設定影響 */
        if (tick % s_gy_sec == 0U) sample_gy30(now);
        tick++;
        if (tick % s_log_sec == 0U && s_cb != NULL) {
            sensor_record_t rec;
            if (sensor_hub_build_record_snapshot(&rec) == ESP_OK) s_cb(&rec);
        }
        vTaskDelayUntil(&last, pdMS_TO_TICKS(HUB_TICK_MS));
    }
}

esp_err_t sensor_hub_init(sensor_new_record_cb on_record_cb)
{
    if (s_cache.cache_mutex == NULL) {
        s_cache.cache_mutex = xSemaphoreCreateMutex();
        if (s_cache.cache_mutex == NULL) return ESP_ERR_NO_MEM;
    }
    if (getenv("TZ") == NULL) { setenv("TZ", "CST-8", 1); tzset(); }
    s_cb = on_record_cb;
    s_ds3231 = (env_ds3231_init() == ESP_OK);
    if (s_ds3231) (void)env_ds3231_sync_to_system();
    s_gy30 = (env_gy30_init() == ESP_OK);
    s_sht41 = (sht41_init() == ESP_OK);
    s_sgp41 = (sgp41_init() == ESP_OK);
    if (s_sgp41) sgp41_algo_init();
    s_sgp_ticks = 0;
    cache_lock();
    s_cache.current_temp = 0; s_cache.current_humi = 0; s_cache.current_lux = 0;
    s_cache.current_voc = INVALID_VOC_VALUE; s_cache.current_nox = INVALID_NOX_VALUE;
    s_cache.window_peak_voc = 0; s_cache.window_peak_nox = 0;
    s_cache.last_update_sht41 = 0; s_cache.last_update_sgp41 = 0;
    s_cache.last_update_gy30 = 0;
    s_cache.sensor_status_mask = s_ds3231 ? SENSOR_STATUS_RTC_VALID : 0U;
    sensor_snapshot_reset_peaks(&s_snap); /* seq continuation preserved */
    cache_unlock();
    s_init = true;
    ESP_LOGI(TAG, "sensor_hub init RTC=%d GY30=%d SHT41=%d SGP41=%d",
             s_ds3231, s_gy30, s_sht41, s_sgp41);
    return ESP_OK;
}

esp_err_t sensor_hub_start_task(void)
{
    if (!s_init) return ESP_ERR_INVALID_STATE;
    if (s_task != NULL) return ESP_OK;
    if (xTaskCreatePinnedToCore(sensor_hub_task, "sensor_hub_task", HUB_TASK_STACK,
                                NULL, HUB_TASK_PRIO, &s_task, HUB_TASK_CORE) != pdPASS) {
        s_task = NULL;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t sensor_hub_sync_ntp(void)
{
    if (esp_sntp_enabled()) esp_sntp_stop();
    esp_sntp_setoperatingmode(ESP_SNTP_OPMODE_POLL);
    esp_sntp_setservername(0, "pool.ntp.org");
    esp_sntp_setservername(1, "time.google.com");
    esp_sntp_init();
    uint32_t elapsed = 0;
    while (sntp_get_sync_status() != SNTP_SYNC_STATUS_COMPLETED) {
        if (elapsed >= SNTP_TIMEOUT_MS) return ESP_ERR_TIMEOUT;
        vTaskDelay(pdMS_TO_TICKS(200));
        elapsed += 200U;
    }
    time_t now = time(NULL);
    struct tm tmv = {0};
    localtime_r(&now, &tmv);
    if (!s_ds3231) return ESP_ERR_NOT_FOUND;
    return env_ds3231_set_time(&tmv);
}

uint32_t sensor_hub_get_date_yyyymmdd(uint32_t unix_ts)
{
    time_t ts = (time_t)unix_ts;
    struct tm tmv = {0};
    localtime_r(&ts, &tmv);
    return (uint32_t)(tmv.tm_year + 1900) * 10000U +
           (uint32_t)(tmv.tm_mon + 1) * 100U + (uint32_t)tmv.tm_mday;
}
