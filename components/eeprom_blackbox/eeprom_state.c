/**
 * @file eeprom_state.c
 * @brief G-03 synced watermark（NVS "seq_wm"）。取代舊 config partition
 * 與每筆 persist：EEPROM 不再存狀態，watermark 只在 SD 落盤驗證或
 * 雲端 ACK 後由 mark API 更新。遺失/損壞（缺 key、CRC 不符）時
 * valid=false，全部紀錄保守視為未同步、允許重傳去重，不刪資料。
 * NVS 寫入失敗時 RAM watermark 不推進，slot 不回收。
 */
#include "eeprom_priv.h"
#include <string.h>
#include "board_config.h"
#include "esp_log.h"
#include "nvs.h"

static const char *TAG = "eeprom_wm";
#define WM_NAMESPACE "seq_wm"

static uint32_t wm_crc(const synced_watermark_t *wm)
{
    uint32_t fields[5] = {wm->synced_epoch, wm->flushed_epoch,
                          wm->last_synced_seq, wm->last_flushed_seq,
                          (wm->synced_valid ? 1U : 0U) | (wm->flushed_valid ? 2U : 0U)};
    return board_calc_crc32((const uint8_t *)fields, sizeof(fields));
}

static void wm_normalize(synced_watermark_t *wm)
{
    wm->valid = wm->synced_valid || wm->flushed_valid;
    wm->seq_epoch = wm->synced_epoch > wm->flushed_epoch ? wm->synced_epoch
                                                         : wm->flushed_epoch;
}

esp_err_t eeprom_wm_load_locked(void)
{
    synced_watermark_t *wm = &s_eeprom_ctx.wm;
    memset(wm, 0, sizeof(*wm));
    if (s_eeprom_ctx.wm_load != NULL) {
        esp_err_t err = s_eeprom_ctx.wm_load(wm);
        if (err != ESP_OK) {
            memset(wm, 0, sizeof(*wm));
            ESP_LOGW(TAG, "watermark unavailable (%s): all records unsynced",
                     esp_err_to_name(err));
            return ESP_OK; /* 保守未同步，不阻擋開機 */
        }
        wm_normalize(wm);
        return ESP_OK;
    }
    nvs_handle_t nvs;
    if (nvs_open(WM_NAMESPACE, NVS_READONLY, &nvs) != ESP_OK) {
        ESP_LOGW(TAG, "watermark namespace absent: all records unsynced");
        return ESP_OK;
    }
    uint32_t epoch = 0, se = 0, fe = 0, crc = 0;
    uint16_t synced = 0, flushed = 0;
    bool have_old = nvs_get_u32(nvs, "epoch", &epoch) == ESP_OK &&
                    nvs_get_u16(nvs, "synced", &synced) == ESP_OK &&
                    nvs_get_u16(nvs, "flushed", &flushed) == ESP_OK;
    uint8_t flags = 3U;
    bool have_new = nvs_get_u32(nvs, "synced_epoch", &se) == ESP_OK &&
                    nvs_get_u32(nvs, "flushed_epoch", &fe) == ESP_OK &&
                    nvs_get_u8(nvs, "flags", &flags) == ESP_OK &&
                    nvs_get_u32(nvs, "crc", &crc) == ESP_OK;
    nvs_close(nvs);
    if (!have_old) {
        ESP_LOGW(TAG, "watermark incomplete: all records unsynced");
        return ESP_OK;
    }
    wm->synced_epoch = have_new ? se : epoch;  /* 舊格式兩欄位同 epoch */
    wm->flushed_epoch = have_new ? fe : epoch;
    wm->last_synced_seq = synced;
    wm->last_flushed_seq = flushed;
    wm->synced_valid = have_new ? (flags & 1U) != 0U : true;
    wm->flushed_valid = have_new ? (flags & 2U) != 0U : true;
    if (have_new && crc != wm_crc(wm)) {
        memset(wm, 0, sizeof(*wm));
        ESP_LOGW(TAG, "watermark CRC mismatch: all records unsynced");
        return ESP_OK;
    }
    wm_normalize(wm);
    return ESP_OK;
}

esp_err_t eeprom_wm_save_locked(const synced_watermark_t *wm)
{
    if (s_eeprom_ctx.wm_save != NULL)
        return s_eeprom_ctx.wm_save(wm);
    nvs_handle_t nvs;
    esp_err_t err = nvs_open(WM_NAMESPACE, NVS_READWRITE, &nvs);
    if (err != ESP_OK) return err;
    err = nvs_set_u32(nvs, "epoch", wm->seq_epoch);
    if (err == ESP_OK) err = nvs_set_u16(nvs, "synced", wm->last_synced_seq);
    if (err == ESP_OK) err = nvs_set_u16(nvs, "flushed", wm->last_flushed_seq);
    if (err == ESP_OK) err = nvs_set_u32(nvs, "synced_epoch", wm->synced_epoch);
    if (err == ESP_OK) err = nvs_set_u32(nvs, "flushed_epoch", wm->flushed_epoch);
    if (err == ESP_OK)
        err = nvs_set_u8(nvs, "flags",
                         (uint8_t)((wm->synced_valid ? 1U : 0U) |
                                   (wm->flushed_valid ? 2U : 0U)));
    if (err == ESP_OK) err = nvs_set_u32(nvs, "crc", wm_crc(wm));
    if (err == ESP_OK) err = nvs_commit(nvs);
    nvs_close(nvs);
    return err;
}

esp_err_t eeprom_wm_mark_locked(bool synced, uint32_t epoch, uint16_t seq)
{
    synced_watermark_t next = s_eeprom_ctx.wm;
    uint32_t *field_epoch = synced ? &next.synced_epoch : &next.flushed_epoch;
    uint16_t *field_seq = synced ? &next.last_synced_seq : &next.last_flushed_seq;
    bool *field_valid = synced ? &next.synced_valid : &next.flushed_valid;
    if (*field_valid && seq_compare(epoch, seq, *field_epoch, *field_seq) <= 0)
        return ESP_OK; /* 單調：不倒退 */
    *field_epoch = epoch;
    *field_seq = seq;
    *field_valid = true;
    wm_normalize(&next);
    esp_err_t err = eeprom_wm_save_locked(&next); /* 先持久化，失敗不生效 */
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "watermark save failed (%s): records stay unsynced",
                 esp_err_to_name(err));
        return err;
    }
    s_eeprom_ctx.wm = next;
    eeprom_reclassify_queue_locked();
    return ESP_OK;
}

/* ---- T-02-01 API（自 eeprom_blackbox.c 拆出，單檔 <=300 行） ---- */
esp_err_t eeprom_bb_read_records(uint16_t start_idx, sensor_record_t *out_buf, uint16_t count)
{
    if (out_buf == NULL) return ESP_ERR_INVALID_ARG;
    if (!eeprom_lock()) return ESP_ERR_INVALID_STATE;
    esp_err_t err = ESP_OK;
    if ((uint32_t)start_idx + count > s_eeprom_ctx.queue_count) {
        err = ESP_ERR_INVALID_ARG;
    }
    for (uint16_t i = 0; err == ESP_OK && i < count; i++)
        err = eeprom_io_read_bytes(
            (uint16_t)(s_eeprom_ctx.queue[start_idx + i] * EEPROM_RECORD_SIZE),
            (uint8_t *)&out_buf[i], sizeof(sensor_record_t));
    eeprom_unlock();
    return err;
}

esp_err_t eeprom_bb_try_flush(void)
{
    if (!eeprom_lock()) return ESP_ERR_INVALID_STATE;
    esp_err_t err = eeprom_try_flush_locked();
    eeprom_unlock();
    return err;
}

static esp_err_t mark(bool synced, uint32_t epoch, uint16_t seq)
{
    if (!eeprom_lock()) return ESP_ERR_INVALID_STATE;
    esp_err_t err = eeprom_wm_mark_locked(synced, epoch, seq);
    if (err == ESP_OK && eeprom_legacy_migratable_locked())
        err = eeprom_legacy_complete_locked();
    eeprom_unlock();
    return err;
}
esp_err_t eeprom_bb_mark_synced(uint32_t e, uint16_t s) { return mark(true, e, s); }
esp_err_t eeprom_bb_mark_flushed(uint32_t e, uint16_t s) { return mark(false, e, s); }

void eeprom_bb_get_watermark(synced_watermark_t *out)
{
    if (out == NULL) return;
    memset(out, 0, sizeof(*out));
    if (eeprom_lock()) { *out = s_eeprom_ctx.wm; eeprom_unlock(); }
}

esp_err_t eeprom_bb_clear_partition_b(void)
{
    if (!eeprom_lock()) return ESP_ERR_INVALID_STATE;
    if (s_eeprom_ctx.queue_count > 0U || s_eeprom_ctx.corrupt_count > 0U ||
        s_eeprom_ctx.legacy_pending) {
        eeprom_unlock();
        return ESP_ERR_INVALID_STATE; /* 禁止刪除未同步/未辨識資料 */
    }
    uint8_t erase[EEPROM_PAGE_SIZE];
    memset(erase, 0xFF, sizeof(erase));
    esp_err_t err = ESP_OK;
    for (uint32_t a = 0; err == ESP_OK && a < EEPROM_TOTAL_BYTES; a += EEPROM_PAGE_SIZE)
        err = eeprom_io_write_paged((uint16_t)a, erase, EEPROM_PAGE_SIZE);
    if (err == ESP_OK) err = eeprom_scan_locked();
    eeprom_unlock();
    return err;
}

uint16_t eeprom_bb_get_count(void) { return eeprom_bb_get_unsynced_count(); }

void eeprom_bb_reset_pointer(void)
{
    /* T-02-01 相容簽章的安全語意：不抹除、不歸零覆寫，重新掃描媒體
     * 推導 write head/未同步佇列（G-03 不覆寫狀態機）。掃描失敗保留
     * 原狀態並警告。 */
    if (!eeprom_lock()) return;
    esp_err_t err = eeprom_scan_locked();
    if (err != ESP_OK)
        ESP_LOGW(TAG, "reset_pointer rescan failed (%s), state retained",
                 esp_err_to_name(err));
    eeprom_unlock();
}

/* ---- 警告通知解鎖派發（審查修復：cb 內回呼 get_unsynced_count
 * 不再因持非遞迴 mutex 重入死鎖） ---- */
void eeprom_warn_capture_locked(eeprom_warn_note_t *note, bool full)
{
    note->cb = s_eeprom_ctx.warn_cb;
    note->unsynced = s_eeprom_ctx.queue_count;
    note->full = full;
    note->legacy = s_eeprom_ctx.legacy_pending;
    note->pending = note->cb != NULL;
    ESP_LOGW(TAG, "EEPROM unsynced=%u/%u full=%d legacy=%d",
             note->unsynced, (unsigned)EEPROM_MAX_RECORDS,
             (int)full, (int)note->legacy);
}

void eeprom_warn_dispatch(const eeprom_warn_note_t *note)
{
    if (note != NULL && note->pending && note->cb != NULL)
        note->cb(note->unsynced, note->full, note->legacy);
}
