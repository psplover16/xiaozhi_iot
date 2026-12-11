/**
 * @file main.c
 * @brief System entry point and top-level zero-coupling orchestrator for Xiaozhi IoT
 */

#include <stdio.h>
#include <string.h>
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
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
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
#include "net_manager.h"
#include "app_bridges.h"
#include "app_sr_bridge.h"

/* 硬體未到貨前設為 1，直接進入 Unity 測試選單；實機部署時改回 0 */
#define FORCE_UNITY_TEST_MENU    0

/* 512 KB PSRAM 環形快取容量（32,768 筆 x 16 Bytes） */
#define PSRAM_CACHE_CAPACITY_REC ((512U * 1024U) / sizeof(sensor_record_t))

static const char *TAG = "main";

static void on_net_got_ip_cb(void *ctx)
{
    (void)ctx;
    ESP_LOGI(TAG, "Mode 1 取得 IP，啟動 SNTP 校時並同步寫入 DS3231");
    (void)sensor_hub_sync_ntp();
}

static void on_net_mode_changed_cb(net_mode_t mode, const char *info, void *ctx)
{
    (void)ctx;
    oled_ui_set_net_status(mode, info);
}

/* T-02-02: Web 修改 eeprom_warn_pct 後即時重評估水位告警（不必重開機），
 * 並依新門檻刷新 OLED 告警旗標（門檻提高時清除 !90% 顯示）。 */
static void on_config_saved_cb(const sys_config_t *cfg, void *ctx)
{
    (void)ctx;
    if (cfg == NULL) return;
    eeprom_bb_set_warn_pct(cfg->eeprom_warn_pct);
    eeprom_bb_status_t st;
    eeprom_bb_get_status(&st);
    uint8_t flags = STORAGE_ALERT_NONE;
    if (st.unsynced_count >= st.warn_threshold) flags |= STORAGE_ALERT_EEPROM_WARN;
    if (st.legacy_pending) flags |= STORAGE_ALERT_EEPROM_LEGACY;
    app_storage_refresh_alert_flags(flags);
}

static void print_boot_memory_report(void)
{
    size_t free_internal = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    size_t min_internal  = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    size_t free_spiram   = heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    size_t min_spiram    = heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);

    ESP_LOGI(TAG, "=== Boot Memory Health Report ===");
    ESP_LOGI(TAG, "Internal SRAM Free: %u KB (Min Watermark: %u KB)",
             (unsigned)(free_internal / 1024U), (unsigned)(min_internal / 1024U));
    ESP_LOGI(TAG, "Octal PSRAM   Free: %u KB (Min Watermark: %u KB)",
             (unsigned)(free_spiram / 1024U), (unsigned)(min_spiram / 1024U));
}


/* G-02 開機 seq 接續：串流掃描 EEPROM + SD raw records（CRC 失敗跳過），
 * 上限 65536 筆避免開機耗時失控；watermark 缺失時保守視為未同步。 */
static void boot_seq_continuation(void)
{
    synced_watermark_t wm = {0};
    nvs_handle_t nvs;
    if (nvs_open("seq_wm", NVS_READONLY, &nvs) == ESP_OK) {
        uint32_t epoch = 0; uint16_t synced = 0, flushed = 0;
        if (nvs_get_u32(nvs, "epoch", &epoch) == ESP_OK &&
            nvs_get_u16(nvs, "synced", &synced) == ESP_OK &&
            nvs_get_u16(nvs, "flushed", &flushed) == ESP_OK) {
            wm.seq_epoch = epoch; wm.synced_epoch = epoch; wm.flushed_epoch = epoch;
            wm.synced_valid = true; wm.flushed_valid = true; wm.last_synced_seq = synced;
            wm.last_flushed_seq = flushed; wm.valid = true;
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
    /* G-05: 單一目錄 /sdcard/logs raw records（舊目錄已於掛載時合併） */
    const char *dirs[] = {SD_LOG_DIR};
    for (size_t d = 0; d < 1 && sd_media_is_mounted() && scanned < 65536U; d++) {
        DIR *dir = opendir(dirs[d]);
        if (dir == NULL) continue;
        struct dirent *ent;
        while ((ent = readdir(dir)) != NULL && scanned < 65536U) {
            if (!sd_log_name_parse_bin(ent->d_name, NULL)) continue;
            char path[320];
            if (snprintf(path, sizeof(path), "%s/%s", dirs[d], ent->d_name) >= (int)sizeof(path)) continue;
            FILE *fp = fopen(path, "rb");
            if (fp == NULL) continue;
            sensor_record_t rec;
            while (scanned < 65536U &&
                   fread(&rec, sizeof(rec), 1, fp) == 1) {
                sensor_hub_seq_observe(&rec);
                scanned++;
            }
            fclose(fp);
        }
        closedir(dir);
    }
    ESP_LOGI(TAG, "G-02 boot seq scan done: scanned=%u watermark_valid=%d",
             (unsigned)scanned, wm.valid);
}

void app_main(void)
{
    esp_rom_printf("\r\n[BOOT_CHECK] Reached app_main!\r\n");
    ESP_LOGI(TAG, "=== Xiaozhi IoT Booting Up ===");

    /* 1. 系統底層服務單次初始化 */
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    /* 2. 開機硬體記憶體自檢日誌 */
    size_t psram_size = esp_psram_get_size();
    ESP_LOGI(TAG, "Hardware Report -> Flash: 16MB, PSRAM: %u MB (Octal)",
             (unsigned)(psram_size / (1024U * 1024U)));
    if (psram_size == 0U) {
        ESP_LOGE(TAG, "CRITICAL: PSRAM size is 0 or not detected!");
    }

    /* 3. 第 0 層硬體抽象基礎層初始化（I2C, SPI2, GPIO 1 按鍵, GPIO 2 LEDC PWM） */
    ESP_ERROR_CHECK(board_bsp_init());

    /* 4. 開機測試模式分流（長按 GPIO 1 > 300ms 進入 Unity 測試選單） */
    ESP_LOGI(TAG, "Checking mode button (GPIO 1) status (delay 300ms)...");
    vTaskDelay(pdMS_TO_TICKS(300));

    if (FORCE_UNITY_TEST_MENU || board_btn_is_pressed()) {
        esp_rom_printf("[BOOT_CHECK] Launching Unity Test Menu...\r\n");
        ESP_LOGW(TAG, "Entering Unity Test Menu...");
        unity_run_menu();
        return;
    }

    ESP_LOGI(TAG, "Mode button not pressed: Initializing application subsystems...");

    /* 5. 初始化第 1 層儲存、採集與顯示元件 */
    app_storage_init_bridge();
    ESP_ERROR_CHECK(psram_cache_init(PSRAM_CACHE_CAPACITY_REC));

    ESP_ERROR_CHECK_WITHOUT_ABORT(eeprom_bb_init(NULL, NULL));
    eeprom_bb_register_flush_cb(app_storage_eeprom_flush_to_sd);

    if (sd_media_init() != ESP_OK) {
        ESP_LOGW(TAG, "SD card not mounted at boot: running in degraded storage mode");
    }

    ESP_ERROR_CHECK_WITHOUT_ABORT(sensor_hub_init(app_storage_on_sensor_record));
    boot_seq_continuation();
    ESP_ERROR_CHECK_WITHOUT_ABORT(oled_ui_init());

    /* 6. 初始化第 2 層雙核心業務元件並註冊零耦合 Hook */
    ESP_ERROR_CHECK_WITHOUT_ABORT(audio_engine_init(app_voice_on_command));
    audio_engine_register_event_cb(app_voice_on_audio_event);

    const net_manager_hooks_t net_hooks = {
        .on_got_ip          = on_net_got_ip_cb,
        .on_mode_changed    = on_net_mode_changed_cb,
        .on_offline_record  = app_storage_on_offline_record,
        .get_storage_status = app_storage_get_status,
        .on_tts_audio_ready = app_voice_on_tts_ready,
        .on_play_audio_file = app_voice_on_play_file,
        .is_audio_busy      = app_voice_is_audio_busy,
        .get_sys_status     = app_voice_get_sys_status,
        .exec_ctrl_cmd      = app_voice_exec_ctrl_cmd,
        .on_config_saved    = on_config_saved_cb,
        .user_ctx           = NULL,
    };
    net_manager_register_hooks(&net_hooks);
    app_storage_register_sync_sources();
    ESP_ERROR_CHECK(net_manager_init());
    {
        sys_config_t cfg;
        net_manager_get_config_copy(&cfg);
        (void)audio_engine_set_volume(cfg.system_volume);
        on_config_saved_cb(&cfg, NULL); /* 套用 warn_pct 並重評估/刷新告警 */
        sensor_hub_set_intervals(cfg.sht41_interval_sec, cfg.gy30_interval_sec,
                                 cfg.log_interval_sec);
    }

    /* 7. 啟動即時任務（sensor_hub Core 0）與離線語音識別橋接器 */
    ESP_ERROR_CHECK_WITHOUT_ABORT(sensor_hub_start_task());
    ESP_ERROR_CHECK_WITHOUT_ABORT(audio_engine_start_task());
    ESP_ERROR_CHECK_WITHOUT_ABORT(app_sr_bridge_init());

    /* 8. 印出開機可用內部 SRAM 與 Octal PSRAM 剩餘容量報告 */
    print_boot_memory_report();
    ESP_LOGI(TAG, "=== Xiaozhi IoT Startup Complete (Core 0: Net/Sync/TTS | Core 1: Audio/Sensors/UI) ===");
}