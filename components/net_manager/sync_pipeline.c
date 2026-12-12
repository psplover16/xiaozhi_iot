/**
 * @file sync_pipeline.c
 * @brief T-06-01 oldest-first three-stage cloud drain state machine.
 *        Stage 1 SD .bin, stage 2 EEPROM (sources registered in that
 *        order by main), stage 3 unlock PSRAM live upload. Peek ->
 *        upload -> advance only the ACK-accepted prefix (G-06A);
 *        partial ACK re-peeks the remainder, ACK loss / zero progress
 *        stops with all unACKed data retained (never deleted, SD file
 *        renamed .synced only by its source after whole-file ACK).
 *        A verification pass repeats the stages until a full pass
 *        uploads nothing, so records spilled offline during the drain
 *        (live-queue overflow) cannot be stranded behind newer live
 *        uploads. sync_engine_* names are kept for existing callers.
 */
#include "net_manager_priv.h"
#include "sync_pipeline_core.h"
#include "cloud_proto_core.h"

#include <stdatomic.h>
#include <string.h>
#include "esp_log.h"

static const char *TAG = "sync_pipeline";
#define SYNC_MAX_PASSES 8U /* verification passes per execute */

static sync_source_t s_sources[SYNC_MAX_SOURCES];
static size_t        s_source_count  = 0;
static atomic_bool   s_live_unlocked = false;
static atomic_bool   s_busy          = false;
static atomic_bool   s_pending       = false;
static atomic_int    s_stage         = SYNC_STAGE_IDLE;
static uint32_t      s_failures      = 0;
static int64_t       s_last_try_ms   = -1000000LL;

void sync_engine_clear_sources(void)
{
    memset(s_sources, 0, sizeof(s_sources));
    s_source_count = 0;
}

esp_err_t sync_engine_register_source(const sync_source_t *source)
{
    if (source == NULL || source->peek_oldest_batch == NULL ||
        source->ack_oldest_batch == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_source_count >= SYNC_MAX_SOURCES) return ESP_ERR_NO_MEM;
    s_sources[s_source_count++] = *source;
    return ESP_OK;
}

void sync_engine_lock_live(void) { atomic_store(&s_live_unlocked, false); }
bool sync_engine_is_live_unlocked(void)
{
    return atomic_load(&s_live_unlocked);
}

/* Wi-Fi recovered / cloud re-enabled / a live record spilled offline:
 * lock live upload and drain at the next poll (immediately, no
 * backoff). Safe from any task. */
void sync_pipeline_trigger(void)
{
    sync_engine_lock_live();
    atomic_store(&s_pending, true);
}

bool sync_pipeline_is_busy(void)
{
    return atomic_load(&s_busy) || atomic_load(&s_pending);
}

sync_stage_t sync_pipeline_stage(void)
{
    return (sync_stage_t)atomic_load(&s_stage);
}

static bool batch_chronological(const sensor_record_t *b, size_t n)
{
    for (size_t i = 1; i < n; i++) {
        if (b[i].timestamp < b[i - 1].timestamp) return false;
    }
    return true;
}

/* Drain one source until peek is empty. *out_uploaded counts ACKed
 * records this call. Any error stops the whole pipeline. */
static esp_err_t drain_source(const sync_source_t *src, const char *name,
                              sync_upload_batch_fn upload_fn,
                              sensor_record_t *batch, size_t *out_uploaded)
{
    /* No-progress guard: if peek keeps returning the identical head
     * after ACK-advance (source ack not actually advancing), stop
     * instead of looping forever re-uploading the same records. */
    uint32_t prev_epoch = 0;
    uint16_t prev_seq = 0;
    size_t prev_count = 0;
    unsigned repeats = 0;
    while (1) {
        size_t count = 0;
        esp_err_t err = src->peek_oldest_batch(batch, SYNC_BATCH_MAX_RECORDS,
                                               &count, src->ctx);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "peek [%s] failed: %s", name, esp_err_to_name(err));
            return err;
        }
        if (count == 0U) return ESP_OK; /* source fully drained */
        if (count > SYNC_BATCH_MAX_RECORDS) count = SYNC_BATCH_MAX_RECORDS;
        if (count == prev_count && prev_count > 0U &&
            batch[0].seq_id == prev_seq &&
            sensor_record_get_epoch(&batch[0]) == prev_epoch) {
            if (++repeats >= 3U) {
                ESP_LOGE(TAG, "[%s] drain made no progress (head seq %u "
                         "repeated), retaining and stopping",
                         name, (unsigned)prev_seq);
                return ESP_ERR_INVALID_STATE;
            }
        } else {
            repeats = 0;
        }
        prev_epoch = sensor_record_get_epoch(&batch[0]);
        prev_seq = batch[0].seq_id;
        prev_count = count;
        if (!batch_chronological(batch, count)) {
            ESP_LOGW(TAG, "[%s] batch timestamps not monotonic", name);
        }
        size_t accepted = 0;
        err = upload_fn(batch, count, &accepted);
        if (sync_drain_decide(err == ESP_OK, accepted, count) ==
            SYNC_DRAIN_STOP_RETAIN) {
            ESP_LOGW(TAG, "[%s] no valid ACK (%s), retaining %u records",
                     name, esp_err_to_name(err), (unsigned)count);
            return err != ESP_OK ? err : ESP_FAIL;
        }
        err = src->ack_oldest_batch(accepted, src->ctx);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "ack-advance [%s] failed: %s", name,
                     esp_err_to_name(err));
            return err;
        }
        *out_uploaded += accepted;
        ESP_LOGI(TAG, "[%s] ACKed %u/%u records", name,
                 (unsigned)accepted, (unsigned)count);
    }
}

esp_err_t sync_engine_execute(sync_upload_batch_fn upload_fn)
{
    if (upload_fn == NULL) return ESP_ERR_INVALID_ARG;
    if (atomic_exchange(&s_busy, true)) return ESP_ERR_INVALID_STATE;
    atomic_store(&s_pending, false); /* triggers during drain re-set it */
    sync_engine_lock_live();
    sensor_record_t batch[SYNC_BATCH_MAX_RECORDS];
    esp_err_t err = ESP_OK;

    for (unsigned pass = 0; pass < SYNC_MAX_PASSES; pass++) {
        size_t uploaded = 0;
        for (size_t idx = 0; idx < s_source_count && err == ESP_OK; idx++) {
            const sync_source_t *src = &s_sources[idx];
            atomic_store(&s_stage, (int)sync_stage_for_source(idx));
            err = drain_source(src, src->name != NULL ? src->name : "?",
                               upload_fn, batch, &uploaded);
        }
        if (err != ESP_OK) break;
        if (uploaded == 0U) { /* full pass empty: backlog is zero */
            atomic_store(&s_stage, SYNC_STAGE_LIVE);
            atomic_store(&s_live_unlocked, true);
            atomic_store(&s_busy, false);
            ESP_LOGI(TAG, "backlog drained, live upload unlocked");
            return ESP_OK;
        }
        /* Records may have spilled offline mid-drain; verify again
         * (SD before EEPROM) instead of unlocking past them. */
    }
    if (err == ESP_OK) err = ESP_ERR_TIMEOUT; /* still arriving; retry */
    atomic_store(&s_stage, SYNC_STAGE_IDLE);
    atomic_store(&s_busy, false);
    return err;
}

/* Net-task poll: drain when cloud is active and live is locked.
 * Triggered retries are immediate; failures back off 5 s doubling
 * to 5 min (G-06A), never busy-retrying. */
void sync_pipeline_poll(bool cloud_active, sync_upload_batch_fn upload_fn,
                        int64_t now_ms)
{
    if (!cloud_active) return; /* pending trigger retained */
    bool triggered = atomic_exchange(&s_pending, false);
    if (!triggered && sync_engine_is_live_unlocked()) return;
    if (!sync_retry_due(triggered, now_ms, s_last_try_ms,
                        cloud_backoff_ms(s_failures))) {
        return;
    }
    s_last_try_ms = now_ms;
    if (sync_engine_execute(upload_fn) == ESP_OK) {
        s_failures = 0;
    } else if (s_failures < 16U) {
        s_failures++;
    }
}
