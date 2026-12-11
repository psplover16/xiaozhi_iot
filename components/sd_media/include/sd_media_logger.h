#pragma once
/* G-05 SD log 單一目錄/格式（writer 與 sync reader 共同契約）：
 * - 目錄固定 /sdcard/logs/，檔名 YYYYMMDD.bin（日期為 UTC+8 歸檔日）。
 * - 內容為純 raw sensor_record_t 陣列：每筆 32 bytes 直接 append，
 *   不加 batch header；每筆以自身 CRC32 自我驗證。未來改格式須換
 *   目錄或副檔名，不得在同格式內混入 header。
 * - 檔案大小應為 32 倍數；尾端不足 32 bytes 為斷電殘留：reader 忽略
 *   並警告，writer append 前截除殘尾（完整紀錄仍在 EEPROM 未同步，
 *   會重新 append，不遺失）。
 * - 舊 batch-header 檔（magic 0xA55A 鏈完整驗證通過）與不可辨識檔
 *   一律隔離改名（.legacy/.bad，同日序號避碰撞），不當有效紀錄
 *   上傳、永不靜默刪除。舊 /sdcard/sensor_offline raw 檔於掛載時
 *   合併進 logs（fsync+驗證後才刪來源）。
 * - 同步完成處置：DELETE 刪檔；KEEP 改名 YYYYMMDD.synced，同日
 *   依序 _2.synced、_3.synced…不覆寫。空間低於門檻只刪最舊
 *   .synced，永不自動刪未同步 .bin 或錄音檔。
 * 所有函式內部自行取 SD 鎖，呼叫端不得持 board SD mutex 呼叫。 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "system_types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SD_LOG_DIR        "/sdcard/logs"
#define SD_LOG_LEGACY_DIR "/sdcard/sensor_offline"

/* Append raw records 至當日檔（目錄不存在自動建立、append 二進位）：
 * fsync + read-back 逐筆比對驗證後才回 ESP_OK。重試冪等：若檔尾已是
 * incoming 前綴（上次落盤後 watermark 未更新/中途斷電），只 append
 * 缺漏後綴，不重複。任一筆 CRC 無效、日期不合法回
 * ESP_ERR_INVALID_ARG 且不寫入。T-02-05 邊界：未插卡或卡滿/空間
 * 不足回 ESP_ERR_NOT_FOUND（呼叫端保留 EEPROM 資料並警告，禁止
 * 清空 EEPROM）；空間查詢本身失敗不誤判卡滿，交實際寫入判定。 */
esp_err_t sd_media_append_records(uint32_t date_yyyymmdd,
                                  const sensor_record_t *records, size_t count);
/* 相容舊名（G-04 前呼叫端）；新程式用 sd_media_append_records。 */
esp_err_t sd_media_append_offline_records(uint32_t date_yyyymmdd,
                                          const sensor_record_t *records,
                                          size_t count);
/* T-02-06 同步完成雙模處置：DELETE 刪檔、KEEP 改名 .synced（同日
 * _2/_3…序號不覆寫）；非法 action 回 ESP_ERR_INVALID_ARG 且不處置。
 * expected_size 為 reader 已 ACK 的檔案大小：鎖內核對大小未變才處置，
 * 避免把處置前新 append 的未同步紀錄一併改名/刪除；大小已變回
 * ESP_ERR_INVALID_STATE，reader 應繼續 peek 新資料。 */
esp_err_t sd_media_handle_sync_complete(uint32_t date_yyyymmdd,
                                        sd_sync_action_t action,
                                        uint32_t expected_size);
/* 隔離不可辨識/損壞檔（改名 .bad 序號，不刪除）；expected_size 同上核對。 */
esp_err_t sd_media_logger_quarantine(uint32_t date_yyyymmdd,
                                     uint32_t expected_size);
/* T-02-06 空間守護：free < min_free_mb（byte 精確比較）時逐一刪最舊
 * .synced（日期、序號皆小優先）直到達門檻或無可刪；不設刪除數量
 * 上限。達門檻回 ESP_OK；刪盡仍不足回 ESP_ERR_NO_MEM；空間查詢
 * 失敗回該錯誤且不刪任何檔（未同步 .bin/錄音永不自動刪除）。 */
esp_err_t sd_media_purge_old_archives(uint32_t min_free_mb);

/* 純函式（sd_log_format.c，host 可測）：檔名/日期判定與尾端去重。 */
bool   sd_log_date_valid(uint32_t date_yyyymmdd);
/* Unix 秒 -> UTC+8 歸檔日期 YYYYMMDD（不依賴 TZ 環境；ts=0 -> 19700101）。 */
uint32_t sd_log_date_utc8_from_unix(uint32_t unix_ts);
bool   sd_log_name_parse_bin(const char *name, uint32_t *out_date);
bool   sd_log_name_parse_synced(const char *name, uint32_t *out_date,
                                uint32_t *out_suffix); /* .synced=1, _n=n */
/* tail 為檔案最後 tail_count 筆；回傳 incoming 前綴已存在於檔尾的筆數
 * （最長 k：tail 後 k 筆與 incoming 前 k 筆逐 byte 相同）。 */
size_t sd_log_tail_dedup_count(const sensor_record_t *tail, size_t tail_count,
                               const sensor_record_t *incoming, size_t count);

#ifdef __cplusplus
}
#endif
