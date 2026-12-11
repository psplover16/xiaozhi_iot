#pragma once

/* T-03-06：本地獨立錄音（DMA 分塊直寫 SD 卡 WAV）。
 * 固定 WAV 16kHz mono 16-bit、固定路徑 /sdcard/rec/YYYYMMDD_HHMMSS.wav
 * （同秒重名以 _2/_3 序號避碰撞，永不覆寫既有錄音、不開放路徑設定）。
 * 單次上限依 sys_config.record_max_minutes（經 set_max_minutes 注入，
 * 預設 10 分鐘）；達上限或 SD 空間不足自動停止並安全存檔（回寫真實
 * WAV header 長度、fsync 後關檔），永不刪除錄音檔。 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LOCAL_RECORDER_DIR "/sdcard/rec"

typedef enum {
    LOCAL_REC_STOP_NONE = 0,
    LOCAL_REC_STOP_MANUAL,       /* 離線指令「停止錄音」 */
    LOCAL_REC_STOP_MAX_DURATION, /* 達 record_max_minutes */
    LOCAL_REC_STOP_SD_FULL,      /* SD 空間不足（預檢/寫入 ENOSPC） */
    LOCAL_REC_STOP_WRITE_ERROR,  /* 其他寫入錯誤（已寫部分安全存檔） */
    LOCAL_REC_STOP_OVERFLOW      /* PSRAM 中繼環溢位（SD 寫入跟不上） */
} local_recorder_stop_reason_t;

/* 狀態變化回呼（供 Phase 4 OLED 閃爍 REC 串接）；呼叫端須非阻塞。 */
typedef void (*local_recorder_state_cb_t)(bool recording,
                                          local_recorder_stop_reason_t reason);

esp_err_t local_recorder_start(void);
esp_err_t local_recorder_stop(void);
bool      local_recorder_is_running(void);

/* 注入設定上限（clamp 1..120 分鐘，於下次 start 生效）。 */
void local_recorder_set_max_minutes(uint16_t minutes);
void local_recorder_register_state_cb(local_recorder_state_cb_t cb);
local_recorder_stop_reason_t local_recorder_last_stop_reason(void);
uint32_t  local_recorder_data_bytes(void);
/* 複製目前/最近一次錄音檔路徑；無紀錄回 ESP_ERR_NOT_FOUND。 */
esp_err_t local_recorder_get_path(char *out, size_t out_size);

#ifdef __cplusplus
}
#endif
