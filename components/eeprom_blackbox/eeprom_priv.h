#pragma once
#include "eeprom_blackbox.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

/* G-01: EEPROM no longer stores sys_config_t (single truth is NVS).
   Only the partition-B record_count state remains here until G-03. */
typedef struct {
    bool initialized;
    eeprom_io_write_fn wr_fn;
    eeprom_io_read_fn rd_fn;
    eeprom_overflow_flush_cb flush_cb;
    SemaphoreHandle_t mutex;
    uint16_t record_count;
    uint8_t warn_pct;
} eeprom_bb_ctx_t;

extern eeprom_bb_ctx_t s_eeprom_ctx;

esp_err_t eeprom_io_default_write(uint16_t a, const uint8_t *d, size_t l);
esp_err_t eeprom_io_default_read(uint16_t a, uint8_t *d, size_t l);
esp_err_t eeprom_io_write_paged(uint16_t addr, const uint8_t *data, size_t len);
esp_err_t eeprom_io_read_bytes(uint16_t addr, uint8_t *data, size_t len);
esp_err_t eeprom_state_load_locked(void);
esp_err_t eeprom_state_persist_locked(void);
