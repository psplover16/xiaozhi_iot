/**
 * @file main.c
 * @brief T-06-04 整機組裝：主任務入口與初始化編排（<=250 行）。
 * 順序：NVS／設定底層 -> board -> 開機按住 >300ms 進 Unity ->
 * EEPROM／SD 掃描與 seq 接續 -> sensor hub（Core 0）-> audio
 * （Core 1）-> OLED -> net／Web／sync。單點故障隔離降級：任一
 * 子系統初始化失敗只記錄並繼續，其餘模組照常啟動，不 abort。
 * 設定（G-01）由 net_manager_init 載入後經 on_config_saved_cb
 * 套用（與 Web 存檔同一路徑）。
 */
#include <stdio.h>
#include <dirent.h>
#include <stdbool.h>
#include <stdint.h>
#include "esp_log.h"
#include "esp_err.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "esp_psram.h"
#include "esp_heap_caps.h"
#include "esp_rom_sys.h"
#include "unity.h"
#include "unity_test_runner.h"
#include "board_bsp.h"
#include "psram_cache.h"
#include "eeprom_blackbox.h"
#include "sd_media.h"
#include "sd_media_logger.h"
#include "env_sensors.h"
#include "sensor_hub.h"
#include "oled_ui.h"
#include "audio_engine.h"
#include "local_recorder.h"
#include "net_manager.h"
#include "app_bridges.h"
#include "app_sr_bridge.h"
#include "button_controller.h"

/* 512 KB PSRAM 環形快取（16384 筆 x 32 Bytes sensor_record_t） */
#define PSRAM_CACHE_CAPACITY_REC ((512U * 1024U) / sizeof(sensor_record_t))
static const char *TAG = "main";

/* 故障隔離：記錄並降級繼續，不因單一模組 abort 整機。 */
static void init_step(const char *name, esp_err_t err)
{
    if (err != ESP_OK)
        ESP_LOGE(TAG, "%s init failed (%s): degraded, continuing",
                 name, esp_err_to_name(err));
}

static esp_err_t rtc_writeback_cb(void *ctx) /* T-06-03 SNTP->DS3231 */
{ (void)ctx; return sensor_hub_rtc_writeback(); }

static void start_time_sync(const sys_config_t *cfg)
{
    (void)time_sync_start(cfg->ntp_server, cfg->timezone_offset,
                          rtc_writeback_cb, NULL);
}

static void on_net_got_ip_cb(void *ctx)
{
    (void)ctx;
    sys_config_t cfg;
    net_manager_get_config_copy(&cfg);
    ESP_LOGI(TAG, "取得 IP，啟動 SNTP 校時（設定伺服器+備援）回寫 DS3231");
    start_time_sync(&cfg);
}

static void on_net_mode_changed_cb(net_mode_t mode, const char *info, void *ctx)
{
    (void)ctx;
    oled_ui_set_net_status(mode, info);
}

/* 開機套用與 Web 存檔共用：告警/音量/間隔/NTP/SGP41 門檻。 */
static void on_config_saved_cb(const sys_config_t *cfg, void *ctx)
{
    (void)ctx;
    if (cfg == NULL) return;
    eeprom_bb_set_warn_pct(cfg->eeprom_warn_pct);
    local_recorder_set_max_minutes(cfg->record_max_minutes);
    (void)audio_engine_set_volume(cfg->system_volume);
    sensor_hub_set_intervals(cfg->sht41_interval_sec, cfg->gy30_interval_sec,
                             cfg->log_interval_sec); /* SGP41 固定 1s */
    if (net_manager_get_wifi_state() == WIFI_CONN_STATE_CONNECTED)
        start_time_sync(cfg);
    app_sgp41_warn_apply_cfg(cfg);
    eeprom_bb_status_t st;
    eeprom_bb_get_status(&st);
    uint8_t flags = STORAGE_ALERT_NONE;
    if (st.unsynced_count >= st.warn_threshold) flags |= STORAGE_ALERT_EEPROM_WARN;
    if (st.legacy_pending) flags |= STORAGE_ALERT_EEPROM_LEGACY;
    app_storage_refresh_alert_flags(flags);
}

static void on_barge_in_cb(void *ctx) /* G-09: 播放中短按打斷 */
{ (void)ctx; audio_engine_trigger_barge_in(); }

static void print_boot_memory_report(void)
{
    ESP_LOGI(TAG, "Boot memory: SRAM free %u KB (min %u KB), PSRAM "
             "free %u KB (min %u KB)",
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL |
                         MALLOC_CAP_8BIT) / 1024U),
             (unsigned)(heap_caps_get_minimum_free_size(
                         MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) / 1024U),
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM |
                         MALLOC_CAP_8BIT) / 1024U),
             (unsigned)(heap_caps_get_minimum_free_size(
                         MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) / 1024U));
}

/* G-02 seq 接續：掃 EEPROM+SD raw（CRC 失敗跳過，上限 65536），
 * watermark 缺失保守視為未同步；hub init 後、task 前執行。 */
static void boot_seq_continuation(void)
{
    synced_watermark_t wm = {0};
    nvs_handle_t nvs;
    if (nvs_open("seq_wm", NVS_READONLY, &nvs) == ESP_OK) {
        uint32_t epoch = 0; uint16_t synced = 0, flushed = 0;
        if (nvs_get_u32(nvs, "epoch", &epoch) == ESP_OK &&
            nvs_get_u16(nvs, "synced", &synced) == ESP_OK &&
            nvs_get_u16(nvs, "flushed", &flushed) == ESP_OK) {
            wm.seq_epoch = wm.synced_epoch = wm.flushed_epoch = epoch;
            wm.synced_valid = wm.flushed_valid = wm.valid = true;
            wm.last_synced_seq = synced;
            wm.last_flushed_seq = flushed;
        }
        nvs_close(nvs);
    }
    sensor_hub_seq_init_from_scan(NULL, 0, wm.valid ? &wm : NULL);
    size_t scanned = 0;
    uint16_t total = eeprom_bb_get_record_count();
    for (uint16_t idx = 0; idx < total && scanned < 65536U;) {
        sensor_record_t buf[32];
        uint16_t n = (uint16_t)((total - idx > 32U) ? 32U : (total - idx));
        if (eeprom_bb_read_records(idx, buf, n) != ESP_OK) break;
        for (uint16_t i = 0; i < n; i++) sensor_hub_seq_observe(&buf[i]);
        idx = (uint16_t)(idx + n); scanned += n;
    }
    /* G-05: 單一目錄 /sdcard/logs raw records（舊目錄掛載時合併） */
    DIR *dir = sd_media_is_mounted() ? opendir(SD_LOG_DIR) : NULL;
    struct dirent *ent;
    while (dir != NULL && scanned < 65536U &&
           (ent = readdir(dir)) != NULL) {
        if (!sd_log_name_parse_bin(ent->d_name, NULL)) continue;
        char path[320];
        if (snprintf(path, sizeof(path), "%s/%s", SD_LOG_DIR,
                     ent->d_name) >= (int)sizeof(path)) continue;
        FILE *fp = fopen(path, "rb");
        if (fp == NULL) continue;
        sensor_record_t rec;
        while (scanned < 65536U && fread(&rec, sizeof(rec), 1, fp) == 1) {
            sensor_hub_seq_observe(&rec);
            scanned++;
        }
        fclose(fp);
    }
    if (dir != NULL) closedir(dir);
    ESP_LOGI(TAG, "G-02 boot seq scan done: scanned=%u watermark_valid=%d",
             (unsigned)scanned, wm.valid);
}

void app_main(void)
{
    esp_rom_printf("\r\n[BOOT_CHECK] Reached app_main!\r\n");
    ESP_LOGI(TAG, "=== Xiaozhi IoT Booting Up ===");

    /* 1. NVS／設定底層（失敗降級為預設設定，不 abort） */
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES ||
        ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        init_step("nvs_flash_erase", nvs_flash_erase());
        ret = nvs_flash_init();
    }
    init_step("nvs_flash", ret);
    init_step("esp_netif", esp_netif_init());
    ret = esp_event_loop_create_default();
    if (ret != ESP_ERR_INVALID_STATE) init_step("event_loop", ret);
    size_t psram_size = esp_psram_get_size();
    ESP_LOGI(TAG, "PSRAM: %u MB (Octal)",
             (unsigned)(psram_size / (1024U * 1024U)));
    if (psram_size == 0U)
        ESP_LOGE(TAG, "PSRAM not detected: cache/TTS degraded");

    /* 2. board（I2C/SPI/GPIO1 按鍵；背光 LEDC 已移除，見 T-00-05）；失敗仍嘗試其餘模組 */
    init_step("board_bsp", board_bsp_init());

    /* 3. 開機按住 GPIO 1 >300ms 進 Unity（T-06-02），否則正常啟動 */
    if (button_controller_boot_unity_requested()) {
        ESP_LOGW(TAG, "Boot hold >300ms: entering Unity Test Menu");
        unity_run_menu();
        return;
    }

    /* 4. EEPROM／SD + seq 接續（sensor hub init 後、task 前掃描） */
    app_storage_init_bridge();
    init_step("psram_cache", psram_cache_init(PSRAM_CACHE_CAPACITY_REC));
    init_step("eeprom_bb", eeprom_bb_init(NULL, NULL));
    eeprom_bb_register_flush_cb(app_storage_eeprom_flush_to_sd);
    if (sd_media_init() != ESP_OK)
        ESP_LOGW(TAG, "SD not mounted: degraded storage mode");
    init_step("sensor_hub", sensor_hub_init(app_storage_on_sensor_record));
    boot_seq_continuation();

    /* 5. sensor hub（Core 0） */
    init_step("sensor_hub_task", sensor_hub_start_task());

    /* 6. audio（Core 1）+ 離線語音識別橋接 */
    init_step("audio_engine", audio_engine_init(app_voice_on_command));
    audio_engine_register_event_cb(app_voice_on_audio_event);
    audio_engine_register_tts_finished_cb(app_voice_on_tts_finished);
    init_step("audio_task", audio_engine_start_task());
    init_step("sr_bridge", app_sr_bridge_init());

    /* 7. OLED（Core 1 渲染任務；離線時 framebuffer 降級） */
    init_step("oled_ui", oled_ui_init());

    /* 8. net／Web／sync（Core 0）+ 按鍵任務 + 設定載入後套用 */
    const net_manager_hooks_t net_hooks = {
        .on_got_ip = on_net_got_ip_cb, .on_mode_changed = on_net_mode_changed_cb,
        .on_offline_record = app_storage_on_offline_record,
        .get_storage_status = app_storage_get_status,
        .on_tts_audio_ready = app_voice_on_tts_ready,
        .on_play_audio_file = app_voice_on_play_file,
        .is_audio_busy = app_voice_is_audio_busy,
        .get_sys_status = app_voice_get_sys_status,
        .exec_ctrl_cmd = app_voice_exec_ctrl_cmd,
        .on_config_saved = on_config_saved_cb, .on_barge_in = on_barge_in_cb,
    };
    net_manager_register_hooks(&net_hooks);
    app_storage_register_sync_sources();
    init_step("net_manager", net_manager_init());
    init_step("button_controller", button_controller_start());
    sys_config_t cfg;
    net_manager_get_config_copy(&cfg);
    audio_volume_register_persist_cb(net_manager_set_system_volume);
    on_config_saved_cb(&cfg, NULL); /* 音量/間隔/告警/NTP 一次套用 */
    app_sgp41_warn_init(&cfg);

    print_boot_memory_report();
    ESP_LOGI(TAG, "=== Startup Complete (Core0: sensor/net/sync | "
             "Core1: audio/OLED) ===");
}
