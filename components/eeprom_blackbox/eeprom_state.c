/**
 * @file eeprom_state.c
 * @brief G-01 EEPROM config-partition retirement: persist only record_count
 *        state (primary+backup). Legacy sys_config v1 in EEPROM is parsed
 *        solely to recover record_count; settings themselves live in NVS.
 *        Full layout migration is G-03.
 */
#include "eeprom_priv.h"
#include <string.h>
#include "board_bsp.h"
#include "esp_log.h"

static const char *TAG = "eeprom_state";
#define STATE_PRIMARY_ADDR (EEPROM_CONFIG_ADDR)
#define STATE_BACKUP_ADDR  (EEPROM_CONFIG_ADDR + 0x0100U)
#define STATE_MAGIC        0x585A5354UL /* "XZST" */

typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint16_t record_count;
    uint16_t reserved;
    uint32_t crc32;
} eeprom_state_t;

static bool state_valid(const eeprom_state_t *st)
{
    return st->magic == STATE_MAGIC && st->record_count <= EEPROM_MAX_RECORDS &&
           st->crc32 == board_calc_crc32((const uint8_t *)st,
                                         offsetof(eeprom_state_t, crc32));
}

esp_err_t eeprom_state_persist_locked(void)
{
    eeprom_state_t st = {.magic = STATE_MAGIC,
                         .record_count = s_eeprom_ctx.record_count,
                         .reserved = 0U,
                         .crc32 = 0U};
    st.crc32 = board_calc_crc32((const uint8_t *)&st, offsetof(eeprom_state_t, crc32));
    esp_err_t err = eeprom_io_write_paged(STATE_PRIMARY_ADDR,
                                          (const uint8_t *)&st, sizeof(st));
    if (err != ESP_OK) {
        return err;
    }
    return eeprom_io_write_paged(STATE_BACKUP_ADDR,
                                 (const uint8_t *)&st, sizeof(st));
}

static bool read_state(uint16_t addr, eeprom_state_t *st)
{
    return eeprom_io_read_bytes(addr, (uint8_t *)st, sizeof(*st)) == ESP_OK &&
           state_valid(st);
}

static bool read_legacy_record_count(uint16_t addr, uint16_t *out_count)
{
    sys_config_legacy_v1_t old;
    if (eeprom_io_read_bytes(addr, (uint8_t *)&old, sizeof(old)) != ESP_OK) {
        return false;
    }
    if (old.magic != SYS_CONFIG_MAGIC || old.record_count > EEPROM_MAX_RECORDS ||
        old.crc32 != board_calc_crc32((const uint8_t *)&old,
                                      offsetof(sys_config_legacy_v1_t, crc32))) {
        return false;
    }
    *out_count = old.record_count;
    return true;
}

esp_err_t eeprom_state_load_locked(void)
{
    eeprom_state_t st;
    if (read_state(STATE_PRIMARY_ADDR, &st) || read_state(STATE_BACKUP_ADDR, &st)) {
        s_eeprom_ctx.record_count = st.record_count;
        return eeprom_state_persist_locked();
    }
    uint16_t legacy_count = 0U;
    if (read_legacy_record_count(STATE_PRIMARY_ADDR, &legacy_count) ||
        read_legacy_record_count(STATE_BACKUP_ADDR, &legacy_count)) {
        ESP_LOGW(TAG, "Retiring EEPROM config partition; kept record_count=%u, "
                      "settings single truth is NVS sys_config_t", legacy_count);
        s_eeprom_ctx.record_count = legacy_count;
        return eeprom_state_persist_locked();
    }
    ESP_LOGW(TAG, "No valid EEPROM state, initializing record_count=0");
    s_eeprom_ctx.record_count = 0U;
    return eeprom_state_persist_locked();
}
