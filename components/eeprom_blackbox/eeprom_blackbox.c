/**
 * @file eeprom_blackbox.c
 * @brief G-03/T-02-01/T-02-02 不覆寫未同步狀態機：1024 slot 線性寫入、
 * 僅回收空白/已處理/修復 slot；達 warn_pct（預設 921 筆）警告並嘗試
 * 轉存 SD；無可寫 slot 時嘗試轉存，仍滿回 ESP_ERR_NO_MEM 持續警告。
 * 不再寫 config partition、不再每筆 persist 狀態（磨損與重疊問題）。
 */
#include "eeprom_priv.h"
#include <string.h>
#include <stdlib.h>
#include <inttypes.h>
#include "esp_heap_caps.h"
#include "esp_log.h"

static const char *TAG = "eeprom_blackbox";
eeprom_bb_ctx_t s_eeprom_ctx = {
    .warn_pct = SYS_CONFIG_DEFAULT_EEPROM_WARN_PCT,
};

bool eeprom_lock(void)
{
    if (!s_eeprom_ctx.initialized || s_eeprom_ctx.mutex == NULL) return false;
    xSemaphoreTake(s_eeprom_ctx.mutex, portMAX_DELAY);
    return true;
}
void eeprom_unlock(void) { xSemaphoreGive(s_eeprom_ctx.mutex); }

/* 進出持鎖；flush cb 解鎖派發（cb 可回呼查詢 API、做 SD IO 不阻塞
 * 其他 EEPROM 操作）。派發期間新進紀錄 seq 高於快照前綴，不會被
 * 本次 flushed watermark 誤標；重入轉存由 flush_in_progress 擋下。 */
esp_err_t eeprom_try_flush_locked(void)
{
    if (s_eeprom_ctx.flush_in_progress) return ESP_ERR_INVALID_STATE;
    if (s_eeprom_ctx.queue_count == 0U) {
        if (eeprom_legacy_migratable_locked())
            return eeprom_legacy_complete_locked();
        return ESP_OK;
    }
    if (s_eeprom_ctx.flush_cb == NULL) return ESP_ERR_INVALID_STATE;
    size_t bytes = (size_t)s_eeprom_ctx.queue_count * sizeof(sensor_record_t);
    sensor_record_t *buf = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (buf == NULL) buf = malloc(bytes);
    if (buf == NULL) return ESP_ERR_NO_MEM;
    uint16_t count = s_eeprom_ctx.queue_count;
    esp_err_t err = ESP_OK;
    for (uint16_t i = 0; i < count && err == ESP_OK; i++)
        err = eeprom_io_read_bytes(
            (uint16_t)(s_eeprom_ctx.queue[i] * EEPROM_RECORD_SIZE),
            (uint8_t *)&buf[i], sizeof(sensor_record_t));
    size_t flushed = 0U;
    if (err == ESP_OK) {
        eeprom_overflow_flush_cb cb = s_eeprom_ctx.flush_cb;
        s_eeprom_ctx.flush_in_progress = true;
        eeprom_unlock();
        err = cb(buf, count, &flushed);
        eeprom_lock();
        s_eeprom_ctx.flush_in_progress = false;
    }
    if (flushed > count) flushed = count;
    if (err == ESP_OK && flushed < count) err = ESP_FAIL; /* 宣稱成功卻未全落盤 */
    if (flushed > 0U) {
        /* G-04: 部分成功也推進 watermark 至已落盤前綴，失敗組別保留
         * 未同步；重試只送剩餘，不重複 append 已成功組別。watermark
         * 持久化失敗則保留未同步，靠 SD 檔尾去重避免重複（G-05）。 */
        /* 用快照本身定 watermark（派發期間 queue 可能已變動） */
        esp_err_t wm_err = eeprom_wm_mark_locked(
            false, sensor_record_get_epoch(&buf[flushed - 1U]),
            buf[flushed - 1U].seq_id);
        if (wm_err != ESP_OK && err == ESP_OK) err = wm_err;
        if (flushed < count)
            ESP_LOGW(TAG, "partial flush: %u/%u records on SD, rest retained",
                     (unsigned)flushed, (unsigned)count);
    }
    free(buf);
    if (err == ESP_OK && eeprom_legacy_migratable_locked())
        err = eeprom_legacy_complete_locked();
    if (err != ESP_OK)
        ESP_LOGW(TAG, "flush attempt failed (%s), unsynced retained",
                 esp_err_to_name(err));
    return err;
}

esp_err_t eeprom_bb_init(eeprom_io_write_fn custom_wr, eeprom_io_read_fn custom_rd)
{
    if (s_eeprom_ctx.mutex == NULL) {
        s_eeprom_ctx.mutex = xSemaphoreCreateMutex();
        if (s_eeprom_ctx.mutex == NULL) return ESP_ERR_NO_MEM;
    }
    xSemaphoreTake(s_eeprom_ctx.mutex, portMAX_DELAY);
    s_eeprom_ctx.wr_fn = custom_wr ? custom_wr : eeprom_io_default_write;
    s_eeprom_ctx.rd_fn = custom_rd ? custom_rd : eeprom_io_default_read;
    esp_err_t err = eeprom_wm_load_locked();
    if (err == ESP_OK) err = eeprom_scan_locked();
    if (err == ESP_OK && eeprom_legacy_migratable_locked())
        err = eeprom_legacy_complete_locked();
    s_eeprom_ctx.initialized = (err == ESP_OK);
    eeprom_warn_note_t note = {0};
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "ready: unsynced=%" PRIu16 "/%u write_idx=%" PRIu16,
                 s_eeprom_ctx.queue_count, (unsigned)EEPROM_MAX_RECORDS,
                 s_eeprom_ctx.write_idx);
        if (s_eeprom_ctx.legacy_pending || s_eeprom_ctx.unrecognized ||
            s_eeprom_ctx.warn_active)
            eeprom_warn_capture_locked(&note, false);
    }
    xSemaphoreGive(s_eeprom_ctx.mutex);
    eeprom_warn_dispatch(&note); /* 解鎖後派發 */
    return err;
}

static void register_cb_locked(void **slot, void *cb)
{
    if (s_eeprom_ctx.mutex != NULL)
        xSemaphoreTake(s_eeprom_ctx.mutex, portMAX_DELAY);
    *slot = cb;
    if (s_eeprom_ctx.mutex != NULL) xSemaphoreGive(s_eeprom_ctx.mutex);
}
void eeprom_bb_register_flush_cb(eeprom_overflow_flush_cb cb)
{
    register_cb_locked((void **)&s_eeprom_ctx.flush_cb, (void *)cb);
}
void eeprom_bb_register_warn_cb(eeprom_warn_cb cb)
{
    register_cb_locked((void **)&s_eeprom_ctx.warn_cb, (void *)cb);
}
void eeprom_bb_set_warn_pct(uint8_t warn_pct)
{
    /* T-02-02: 水位=未同步（不可回收）筆數；已處理 slot 不計。
     * 設定變更（開機套用 cfg／Web 修改）即時重評估：新門檻被現有
     * 水位跨越時立即警告並嘗試轉存，不必等下一筆或重開機；門檻
     * 提高至水位之上則解除 latch，之後再跨越會重新警告。 */
    if (warn_pct < 50U || warn_pct > 99U) return; /* 無效值保留原設定 */
    if (!eeprom_lock()) { /* init 前僅存值，scan 時依此判定 warn_active */
        s_eeprom_ctx.warn_pct = warn_pct;
        return;
    }
    s_eeprom_ctx.warn_pct = warn_pct;
    eeprom_warn_note_t note = {0};
    bool need_flush = false;
    if (s_eeprom_ctx.queue_count >= eeprom_warn_threshold()) {
        if (!s_eeprom_ctx.warn_active) {
            s_eeprom_ctx.warn_active = true;
            eeprom_warn_capture_locked(&note, false);
            need_flush = true;
        }
    } else {
        s_eeprom_ctx.warn_active = false;
    }
    if (need_flush) { /* 先解鎖派發警告，再回鎖轉存（順序同舊行為） */
        eeprom_unlock();
        eeprom_warn_dispatch(&note);
        eeprom_lock();
        (void)eeprom_try_flush_locked();
    }
    eeprom_unlock();
}
void eeprom_bb_set_watermark_store(eeprom_wm_load_fn l, eeprom_wm_save_fn s)
{
    s_eeprom_ctx.wm_load = l;
    s_eeprom_ctx.wm_save = s;
}
esp_err_t eeprom_bb_load_config(sys_config_t *o) { (void)o; return ESP_ERR_NOT_SUPPORTED; }
esp_err_t eeprom_bb_save_config(const sys_config_t *c) { (void)c; return ESP_ERR_NOT_SUPPORTED; }

static int find_writable_locked(void)
{
    for (uint16_t n = 0; n < EEPROM_MAX_RECORDS; n++) {
        uint16_t idx = (uint16_t)((s_eeprom_ctx.write_idx + n) % EEPROM_MAX_RECORDS);
        if (eeprom_slot_writable(idx)) return idx;
    }
    return -1;
}

esp_err_t eeprom_bb_push_record(const sensor_record_t *rec, uint8_t *out_alert_flags)
{
    if (rec == NULL) return ESP_ERR_INVALID_ARG;
    if (!eeprom_lock()) return ESP_ERR_INVALID_STATE;
    if (out_alert_flags != NULL) *out_alert_flags = STORAGE_ALERT_NONE;
    int idx = find_writable_locked();
    if (idx < 0) { /* 寫滿：嘗試轉存後再找，仍滿停止接受、不覆寫 */
        (void)eeprom_try_flush_locked();
        idx = find_writable_locked();
    }
    if (idx < 0) {
        if (out_alert_flags != NULL)
            *out_alert_flags |= STORAGE_ALERT_EEPROM_WARN | STORAGE_ALERT_EEPROM_FULL;
        eeprom_warn_note_t note = {0};
        eeprom_warn_capture_locked(&note, true);
        eeprom_unlock();
        eeprom_warn_dispatch(&note);
        return ESP_ERR_NO_MEM;
    }
    sensor_record_t copy = *rec;
    sensor_record_finalize_crc32(&copy);
    /* addr=idx*32，32 整除頁大小 64：單頁寫入永不跨頁回捲（T-02-01） */
    esp_err_t err = eeprom_io_write_paged((uint16_t)(idx * EEPROM_RECORD_SIZE),
                                          (const uint8_t *)&copy, sizeof(copy));
    if (err == ESP_OK) { /* read-back verify：半截寫入立即標修復 */
        sensor_record_t back;
        err = eeprom_io_read_bytes((uint16_t)(idx * EEPROM_RECORD_SIZE),
                                   (uint8_t *)&back, sizeof(back));
        if (err == ESP_OK && !sensor_record_crc32_valid(&back))
            err = ESP_ERR_INVALID_CRC;
    }
    if (err != ESP_OK) {
        /* T-02-04: 半截寫入（含回收已處理 slot）一律標 REPAIR 待
         * 下一筆覆寫修復；原已處理紀錄可能已被破壞，valid_count
         * 同步扣除，避免 status 把損壞 slot 當有效紀錄。 */
        if (s_eeprom_ctx.slot_state[idx] == SLOT_PROCESSED &&
            s_eeprom_ctx.valid_count > 0U)
            s_eeprom_ctx.valid_count--;
        s_eeprom_ctx.slot_state[idx] = SLOT_REPAIR;
        s_eeprom_ctx.write_idx = (uint16_t)idx;
        eeprom_unlock();
        return err;
    }
    bool was_processed = s_eeprom_ctx.slot_state[idx] == SLOT_PROCESSED;
    s_eeprom_ctx.slot_state[idx] = SLOT_UNPROCESSED;
    s_eeprom_ctx.slot_seq[idx] = copy.seq_id;
    s_eeprom_ctx.slot_epoch[idx] = sensor_record_get_epoch(&copy);
    if (!was_processed) s_eeprom_ctx.valid_count++;
    eeprom_queue_insert_locked((uint16_t)idx);
    if (!s_eeprom_ctx.has_max ||
        seq_compare(s_eeprom_ctx.slot_epoch[idx], copy.seq_id,
                    s_eeprom_ctx.max_epoch, s_eeprom_ctx.max_seq) > 0) {
        s_eeprom_ctx.has_max = true;
        s_eeprom_ctx.max_epoch = s_eeprom_ctx.slot_epoch[idx];
        s_eeprom_ctx.max_seq = copy.seq_id;
        s_eeprom_ctx.max_slot = (uint16_t)idx;
    }
    s_eeprom_ctx.write_idx = (uint16_t)((idx + 1) % EEPROM_MAX_RECORDS);
    eeprom_warn_note_t note = {0};
    bool need_flush = false;
    if (s_eeprom_ctx.queue_count >= eeprom_warn_threshold()) {
        if (out_alert_flags != NULL) *out_alert_flags |= STORAGE_ALERT_EEPROM_WARN;
        if (!s_eeprom_ctx.warn_active) { /* 跨門檻：警告並嘗試轉存 */
            s_eeprom_ctx.warn_active = true;
            eeprom_warn_capture_locked(&note, false);
            need_flush = true;
        }
    }
    if (s_eeprom_ctx.legacy_pending && out_alert_flags != NULL)
        *out_alert_flags |= STORAGE_ALERT_EEPROM_LEGACY;
    if (need_flush) { /* 解鎖派發警告後回鎖轉存，避免 cb 持鎖重入 */
        eeprom_unlock();
        eeprom_warn_dispatch(&note);
        eeprom_lock();
        (void)eeprom_try_flush_locked();
    }
    eeprom_unlock();
    return ESP_OK;
}

uint16_t eeprom_bb_get_unsynced_count(void)
{
    if (!eeprom_lock()) return 0U;
    uint16_t n = s_eeprom_ctx.queue_count;
    eeprom_unlock();
    return n;
}
uint16_t eeprom_bb_get_record_count(void) { return eeprom_bb_get_unsynced_count(); }

bool eeprom_bb_is_warn_threshold_reached(void)
{
    return eeprom_bb_get_unsynced_count() >= eeprom_warn_threshold();
}

void eeprom_bb_get_status(eeprom_bb_status_t *out)
{
    if (out == NULL) return;
    memset(out, 0, sizeof(*out));
    if (!eeprom_lock()) return;
    out->unsynced_count = s_eeprom_ctx.queue_count;
    out->valid_count = s_eeprom_ctx.valid_count;
    out->corrupt_count = s_eeprom_ctx.corrupt_count;
    out->write_idx = s_eeprom_ctx.write_idx;
    out->warn_threshold = eeprom_warn_threshold();
    out->full = find_writable_locked() < 0;
    out->legacy_pending = s_eeprom_ctx.legacy_pending;
    out->unrecognized = s_eeprom_ctx.unrecognized;
    out->has_max_seq = s_eeprom_ctx.has_max;
    out->max_epoch = s_eeprom_ctx.max_epoch;
    out->max_seq = s_eeprom_ctx.max_seq;
    out->watermark = s_eeprom_ctx.wm;
    eeprom_unlock();
}

esp_err_t eeprom_find_write_head(uint16_t *out_write_idx, uint16_t *out_total_count)
{
    if (out_write_idx == NULL || out_total_count == NULL) return ESP_ERR_INVALID_ARG;
    if (!eeprom_lock()) return ESP_ERR_INVALID_STATE;
    *out_write_idx = s_eeprom_ctx.write_idx;
    /* T-02-03: total = 歷史有效筆數（valid），非未同步筆數；
     * 未同步數另由 eeprom_bb_get_unsynced_count() 取得。寫滿時
     * write_idx 為下一候選 slot（可能不可寫，見 status.full）。 */
    *out_total_count = s_eeprom_ctx.valid_count;
    eeprom_unlock();
    return ESP_OK;
}

