/**
 * @file sensor_hub.c
 * @brief T-01-05 async sampling hub (Core 0, prio 5, 1s tick):
 *        SGP41 fixed 1s, SHT41/GY-30 per config, live cache + peaks,
 *        archive record every log_interval_sec via callback.
 *        Sensor failure degrades that channel only (status mask).
 *        Schedule/apply/compensation logic lives in the pure,
 *        mock-testable sensor_hub_core (T-01-07); this file owns
 *        the task, cache_mutex and the real driver calls. Driver
 *        reads run outside the mutex, apply_* under it.
 */
#include "sensor_hub.h"
#include "sensor_hub_core.h"
#include "sensor_snapshot.h"
#include "seq_reserve.h"
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_timer.h"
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

static sensor_new_record_cb s_cb = NULL;
static void cache_lock(void);
static void cache_unlock(void);
static sensor_warn_cb s_warn_cb = NULL;
static sensor_audio_busy_cb s_busy_cb = NULL;
static sgp41_warn_t s_warn;
static bool s_warn_ready = false;

void sensor_hub_register_warn_cb(sensor_warn_cb cb, sensor_audio_busy_cb busy)
{
    s_warn_cb = cb;
    s_busy_cb = busy;
    if (!s_warn_ready) { sgp41_warn_init(&s_warn, NULL); s_warn_ready = true; }
}

bool sensor_hub_is_sgp41_warning(void)
{
    return s_warn_ready && s_warn.warning;
}

void sensor_hub_set_warn_cfg(const sgp41_warn_cfg_t *cfg)
{
    if (!s_warn_ready) { sgp41_warn_init(&s_warn, cfg); s_warn_ready = true; }
    else sgp41_warn_set_cfg(&s_warn, cfg);
}

static TaskHandle_t s_task = NULL;
static bool s_init = false, s_ds3231 = false, s_gy30 = false;
static bool s_sht41 = false, s_sgp41 = false;
static sensor_hub_core_t s_core = {
    .sht_sec = SYS_CONFIG_DEFAULT_SHT41_SEC,
    .gy_sec = SYS_CONFIG_DEFAULT_GY30_SEC,
    .log_sec = SYS_CONFIG_DEFAULT_LOG_SEC,
    .cache = {.current_voc = INVALID_VOC_VALUE,
              .current_nox = INVALID_NOX_VALUE},
};

void sensor_hub_set_intervals(uint16_t sht41_sec, uint16_t gy30_sec, uint16_t log_sec)
{
    sensor_hub_core_set_intervals(&s_core, sht41_sec, gy30_sec, log_sec);
}

esp_err_t sensor_hub_get_live_cache(sensor_live_cache_t *out)
{
    if (out == NULL) return ESP_ERR_INVALID_ARG;
    if (!s_init || s_core.cache.cache_mutex == NULL) return ESP_ERR_INVALID_STATE;
    sensor_cache_copy_snapshot(&s_core.cache, out);
    return ESP_OK;
}

static void cache_lock(void) { xSemaphoreTake(s_core.cache.cache_mutex, portMAX_DELAY); }
static void cache_unlock(void) { xSemaphoreGive(s_core.cache.cache_mutex); }

static void eval_sgp41_warning(void)
{
    if (!s_warn_ready || s_warn_cb == NULL) return;
    cache_lock();
    uint16_t voc = s_core.cache.current_voc;
    uint16_t nox = s_core.cache.current_nox;
    uint16_t mask = s_core.cache.sensor_status_mask;
    cache_unlock();
    bool valid = (mask & SENSOR_STATUS_SGP41_VALID) &&
                 !(mask & SENSOR_STATUS_SGP41_WARMUP) &&
                 voc != INVALID_VOC_VALUE && nox != INVALID_NOX_VALUE;
    bool busy = s_busy_cb ? s_busy_cb() : false;
    uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
    sgp41_warn_result_t r = sgp41_warn_step(&s_warn, voc, nox, valid, busy, now_ms);
    bool beeped = s_warn_cb(r.warning, r.beep_due);
    if (r.beep_due && beeped) sgp41_warn_beep_done(&s_warn, now_ms);
}
/* seq state is shared with snapshot allocation: serialize on
 * cache_mutex once it exists (boot scan runs after hub init). */
static bool seq_lock(void)
{
    if (s_core.cache.cache_mutex == NULL) return false;
    cache_lock();
    return true;
}

void sensor_hub_seq_observe(const sensor_record_t *rec)
{
    bool locked = seq_lock();
    seq_state_observe_record(&s_core.snap.seq, rec);
    if (locked) cache_unlock();
}

void sensor_hub_seq_init_from_scan(const sensor_record_t *recs, size_t count,
                                   const synced_watermark_t *wm)
{
    size_t skipped = 0;
    bool locked = seq_lock();
    seq_state_init_from_scan(&s_core.snap.seq, recs, count, wm, &skipped);
    uint32_t epoch = s_core.snap.seq.seq_epoch;
    uint16_t next = s_core.snap.seq.next_seq;
    if (locked) cache_unlock();
    ESP_LOGI(TAG, "seq continuation: epoch=%lu next=%u scanned=%u skipped_crc=%u",
             (unsigned long)epoch, next,
             (unsigned)count, (unsigned)skipped);
}

/* 開機掃描後主動預留下一區塊（ensure 亦會在首次配發時 lazy 執行）。 */
void sensor_hub_seq_reserve_boot(void)
{
    bool locked = seq_lock();
    bool ok = seq_reserve_ensure(&s_core.snap.seq);
    uint32_t epoch = s_core.snap.seq.seq_epoch;
    uint16_t next = s_core.snap.seq.next_seq;
    if (locked) cache_unlock();
    ESP_LOGI(TAG, "seq reserve boot ok=%d epoch=%lu next=%u",
             (int)ok, (unsigned long)epoch, (unsigned)next);
}

static void sample_sht41(uint32_t now)
{
    float t = 0, h = 0;
    bool ok = s_sht41 && sht41_read(&t, &h) == ESP_OK;
    cache_lock(); /* 失敗沿用上次值，僅清 valid 標記（core apply） */
    sensor_hub_core_apply_sht41(&s_core, ok, t, h, now);
    cache_unlock();
}

static void sample_gy30(uint32_t now)
{
    uint16_t lux = 0;
    bool ok = s_gy30 && env_gy30_read_lux(&lux) == ESP_OK;
    cache_lock();
    sensor_hub_core_apply_gy30(&s_core, ok, lux, now);
    cache_unlock();
}

static void sample_sgp41(uint32_t now)
{
    float t = 0, h = 0;
    cache_lock();
    sensor_hub_core_compensation(&s_core, &t, &h);
    cache_unlock();
    int32_t voc = 0, nox = 0;
    bool ok = s_sgp41 && sgp41_get_indices(t, h, &voc, &nox) == ESP_OK;
    cache_lock();
    sensor_hub_core_apply_sgp41(&s_core, ok, voc, nox, now);
    cache_unlock();
}

esp_err_t sensor_hub_build_record_snapshot(sensor_record_t *out)
{
    if (out == NULL) return ESP_ERR_INVALID_ARG;
    /* Before init there is no mutex to take: fail without consuming
     * a seq or resetting the peak window. */
    if (!s_init || s_core.cache.cache_mutex == NULL) return ESP_ERR_INVALID_STATE;
    time_t now = time(NULL);
    if (s_ds3231 && now < (time_t)SENSOR_SNAPSHOT_VALID_EPOCH_MIN) {
        /* I2C resync outside the mutex so sampling is not blocked. */
        if (env_ds3231_sync_to_system() == ESP_OK) now = time(NULL);
    }
    cache_lock();
    if (!seq_reserve_ensure(&s_core.snap.seq)) {
        cache_unlock(); /* NVS 預留失敗：不配發未預留 seq，下週期重試 */
        return ESP_FAIL;
    }
    now = time(NULL); /* align timestamp with the snapshot instant */
    bool synced = now >= (time_t)SENSOR_SNAPSHOT_VALID_EPOCH_MIN &&
                  now <= (time_t)UINT32_MAX;
    uint32_t ts = synced ? (uint32_t)now : 0U;
    /* RTC flag = clock believed synced (DS3231/NTP) with a plausible
     * epoch, not merely "DS3231 present" (OSF/garbage time excluded
     * by the epoch floor in sensor_snapshot_build). */
    bool ok = sensor_hub_core_build_record(&s_core, ts, synced, out);
    cache_unlock();
    return ok ? ESP_OK : ESP_FAIL;
}

static void sensor_hub_task(void *arg)
{
    (void)arg;
    TickType_t last = xTaskGetTickCount();
    uint32_t tick = 0;
    ESP_LOGI(TAG, "sensor_hub_task Core %d prio %d (SGP41 1s, SHT41 %us, GY30 %us, log %us)",
             xPortGetCoreID(), HUB_TASK_PRIO, s_core.sht_sec, s_core.gy_sec, s_core.log_sec);
    while (1) {
        uint32_t now = (uint32_t)time(NULL);
        uint32_t due = sensor_hub_schedule(tick, s_core.sht_sec,
                                           s_core.gy_sec, s_core.log_sec);
        if (due & SENSOR_HUB_DUE_SHT41) sample_sht41(now);
        sample_sgp41(now); /* 固定 1 秒，不受設定影響 */
        eval_sgp41_warning(); /* G-08 */
        if (due & SENSOR_HUB_DUE_GY30) sample_gy30(now);
        tick++;
        if ((due & SENSOR_HUB_DUE_LOG) && s_cb != NULL) {
            sensor_record_t rec;
            if (sensor_hub_build_record_snapshot(&rec) == ESP_OK) s_cb(&rec);
        }
        vTaskDelayUntil(&last, pdMS_TO_TICKS(HUB_TICK_MS));
    }
}

esp_err_t sensor_hub_init(sensor_new_record_cb on_record_cb)
{
    if (s_core.cache.cache_mutex == NULL) {
        s_core.cache.cache_mutex = xSemaphoreCreateMutex();
        if (s_core.cache.cache_mutex == NULL) return ESP_ERR_NO_MEM;
    }
    if (getenv("TZ") == NULL) { setenv("TZ", "CST-8", 1); tzset(); }
    s_cb = on_record_cb;
    s_ds3231 = (env_ds3231_init() == ESP_OK);
    if (s_ds3231) (void)env_ds3231_sync_to_system();
    s_gy30 = (env_gy30_init() == ESP_OK);
    s_sht41 = (sht41_init() == ESP_OK);
    s_sgp41 = (sgp41_init() == ESP_OK);
    if (s_sgp41) sgp41_algo_init();
    cache_lock();
    /* Resets cache/peaks/warmup, preserves seq continuation,
     * cache_mutex and the configured intervals. */
    sensor_hub_core_init(&s_core, s_core.sht_sec, s_core.gy_sec, s_core.log_sec);
    if (s_ds3231) s_core.cache.sensor_status_mask |= SENSOR_STATUS_RTC_VALID;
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

esp_err_t sensor_hub_rtc_writeback(void)
{
    if (!s_ds3231) return ESP_ERR_NOT_FOUND;
    time_t now = time(NULL);
    struct tm tmv = {0};
    localtime_r(&now, &tmv);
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
