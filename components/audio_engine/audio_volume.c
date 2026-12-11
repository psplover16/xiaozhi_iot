/* 軟體音量、軟削波與持久化防抖（T-03-02，自 audio_tx_ctrl.c 依 G-11 拆出）。
 * 音量單一真相為 sys_config_t.system_volume（預設 70，見 system_types.h）；
 * 本模組不另建 NVS 分區，調整即時生效，1 秒防抖後經 main 註冊的
 * persist hook 寫回 sys_config（net_manager_set_system_volume）。 */
#include "audio_engine.h"
#include "audio_volume_core.h"

#include <stdatomic.h>
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "audio_volume";
#define AUDIO_VOLUME_DEBOUNCE_US (1000LL * 1000LL)

static _Atomic uint8_t s_volume_pct = SYS_CONFIG_DEFAULT_VOLUME;
static _Atomic bool s_muted = false;
static audio_volume_persist_cb_t s_persist_cb = NULL;
static esp_timer_handle_t s_debounce_timer = NULL;

static void debounce_cb(void *arg)
{
    (void)arg;
    if (s_persist_cb != NULL) {
        esp_err_t err = s_persist_cb(audio_volume_get());
        if (err != ESP_OK)
            ESP_LOGW(TAG, "persist volume failed: %s", esp_err_to_name(err));
    }
}

static void schedule_persist(void)
{
    if (s_debounce_timer == NULL) {
        const esp_timer_create_args_t args = {
            .callback = debounce_cb, .name = "vol_debounce",
        };
        if (esp_timer_create(&args, &s_debounce_timer) != ESP_OK) {
            ESP_LOGW(TAG, "debounce timer create failed; volume not persisted");
            return;
        }
    }
    (void)esp_timer_stop(s_debounce_timer);
    (void)esp_timer_start_once(s_debounce_timer, AUDIO_VOLUME_DEBOUNCE_US);
}

void audio_volume_register_persist_cb(audio_volume_persist_cb_t cb)
{
    s_persist_cb = cb;
}

void audio_volume_set(uint8_t volume_pct)
{
    atomic_store(&s_volume_pct, audio_volume_clamp_pct(volume_pct));
    schedule_persist();
}

uint8_t audio_volume_get(void) { return atomic_load(&s_volume_pct); }

void audio_volume_apply_soft_clip(int16_t *samples, size_t count)
{
    uint16_t gain = audio_volume_gain_q15(audio_volume_get(),
                                          atomic_load(&s_muted));
    audio_volume_apply_gain(samples, count, gain);
}

/* 既有 audio_engine_* 相容介面（呼叫端不變） */
esp_err_t audio_engine_set_volume(uint8_t percent)
{
    audio_volume_set(percent);
    return ESP_OK;
}

uint8_t audio_engine_adjust_volume(int8_t delta_percent)
{
    if (delta_percent > 0) atomic_store(&s_muted, false);
    uint8_t next = audio_volume_clamp_pct((int32_t)audio_volume_get() +
                                          (int32_t)delta_percent);
    audio_volume_set(next);
    return next;
}

esp_err_t audio_engine_set_mute(bool mute)
{
    atomic_store(&s_muted, mute);
    return ESP_OK;
}
