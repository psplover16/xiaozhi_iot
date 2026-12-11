/* T-03-06 local_recorder 內部共享狀態（local_recorder.c / _writer.c）。 */
#ifndef LOCAL_RECORDER_PRIV_H
#define LOCAL_RECORDER_PRIV_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "local_recorder.h"
#include "local_recorder_core.h"

#define LOCAL_REC_RING_BYTES   (64U * 1024U) /* PSRAM 中繼，約 2 秒 */
#define LOCAL_REC_CHUNK_BYTES  4096U         /* SD 分塊直寫單位 */
#define LOCAL_REC_PATH_MAX     64U

typedef struct {
    SemaphoreHandle_t mutex;    /* 保護 ring 與狀態欄位（短臨界區） */
    SemaphoreHandle_t done_sem; /* finalize 完成通知 stop 等待者 */
    local_rec_ring_t  ring;
    FILE             *fp;
    char              path[LOCAL_REC_PATH_MAX];
    uint32_t          data_bytes;
    uint32_t          max_bytes;
    uint16_t          max_minutes;
    bool              initialized;
    bool              running;
    bool              stop_requested;
    local_recorder_stop_reason_t stop_reason;
    local_recorder_stop_reason_t last_reason;
    local_recorder_state_cb_t    state_cb;
} local_recorder_ctx_t;

extern local_recorder_ctx_t g_local_rec;

/* writer 任務（Core 1）啟動與安全存檔收尾，見 local_recorder_writer.c */
esp_err_t local_recorder_writer_start(void);
void      local_recorder_request_stop(local_recorder_stop_reason_t reason);

#endif /* LOCAL_RECORDER_PRIV_H */
