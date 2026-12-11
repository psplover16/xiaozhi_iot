/** @file eeprom_io.c @brief T-02-01 paged EEPROM IO：整顆 32KB、slot i
 * 位址 i*32（起始 0x0000，舊 0x0400 偏移已廢止）。單筆 32B 永不跨
 * 64B 頁（addr%64 為 0 或 32），一次 I2C 交易寫完（2B 位址+32B），
 * 之後延遲 6ms >= tWR 上限 5ms 等待晶片內部寫入週期。 */
#include "eeprom_priv.h"
#include <string.h>
#include "board_config.h"
#include "esp_log.h"
#include "freertos/task.h"

static const char *TAG = "eeprom_io";
/* Sequential read chunk: 開機掃描以 512B/交易讀完整顆（64 交易，
 * 較 128B 的 256 交易少 4 倍 overhead）；chunk 永不跨 32KB 尾端
 * 回捲（read_bytes 邊界檢查），頁邊界對讀取無限制。400kHz 下
 * 資料時間約 0.74s，<10ms 二分搜尋目標在 G-03 狀態機下不成立，
 * 待硬體實測（見 eeprom_search.c 說明）。 */
#define EEPROM_READ_CHUNK_BYTES 512U

static esp_err_t default_write(uint16_t mem_addr, const uint8_t *data, size_t len)
{
    if (data == NULL || len == 0U || len > EEPROM_PAGE_SIZE) {
        return ESP_ERR_INVALID_ARG;
    }
    uint8_t tx_buf[2U + EEPROM_PAGE_SIZE];
    tx_buf[0] = (uint8_t)(mem_addr >> 8);
    tx_buf[1] = (uint8_t)mem_addr;
    memcpy(&tx_buf[2], data, len);
    return board_i2c_write(I2C_ADDR_EEPROM, tx_buf, 2U + len);
}

static esp_err_t default_read(uint16_t mem_addr, uint8_t *data, size_t len)
{
    if (data == NULL || len == 0U) {
        return ESP_ERR_INVALID_ARG;
    }
    uint8_t addr_buf[2] = {(uint8_t)(mem_addr >> 8), (uint8_t)mem_addr};
    return board_i2c_write_read(I2C_ADDR_EEPROM, addr_buf, 2U, data, len);
}

esp_err_t eeprom_io_default_write(uint16_t a, const uint8_t *d, size_t l)
{
    return default_write(a, d, l);
}

esp_err_t eeprom_io_default_read(uint16_t a, uint8_t *d, size_t l)
{
    return default_read(a, d, l);
}

esp_err_t eeprom_io_write_paged(uint16_t mem_addr, const uint8_t *data, size_t total_len)
{
    if (data == NULL || total_len == 0U ||
        (uint32_t)mem_addr + (uint32_t)total_len > EEPROM_TOTAL_BYTES) {
        return ESP_ERR_INVALID_ARG;
    }
    size_t offset = 0U;
    while (offset < total_len) {
        uint16_t cur = (uint16_t)(mem_addr + offset);
        size_t space = EEPROM_PAGE_SIZE - (cur % EEPROM_PAGE_SIZE);
        size_t chunk = (total_len - offset < space) ? (total_len - offset) : space;
        esp_err_t err = s_eeprom_ctx.wr_fn(cur, &data[offset], chunk);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Page write failed at 0x%04X: %s", cur, esp_err_to_name(err));
            return err;
        }
        TickType_t ticks = pdMS_TO_TICKS(6);
        vTaskDelay(ticks ? ticks : 1);
        offset += chunk;
    }
    return ESP_OK;
}

esp_err_t eeprom_io_read_bytes(uint16_t mem_addr, uint8_t *data, size_t total_len)
{
    if (data == NULL || total_len == 0U ||
        (uint32_t)mem_addr + (uint32_t)total_len > EEPROM_TOTAL_BYTES) {
        return ESP_ERR_INVALID_ARG;
    }
    size_t offset = 0U;
    while (offset < total_len) {
        size_t chunk = (total_len - offset < EEPROM_READ_CHUNK_BYTES)
                           ? (total_len - offset) : EEPROM_READ_CHUNK_BYTES;
        esp_err_t err = s_eeprom_ctx.rd_fn((uint16_t)(mem_addr + offset),
                                           &data[offset], chunk);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Read failed at 0x%04X: %s",
                     (unsigned)(mem_addr + offset), esp_err_to_name(err));
            return err;
        }
        offset += chunk;
    }
    return ESP_OK;
}
