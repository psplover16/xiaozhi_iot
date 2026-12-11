#pragma once
/* G-11: private seam between sr_engine.c (state owner) and
 * sr_engine_tasks.c (Core 1 feed/detect tasks). Not a public API. */
#include <stdbool.h>
#include "sr_engine.h"
#include "freertos/ringbuf.h"
#include "esp_afe_sr_iface.h"
#include "esp_mn_iface.h"

#define SR_CMD_LISTEN_TIMEOUT_MS 6000U
#define SR_PCM_RINGBUF_BYTES     (32U * 1024U)
#define SR_FEED_TASK_STACK       (6U * 1024U)
#define SR_DETECT_TASK_STACK     (8U * 1024U)
#define SR_FEED_TASK_PRIO        6
#define SR_DETECT_TASK_PRIO      6
#define SR_CORE_ID               1 /* audio/SR pinned to Core 1 */
#define MAX_DYNAMIC_CMDS         64

const esp_afe_sr_iface_t *sr_priv_afe(void);
esp_afe_sr_data_t *sr_priv_afe_data(void);
const esp_mn_iface_t *sr_priv_mn(void);
model_iface_data_t *sr_priv_mn_data(void);
RingbufHandle_t sr_priv_pcm_rb(void);
sr_listen_state_t sr_priv_state(void);
void sr_priv_set_state(sr_listen_state_t next);
void sr_priv_emit_cmd(voice_cmd_id_t cmd);
voice_cmd_id_t sr_priv_mapped_cmd(int mn_cmd_id);
void sr_priv_mark_cmd_start(void);
void sr_priv_return_to_wake_listen(void);
esp_err_t sr_tasks_start(void);
