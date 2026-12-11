/**
 * @file eeprom_blackbox.c
 * @brief Partition-B record storage. G-01: settings retired from EEPROM
 *        (NVS sys_config_t is single truth); only record_count state is
 *        persisted here (eeprom_state.c) until G-03 layout migration.
 *        IO/state split out to stay <=300 lines (G-11 spirit).
 */
#include "eeprom_priv.h"

#include <string.h>
#include <stdlib.h>
#include <inttypes.h>
#include "board_config.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/task.h"

static const char *TAG = "eeprom_blackbox";

eeprom_bb_ctx_t s_eeprom_ctx = {
    .initialized = false, .wr_fn = NULL, .rd_fn = NULL,
    .flush_cb = NULL, .mutex = NULL, .record_count = 0U,
    .warn_pct = SYS_CONFIG_DEFAULT_EEPROM_WARN_PCT,
};

static esp_err_t clear_partition_b_locked(void)
{
    uint8_t erase_page[EEPROM_PAGE_SIZE];
    memset(erase_page, 0xFF, sizeof(erase_page));
    for (uint32_t addr = EEPROM_DATA_START_ADDR; addr < EEPROM_TOTAL_BYTES;
         addr += EEPROM_PAGE_SIZE) {
        esp_err_t err = eeprom_io_write_paged((uint16_t)addr, erase_page,
                                              EEPROM_PAGE_SIZE);
        if (err != ESP_OK) {
            return err;
        }
    }
    s_eeprom_ctx.record_count = 0U;
    return eeprom_state_persist_locked();
}

esp_err_t eeprom_bb_init(eeprom_io_write_fn custom_wr, eeprom_io_read_fn custom_rd)
{
    if (s_eeprom_ctx.mutex == NULL) {
        s_eeprom_ctx.mutex = xSemaphoreCreateMutex();
        if (s_eeprom_ctx.mutex == NULL) {
            return ESP_ERR_NO_MEM;
        }
    }
    xSemaphoreTake(s_eeprom_ctx.mutex, portMAX_DELAY);
    s_eeprom_ctx.wr_fn = custom_wr ? custom_wr : eeprom_io_default_write;
    s_eeprom_ctx.rd_fn = custom_rd ? custom_rd : eeprom_io_default_read;
    esp_err_t err = eeprom_state_load_locked();
    if (err == ESP_OK) {
        s_eeprom_ctx.initialized = true;
        ESP_LOGI(TAG, "EEPROM blackbox ready (records: %" PRIu16 "/%" PRIu16 ")",
                 s_eeprom_ctx.record_count, (uint16_t)EEPROM_MAX_RECORDS);
    }
    xSemaphoreGive(s_eeprom_ctx.mutex);
    return err;
}

void eeprom_bb_register_flush_cb(eeprom_overflow_flush_cb cb)
{
    if (s_eeprom_ctx.mutex != NULL) {
        xSemaphoreTake(s_eeprom_ctx.mutex, portMAX_DELAY);
        s_eeprom_ctx.flush_cb = cb;
        xSemaphoreGive(s_eeprom_ctx.mutex);
    } else {
        s_eeprom_ctx.flush_cb = cb;
    }
}

void eeprom_bb_set_warn_pct(uint8_t warn_pct)
{
    if (warn_pct >= 50U && warn_pct <= 99U) {
        s_eeprom_ctx.warn_pct = warn_pct;
    }
}

/* G-01 retired: config single truth is NVS sys_config_t. */
esp_err_t eeprom_bb_load_config(sys_config_t *out_cfg)
{
    (void)out_cfg;
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t eeprom_bb_save_config(const sys_config_t *cfg)
{
    (void)cfg;
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t eeprom_bb_push_record(const sensor_record_t *rec, uint8_t *out_alert_flags)
{
    if (rec == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_eeprom_ctx.initialized || s_eeprom_ctx.mutex == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    if (out_alert_flags != NULL) {
        *out_alert_flags = STORAGE_ALERT_NONE;
    }

    xSemaphoreTake(s_eeprom_ctx.mutex, portMAX_DELAY);

    // 100% 滿載時觸發溢位轉存 Callback；僅在回傳 ESP_OK 確認落盤後才淨空分區 B
    if (s_eeprom_ctx.record_count >= EEPROM_MAX_RECORDS) {
        if (s_eeprom_ctx.flush_cb == NULL) {
            xSemaphoreGive(s_eeprom_ctx.mutex);
            ESP_LOGE(TAG, "EEPROM Partition B full and no flush callback registered");
            return ESP_ERR_NO_MEM;
        }

        size_t dump_bytes = (size_t)EEPROM_MAX_RECORDS * sizeof(sensor_record_t);
        sensor_record_t *dump_buf = (sensor_record_t *)heap_caps_malloc(
            dump_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (dump_buf == NULL) {
            dump_buf = (sensor_record_t *)malloc(dump_bytes);
        }
        if (dump_buf == NULL) {
            xSemaphoreGive(s_eeprom_ctx.mutex);
            return ESP_ERR_NO_MEM;
        }

        esp_err_t err = eeprom_io_read_bytes(EEPROM_DATA_START_ADDR, (uint8_t *)dump_buf, dump_bytes);
        if (err != ESP_OK) {
            free(dump_buf);
            xSemaphoreGive(s_eeprom_ctx.mutex);
            return err;
        }

        err = s_eeprom_ctx.flush_cb(dump_buf, EEPROM_MAX_RECORDS);
        free(dump_buf);

        if (err != ESP_OK) {
            xSemaphoreGive(s_eeprom_ctx.mutex);
            ESP_LOGW(TAG, "Overflow flush callback failed (%s), retaining Partition B data",
                     esp_err_to_name(err));
            return err;
        }

        err = clear_partition_b_locked();
        if (err != ESP_OK) {
            xSemaphoreGive(s_eeprom_ctx.mutex);
            return err;
        }
    }

    sensor_record_t rec_copy = *rec;
    if (rec_copy.crc16 == 0U) {
        rec_copy.crc16 = board_calc_crc16((const uint8_t *)&rec_copy,
                                          offsetof(sensor_record_t, crc16));
    }

    uint16_t write_addr = (uint16_t)(EEPROM_DATA_START_ADDR +
                                     (uint32_t)s_eeprom_ctx.record_count * sizeof(sensor_record_t));

    esp_err_t err = eeprom_io_write_paged(write_addr,
                                       (const uint8_t *)&rec_copy,
                                       sizeof(sensor_record_t));
    if (err != ESP_OK) {
        xSemaphoreGive(s_eeprom_ctx.mutex);
        return err;
    }

    s_eeprom_ctx.record_count++;
    err = eeprom_state_persist_locked();
    if (err != ESP_OK) {
        xSemaphoreGive(s_eeprom_ctx.mutex);
        return err;
    }

    if (out_alert_flags != NULL) {
        uint8_t warn_pct = (s_eeprom_ctx.warn_pct >= 50U && s_eeprom_ctx.warn_pct <= 99U)
                               ? s_eeprom_ctx.warn_pct
                               : SYS_CONFIG_DEFAULT_EEPROM_WARN_PCT;
        if ((uint32_t)s_eeprom_ctx.record_count * 100U >=
            (uint32_t)EEPROM_MAX_RECORDS * (uint32_t)warn_pct) {
            *out_alert_flags |= STORAGE_ALERT_EEPROM_80;
        }
    }

    xSemaphoreGive(s_eeprom_ctx.mutex);
    return ESP_OK;
}

uint16_t eeprom_bb_get_record_count(void)
{
    uint16_t cnt = 0U;
    if (s_eeprom_ctx.initialized && s_eeprom_ctx.mutex != NULL) {
        xSemaphoreTake(s_eeprom_ctx.mutex, portMAX_DELAY);
        cnt = s_eeprom_ctx.record_count;
        xSemaphoreGive(s_eeprom_ctx.mutex);
    }
    return cnt;
}

esp_err_t eeprom_bb_read_records(uint16_t start_idx, sensor_record_t *out_buf, uint16_t count)
{
    if (out_buf == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_eeprom_ctx.initialized || s_eeprom_ctx.mutex == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (count == 0U) {
        return ESP_OK;
    }

    xSemaphoreTake(s_eeprom_ctx.mutex, portMAX_DELAY);

    if ((uint32_t)start_idx + (uint32_t)count > (uint32_t)s_eeprom_ctx.record_count) {
        xSemaphoreGive(s_eeprom_ctx.mutex);
        return ESP_ERR_INVALID_ARG;
    }

    uint16_t read_addr = (uint16_t)(EEPROM_DATA_START_ADDR +
                                    (uint32_t)start_idx * sizeof(sensor_record_t));
    size_t read_bytes = (size_t)count * sizeof(sensor_record_t);

    esp_err_t err = eeprom_io_read_bytes(read_addr, (uint8_t *)out_buf, read_bytes);

    xSemaphoreGive(s_eeprom_ctx.mutex);
    return err;
}

esp_err_t eeprom_bb_clear_partition_b(void)
{
    if (!s_eeprom_ctx.initialized || s_eeprom_ctx.mutex == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    xSemaphoreTake(s_eeprom_ctx.mutex, portMAX_DELAY);
    esp_err_t err = clear_partition_b_locked();
    xSemaphoreGive(s_eeprom_ctx.mutex);
    return err;
}