#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SYS_CONFIG_MAGIC        0x585A494FUL
#define EEPROM_TOTAL_BYTES      32768U
#define EEPROM_PAGE_SIZE        64U
#define EEPROM_CONFIG_ADDR      0x0000U
#define EEPROM_DATA_START_ADDR  0x0400U
#define EEPROM_MAX_RECORDS      1984U

typedef enum {
    NET_MODE_OFFLINE = 0,
    NET_MODE_ONLINE  = 1,
    NET_MODE_WEB_CFG = 2
} net_mode_t;

// 儲存警告旗標位元遮罩
#define STORAGE_ALERT_NONE       0x00U
#define STORAGE_ALERT_EEPROM_80  0x01U
#define STORAGE_ALERT_SD_LOW     0x02U
#define STORAGE_ALERT_SD_FULL    0x04U

// sensor_record_t status_flags 位元定義
#define REC_FLAG_SHT41_VALID     (1U << 0)
#define REC_FLAG_SGP41_VALID     (1U << 1)
#define REC_FLAG_GY30_VALID      (1U << 2)
#define REC_FLAG_RTC_SYNCED      (1U << 3)
#define REC_FLAG_NET_ONLINE      (1U << 4)

// 相容舊版狀態旗標別名（將於 Phase 1/2 重構完成後移除）
#define REC_FLAG_DHT22_VALID     REC_FLAG_SHT41_VALID
#define REC_FLAG_RTC_VALID       REC_FLAG_RTC_SYNCED
#define REC_FLAG_MODE_SHIFT      4U
#define REC_FLAG_MODE_MASK       (0x03U << 4)

// 感測器無效數值預設標記
#define INVALID_TEMP_VALUE       ((int16_t)0x7FFF)
#define INVALID_HUMI_VALUE       ((uint16_t)0xFFFF)
#define INVALID_VOC_VALUE        ((uint16_t)0xFFFF)
#define INVALID_NOX_VALUE        ((uint16_t)0xFFFF)

typedef struct __attribute__((packed)) {
    uint32_t timestamp;        // 4B: UNIX 秒級時間戳
    uint16_t seq_id;           // 2B: 單調遞增流水號 (0~65535, 二分搜尋與斷電防呆)
    int16_t  temperature;      // 2B: 溫度 (實際值 x 10, 如 265 代表 26.5°C)
    uint16_t humidity;         // 2B: 相對濕度 (實際值 x 10, 如 550 代表 55.0%)
    uint32_t lux;              // 4B: 光照強度 (lux)
    uint16_t voc_index;        // 2B: SGP41 VOC 指標 (0~500)
    uint16_t nox_index;        // 2B: SGP41 NOx 指標 (0~500)
    uint16_t peak_voc;         // 2B: 該 60 秒視窗內之最高 VOC 峰值
    uint16_t status_flags;     // 2B: 狀態旗標 (感測器在線、網路在線、校時標記)
    uint8_t  reserved[6];      // 6B: 保留欄位 (供未來擴充或對齊填充)
    union {
        uint32_t crc32;        // 4B: 整筆資料的 CRC32 校驗碼
        uint16_t crc16;        // 相容舊版欄位別名（將於 Phase 1/2 重構後移除）
    };
} sensor_record_t; // 固定 32 Bytes

#ifdef __cplusplus
static_assert(sizeof(sensor_record_t) == 32, "sensor_record_t must be exactly 32 bytes");
#else
_Static_assert(sizeof(sensor_record_t) == 32, "sensor_record_t must be exactly 32 bytes");
#endif

#define SENSOR_CACHE_MUTEX_TIMEOUT_MS 50U

typedef struct {
    float    current_temp;         // 當前溫度 (°C)
    float    current_humi;         // 當前濕度 (% RH)
    uint32_t current_lux;          // 當前光照 (lux)
    uint16_t current_voc;          // 當前 VOC 指標 (0~500)
    uint16_t current_nox;          // 當前 NOx 指標 (0~500)
    uint16_t window_peak_voc;      // 本歸檔週期內最高 VOC
    uint16_t window_peak_nox;      // 本歸檔週期內最高 NOx
    uint32_t last_update_sht41;    // SHT41 最後更新時間戳
    uint32_t last_update_sgp41;    // SGP41 最後更新時間戳
    uint32_t last_update_gy30;     // GY-30 最後更新時間戳
    uint16_t sensor_status_mask;   // 感測器在線遮罩
    SemaphoreHandle_t cache_mutex; // 讀寫保護互斥鎖
} sensor_live_cache_t;

/**
 * @brief Thread-safe snapshot copy of live sensor cache (50ms mutex timeout; keeps previous dst on timeout).
 */
void sensor_cache_copy_snapshot(const sensor_live_cache_t *src, sensor_live_cache_t *dst);

typedef struct __attribute__((packed)) {
    uint32_t magic;
    char     wifi_ssid[32];
    char     wifi_pass[64];
    char     server_url[128];
    uint16_t sample_interval_sec;
    uint8_t  psram_window_hours;
    uint8_t  eeprom_warn_pct;
    uint16_t sd_warn_free_mb;
    uint16_t record_count;
    uint32_t crc32;
} sys_config_t; // 固定 240 Bytes

typedef struct {
    float temp_avg, temp_min, temp_max;
    float humi_avg, humi_min, humi_max;
    uint32_t lux_avg, lux_min, lux_max;
    int8_t temp_trend; // -1:下降, 0:持平, 1:上升
    uint32_t valid_count;
} env_stats_t;

#ifdef __cplusplus
}
#endif
