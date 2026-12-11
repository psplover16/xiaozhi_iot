#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SYS_CONFIG_MAGIC        0x585A494FUL
/* G-03 新佈局：整顆 32KB = 1024 筆 x 32B，slot i 位址 i*32（每頁 2 筆，
 * 永不跨頁）。舊佈局常數僅供遷移判定，禁止再寫入 config partition。 */
#define EEPROM_TOTAL_BYTES      32768U
#define EEPROM_PAGE_SIZE        64U
#define EEPROM_RECORD_SIZE      32U
#define EEPROM_DATA_START_ADDR  0x0000U
#define EEPROM_MAX_RECORDS      1024U
#define EEPROM_LEGACY_CONFIG_ADDR     0x0000U
#define EEPROM_LEGACY_BACKUP_ADDR     0x0100U
#define EEPROM_LEGACY_DATA_START_ADDR 0x0400U
#define EEPROM_LEGACY_MAX_RECORDS     992U /* (32768-1024)/32，舊 1984 為錯誤常數 */

typedef enum {
    NET_MODE_OFFLINE = 0,
    NET_MODE_ONLINE  = 1,
    NET_MODE_WEB_CFG = 2
} net_mode_t;

// 儲存警告旗標位元遮罩
#define STORAGE_ALERT_NONE       0x00U
#define STORAGE_ALERT_EEPROM_80  0x01U /* 相容舊名：EEPROM 達 warn_pct（預設 90%） */
#define STORAGE_ALERT_EEPROM_WARN STORAGE_ALERT_EEPROM_80
#define STORAGE_ALERT_EEPROM_FULL 0x08U
#define STORAGE_ALERT_EEPROM_LEGACY 0x10U /* 舊佈局/不可辨識資料待遷移，勿靜默刪除 */
#define STORAGE_ALERT_SD_LOW     0x02U
#define STORAGE_ALERT_SD_FULL    0x04U

// sensor_record_t status_flags 位元定義
#define REC_FLAG_SHT41_VALID     (1U << 0)
#define REC_FLAG_SGP41_VALID     (1U << 1)
#define REC_FLAG_GY30_VALID      (1U << 2)
#define REC_FLAG_RTC_SYNCED      (1U << 3)
#define REC_FLAG_NET_ONLINE      (1U << 4)

// G-02: 舊 DHT22 alias / RTC alias / mode mask 已移除；bit4 僅為 NET_ONLINE。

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
    uint16_t voc_index;        // 2B: SGP41 VOC 指標 (有效 1~500，無效 0xFFFF)
    uint16_t nox_index;        // 2B: SGP41 NOx 指標 (有效 1~500，無效 0xFFFF)
    uint16_t peak_voc;         // 2B: 該 60 秒視窗內之最高 VOC 峰值
    uint16_t status_flags;     // 2B: 狀態旗標 (感測器在線、網路在線、校時標記)
    uint8_t  reserved[6];      // 6B: reserved[0..3]=seq_epoch LE，[4..5] 保留 0
    uint32_t crc32;            // 4B: 前 28 bytes 的 CRC32（G-02 統一，廢除 CRC16）
} sensor_record_t; // 固定 32 Bytes

#ifdef __cplusplus
static_assert(sizeof(sensor_record_t) == 32, "sensor_record_t must be exactly 32 bytes");
#else
_Static_assert(sizeof(sensor_record_t) == 32, "sensor_record_t must be exactly 32 bytes");
#endif

/* ---- G-02 seq_id / seq_epoch / synced watermark ---- */
typedef struct {
    uint32_t seq_epoch;
    uint16_t next_seq;
    bool     initialized;
} seq_state_t;

typedef struct {
    uint32_t seq_epoch;      /* max(synced_epoch, flushed_epoch)，相容 G-02 */
    uint32_t synced_epoch;   /* last_synced_seq 所屬 epoch */
    uint32_t flushed_epoch;  /* last_flushed_seq 所屬 epoch */
    uint16_t last_synced_seq;  /* 雲端 ACK 已確認上限（含） */
    uint16_t last_flushed_seq; /* SD 落盤驗證已確認上限（含） */
    bool     valid; /* false=遺失/損壞：保守視為全部未同步 */
    bool     synced_valid;
    bool     flushed_valid;
} synced_watermark_t;

void     sensor_record_set_epoch(sensor_record_t *rec, uint32_t epoch);
uint32_t sensor_record_get_epoch(const sensor_record_t *rec);
void     sensor_record_finalize_crc32(sensor_record_t *rec);
bool     sensor_record_crc32_valid(const sensor_record_t *rec);
/* 只有歸檔快照呼叫：配發 (epoch,seq)，65535 後 seq=0 且 epoch+1。 */
bool     seq_state_allocate(seq_state_t *st, uint32_t *out_epoch, uint16_t *out_seq);
/* 開機接續：掃描 CRC 有效紀錄取 (epoch,seq) 最大值；CRC 失敗跳過並計數。
 * 無有效紀錄時用有效 watermark；皆無則 epoch=0,next_seq=0。掃描上限由呼叫端分批。 */
void     seq_state_init_from_scan(seq_state_t *st, const sensor_record_t *recs,
                                  size_t count, const synced_watermark_t *wm,
                                  size_t *out_skipped_crc);
void     seq_state_observe_record(seq_state_t *st, const sensor_record_t *rec);
bool     seq_record_is_synced(const sensor_record_t *rec, const synced_watermark_t *wm);
bool     seq_record_is_processed(const sensor_record_t *rec, const synced_watermark_t *wm);
int      seq_compare(uint32_t epoch_a, uint16_t seq_a, uint32_t epoch_b, uint16_t seq_b);

#define SENSOR_CACHE_MUTEX_TIMEOUT_MS 50U
#define SENSOR_STATUS_SHT41_VALID  (1U << 0)
#define SENSOR_STATUS_SGP41_VALID  (1U << 1)
#define SENSOR_STATUS_GY30_VALID   (1U << 2)
#define SENSOR_STATUS_SGP41_WARMUP (1U << 3)
#define SENSOR_STATUS_RTC_VALID    (1U << 4)

typedef struct {
    float    current_temp;         // 當前溫度 (°C)
    float    current_humi;         // 當前濕度 (% RH)
    uint32_t current_lux;          // 當前光照 (lux)
    uint16_t current_voc;          // 當前 VOC 指標 (有效 1~500)
    uint16_t current_nox;          // 當前 NOx 指標 (有效 1~500)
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

#define SYS_CONFIG_DEFAULT_NTP              "time.stdtime.gov.tw"
#define SYS_CONFIG_DEFAULT_TZ               ((int8_t)8)
#define SYS_CONFIG_DEFAULT_SHT41_SEC        10U
#define SYS_CONFIG_DEFAULT_SGP41_SEC        1U
#define SYS_CONFIG_DEFAULT_GY30_SEC         30U
#define SYS_CONFIG_DEFAULT_LOG_SEC          60U
#define SYS_CONFIG_DEFAULT_EEPROM_WARN_PCT  90U
#define SYS_CONFIG_DEFAULT_VOLUME           70U
#define SYS_CONFIG_DEFAULT_REC_MAX_MIN      10U
#define SYS_CONFIG_VERSION                  2U
#define SYS_CONFIG_LEGACY_V1_SIZE           326U
#define SYS_CLOUD_TOKEN_MAX_LEN             127U
#define SYS_CONFIG_DEFAULT_VOC_WARN         250U
#define SYS_CONFIG_DEFAULT_NOX_WARN         100U
#define SYS_CONFIG_DEFAULT_WARN_COOLDOWN_MIN 10U
#define SGP41_WARN_HYSTERESIS_PCT           10U
#define SYS_CONFIG_DEFAULT_SD_WARN_FREE_MB  100U
#define SYS_CONFIG_SD_WARN_FREE_MB_MIN      50U
#define SYS_CONFIG_SD_WARN_FREE_MB_MAX      1000U

typedef enum {
    SD_SYNC_ACTION_DELETE = 0, // 策略 A：同步後刪除
    SD_SYNC_ACTION_KEEP   = 1  // 策略 B：同步後保留備份 (預設)
} sd_sync_action_t;

typedef struct __attribute__((packed)) {
    uint32_t magic;                  // 0x585A494F ("XZIO")
    uint16_t config_version;         // G-01: 目前版本 SYS_CONFIG_VERSION (2)
    uint8_t  wifi_enabled;           // Wi-Fi 開關單一真相 (預設 1)
    uint8_t  reserved0;
    char     wifi_ssid[32];          // Wi-Fi SSID
    char     wifi_pass[64];          // Wi-Fi 密碼
    char     server_url[128];        // API Base URL（Web 可更換；端點見 G-06A）
    char     cloud_token[128];       // Cloud Token（最多 127 字元；Web 只顯示遮罩）
    char     ntp_server[64];         // NTP 伺服器 (預設 "time.stdtime.gov.tw")
    int8_t   timezone_offset;        // 時區 (預設 +8)
    uint16_t sht41_interval_sec;     // SHT41 週期 (預設 10s)
    uint16_t sgp41_interval_sec;     // SGP41 固定 1s（Web readonly，後端強制 1）
    uint16_t gy30_interval_sec;      // GY-30 週期 (預設 30s)
    uint16_t log_interval_sec;       // 日誌歸檔週期 (預設 60s)
    uint8_t  eeprom_warn_pct;        // EEPROM 滿載門檻 (預設 90)
    uint8_t  sd_sync_action;         // SD 留存策略 (預設 SD_SYNC_ACTION_KEEP)
    uint8_t  system_volume;          // 音量單一真相 (0~100%, 預設 70%)
    uint16_t record_max_minutes;     // 錄音單次上限 (預設 10 分鐘)
    uint8_t  auto_dimming_en;        // 自動調光開關 (預設 1)
    uint8_t  cloud_enabled;          // 雲端開關單一真相 (預設 1)
    uint16_t sgp41_voc_warn;         // VOC 警告門檻 (預設 250)
    uint16_t sgp41_nox_warn;         // NOx 警告門檻 (預設 100)
    uint8_t  sgp41_warn_sound_en;    // 警示音開關 (預設 1)
    uint16_t sgp41_warn_cooldown_min;// 警示音冷卻分鐘 (預設 10)
    uint16_t sd_warn_free_mb;        // SD 剩餘警告 MB (預設 100, 範圍 50~1000)
    uint16_t sample_interval_sec;    // 相容舊 Web 欄位；儲存時與 sht41 同步
    uint8_t  psram_window_hours;     // 相容舊 Web 欄位 (預設 24)
    uint8_t  reserved[8];
    uint32_t crc32;                  // 配置校驗碼（尾部）
} sys_config_t; // G-01 v2 固定 464 Bytes

/* 舊版 (v1, 無版本欄位) NVS/EEPROM blob 佈局，僅供遷移解析，禁止當新結構使用。 */
typedef struct __attribute__((packed)) {
    uint32_t magic;
    char     wifi_ssid[32];
    char     wifi_pass[64];
    char     server_url[128];
    char     ntp_server[64];
    int8_t   timezone_offset;
    uint16_t sht41_interval_sec;
    uint16_t sgp41_interval_sec;
    uint16_t gy30_interval_sec;
    uint16_t log_interval_sec;
    uint8_t  eeprom_warn_pct;
    uint8_t  sd_sync_action;
    uint8_t  system_volume;
    uint16_t record_max_minutes;
    uint8_t  auto_dimming_en;
    uint8_t  cloud_enabled;
    uint16_t sample_interval_sec;
    uint8_t  psram_window_hours;
    uint16_t sd_warn_free_mb;
    uint16_t record_count;
    uint8_t  reserved_tail[7];
    uint32_t crc32;
} sys_config_legacy_v1_t;

#ifdef __cplusplus
static_assert(sizeof(sys_config_t) == 464, "sys_config_t v2 must be exactly 464 bytes");
static_assert(sizeof(sys_config_legacy_v1_t) == SYS_CONFIG_LEGACY_V1_SIZE,
              "legacy v1 config must be exactly 326 bytes");
static_assert(offsetof(sys_config_t, crc32) == sizeof(sys_config_t) - sizeof(uint32_t),
              "crc32 must be at tail of sys_config_t");
#else
_Static_assert(sizeof(sys_config_t) == 464, "sys_config_t v2 must be exactly 464 bytes");
_Static_assert(sizeof(sys_config_legacy_v1_t) == SYS_CONFIG_LEGACY_V1_SIZE,
               "legacy v1 config must be exactly 326 bytes");
_Static_assert(offsetof(sys_config_t, crc32) == sizeof(sys_config_t) - sizeof(uint32_t),
               "crc32 must be at tail of sys_config_t");
#endif

/**
 * @brief Populate sys_config_t with factory defaults and compute trailing IEEE 802.3 CRC32.
 */
void sys_config_load_defaults(sys_config_t *cfg);
/* 強制 SGP41=1s、夾限合法範圍、確保字串 NUL 結尾並重算 CRC。 */
void sys_config_sanitize(sys_config_t *cfg);
bool sys_config_is_valid(const sys_config_t *cfg);
/* 解析舊 v1 blob 並遷移；長度/magic/CRC 不符回傳 false，out 不被當半套設定使用。 */
bool sys_config_migrate_legacy_v1(const void *blob, size_t blob_len, sys_config_t *out);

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
