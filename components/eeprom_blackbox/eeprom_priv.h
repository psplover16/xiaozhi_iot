#pragma once
#include "eeprom_blackbox.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

/* slot 狀態機（G-03）：只有 BLANK / PROCESSED / REPAIR 可寫。 */
typedef enum {
    SLOT_BLANK = 0,     /* 全 0xFF */
    SLOT_UNPROCESSED,   /* CRC 有效、未 ACK 且未 SD 落盤：禁止覆寫 */
    SLOT_PROCESSED,     /* CRC 有效、watermark 已處理：可回收 */
    SLOT_CORRUPT,       /* 非空白 CRC 失敗：跳過、保留、禁止覆寫 */
    SLOT_REPAIR,        /* 寫入端點半截損壞（T-02-04）：可覆寫修復 */
    SLOT_BLOCKED        /* 舊佈局 header 區（slot 0..31）：遷移前禁止寫 */
} eeprom_slot_state_t;

typedef struct {
    bool initialized;
    eeprom_io_write_fn wr_fn;
    eeprom_io_read_fn rd_fn;
    eeprom_overflow_flush_cb flush_cb;
    eeprom_warn_cb warn_cb;
    eeprom_wm_load_fn wm_load;
    eeprom_wm_save_fn wm_save;
    SemaphoreHandle_t mutex;
    uint8_t warn_pct;
    synced_watermark_t wm;
    uint8_t slot_state[EEPROM_MAX_RECORDS];
    uint16_t slot_seq[EEPROM_MAX_RECORDS];
    uint32_t slot_epoch[EEPROM_MAX_RECORDS];
    uint16_t queue[EEPROM_MAX_RECORDS]; /* 未同步 slot，依 (epoch,seq) 舊到新 */
    uint16_t queue_count;
    uint16_t valid_count;
    uint16_t corrupt_count;
    uint16_t write_idx;
    bool legacy_pending;
    bool unrecognized;
    bool warn_active; /* 已達門檻且已警告/嘗試轉存，跌回門檻下才重置 */
    bool flush_in_progress; /* flush cb 解鎖派發期間防重入轉存 */
    bool has_max;
    uint32_t max_epoch;
    uint16_t max_seq;
    uint16_t max_slot;
} eeprom_bb_ctx_t;

extern eeprom_bb_ctx_t s_eeprom_ctx;

esp_err_t eeprom_io_default_write(uint16_t a, const uint8_t *d, size_t l);
esp_err_t eeprom_io_default_read(uint16_t a, uint8_t *d, size_t l);
esp_err_t eeprom_io_write_paged(uint16_t addr, const uint8_t *data, size_t len);
esp_err_t eeprom_io_read_bytes(uint16_t addr, uint8_t *data, size_t len);

/* eeprom_search.c：開機掃描（write head/未同步/max seq/舊佈局判定） */
bool eeprom_lock(void);
void eeprom_unlock(void);
/* 警告通知：持鎖時只捕捉快照，解鎖後才派發 cb（cb 可回呼查詢 API，
 * 不再持鎖重入死鎖）。flush cb 同理在 eeprom_try_flush_locked 內
 * 解鎖派發；該函式進出皆持鎖，僅 cb 執行期間不持鎖。 */
typedef struct {
    eeprom_warn_cb cb;
    uint16_t unsynced;
    bool full, legacy, pending;
} eeprom_warn_note_t;
void eeprom_warn_capture_locked(eeprom_warn_note_t *note, bool full);
void eeprom_warn_dispatch(const eeprom_warn_note_t *note);
esp_err_t eeprom_try_flush_locked(void);
esp_err_t eeprom_scan_locked(void);
bool eeprom_slot_writable(uint16_t idx);
uint16_t eeprom_warn_threshold(void);
void eeprom_reclassify_queue_locked(void); /* watermark 推進後回收 queue 前端 */
void eeprom_queue_insert_locked(uint16_t idx);
bool eeprom_legacy_migratable_locked(void); /* 無未同步/損壞資料可完成遷移 */
esp_err_t eeprom_legacy_complete_locked(void); /* 抹 header 區並解除 pending */

/* eeprom_state.c：watermark NVS 載入/持久化（不再每筆 persist 至 EEPROM） */
esp_err_t eeprom_wm_load_locked(void);
esp_err_t eeprom_wm_save_locked(const synced_watermark_t *wm);
esp_err_t eeprom_wm_mark_locked(bool synced, uint32_t epoch, uint16_t seq);
