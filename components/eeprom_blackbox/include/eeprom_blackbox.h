#pragma once
/* G-03/T-02-01~04: EEPROM 整顆 32KB=1024 筆x32B、slot i 位址 i*32。
 * 不覆寫未同步：只有空白、watermark 已處理（ACK/SD 落盤）、或寫入端點
 * 損壞修復位置可寫；寫滿回 ESP_ERR_NO_MEM 並警告，禁止環形覆寫。
 * 舊佈局（config@0x0 + data@0x400）僅辨識保留/轉存，未轉存前不清除、
 * 不把 header bytes 當 record；不可辨識資料同樣保留並警告。 */
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"
#include "system_types.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef esp_err_t (*eeprom_io_write_fn)(uint16_t mem_addr, const uint8_t *data, size_t len);
typedef esp_err_t (*eeprom_io_read_fn)(uint16_t mem_addr, uint8_t *data, size_t len);
/* 轉存 callback（G-04 交易）：records 為未同步紀錄（舊到新）。
 * *out_flushed 回報已 SD 落盤+read-back 驗證成功的前綴筆數（可為部分
 * 成功）：模組據此推進 last_flushed watermark 只回收該前綴，其餘保留
 * 未同步待重試；全部成功才回 ESP_OK。callback 解鎖派發，可回呼
 * eeprom_bb_* 查詢 API；但不得重入 try_flush/push（轉存進行中
 * try_flush 回 ESP_ERR_INVALID_STATE）。 */
typedef esp_err_t (*eeprom_overflow_flush_cb)(const sensor_record_t *records,
                                              size_t count,
                                              size_t *out_flushed);
/* 警告 callback：達 warn_pct、寫滿、舊佈局待遷移時解鎖派發，可回呼查詢 API。 */
typedef void (*eeprom_warn_cb)(uint16_t unsynced, bool full, bool legacy_pending);
/* watermark 儲存注入（測試用；未注入時用 NVS "seq_wm"）。load 回
 * ESP_ERR_NOT_FOUND 表示遺失，模組保守視為全部未同步。 */
typedef esp_err_t (*eeprom_wm_load_fn)(synced_watermark_t *out);
typedef esp_err_t (*eeprom_wm_save_fn)(const synced_watermark_t *wm);

typedef struct {
    uint16_t unsynced_count;
    uint16_t valid_count;
    uint16_t corrupt_count;    /* 非空白 CRC 失敗（跳過、不上傳、不靜默刪） */
    uint16_t write_idx;        /* 下一個候選寫入 slot（0..1023） */
    uint16_t warn_threshold;   /* 1024*warn_pct/100，預設 921 */
    bool     full;             /* 無可寫 slot */
    bool     legacy_pending;   /* 舊佈局已辨識、尚未完成轉存遷移 */
    bool     unrecognized;     /* 不可辨識非空白資料存在（保留+警告） */
    bool     has_max_seq;
    uint32_t max_epoch;
    uint16_t max_seq;          /* 開機 seq 接續依據 */
    synced_watermark_t watermark;
} eeprom_bb_status_t;

esp_err_t eeprom_bb_init(eeprom_io_write_fn custom_wr, eeprom_io_read_fn custom_rd);
void      eeprom_bb_register_flush_cb(eeprom_overflow_flush_cb cb);
void      eeprom_bb_register_warn_cb(eeprom_warn_cb cb);
void      eeprom_bb_set_warn_pct(uint8_t warn_pct);
void      eeprom_bb_set_watermark_store(eeprom_wm_load_fn load_fn, eeprom_wm_save_fn save_fn);
/* G-01 退場：設定單一真相為 NVS sys_config_t。 */
esp_err_t eeprom_bb_load_config(sys_config_t *out_cfg);
esp_err_t eeprom_bb_save_config(const sys_config_t *cfg);

esp_err_t eeprom_bb_push_record(const sensor_record_t *rec, uint8_t *out_alert_flags);
uint16_t  eeprom_bb_get_record_count(void); /* 相容舊名 = 未同步筆數 */
uint16_t  eeprom_bb_get_count(void);        /* T-02-01 簽章 = 未同步筆數 */
/* T-02-01 簽章：重新掃描推導寫入指針；不抹除、不歸零覆寫未同步資料。 */
void      eeprom_bb_reset_pointer(void);
uint16_t  eeprom_bb_get_unsynced_count(void);
bool      eeprom_bb_is_warn_threshold_reached(void);
void      eeprom_bb_get_status(eeprom_bb_status_t *out);
/* T-02-03: 開機掃描結果（init/reset_pointer 時搜尋）；total=有效筆數。 */
esp_err_t eeprom_find_write_head(uint16_t *out_write_idx, uint16_t *out_total_count);
/* 讀未同步紀錄（舊到新），start_idx 為未同步序號；損壞/已處理不回傳。 */
esp_err_t eeprom_bb_read_records(uint16_t start_idx, sensor_record_t *out_buf, uint16_t count);
/* 主動嘗試轉存全部未同步至 SD（flush callback）；成功才更新 watermark。 */
esp_err_t eeprom_bb_try_flush(void);
/* 只在雲端 ACK 成功後 / 只在 SD 落盤驗證成功後呼叫（try_flush 內部已
 * 呼叫後者）。單調推進、NVS 持久化失敗則不生效（保守未同步）。 */
esp_err_t eeprom_bb_mark_synced(uint32_t epoch, uint16_t seq);
esp_err_t eeprom_bb_mark_flushed(uint32_t epoch, uint16_t seq);
void      eeprom_bb_get_watermark(synced_watermark_t *out);
/* 僅當無未同步資料時抹除整顆；有未同步回 ESP_ERR_INVALID_STATE。 */
esp_err_t eeprom_bb_clear_partition_b(void);
#ifdef __cplusplus
}
#endif
