/**
 * @file board_i2c.c
 * @brief Thread-safe I2C0 Master Bus initialization and transaction proxies.
 */

#include <string.h>
#include <stdbool.h>
#include <stdint.h>
#include "esp_log.h"
#include "esp_err.h"
#include "driver/i2c_master.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "board_config.h"
#include "board_bsp_priv.h"

static const char *TAG = "board_i2c";

#define I2C_DEV_CACHE_SIZE          8
#define I2C_BUS_TIMEOUT_MS          100
#define I2C_BUS_FREQ_HZ             400000

typedef struct {
    uint8_t dev_addr;
    i2c_master_dev_handle_t handle;
} i2c_dev_slot_t;

static i2c_master_bus_handle_t s_i2c_bus_handle = NULL;
static i2c_dev_slot_t s_i2c_dev_slots[I2C_DEV_CACHE_SIZE];
static size_t s_i2c_dev_count = 0;

static esp_err_t get_or_add_i2c_device(uint8_t dev_addr, i2c_master_dev_handle_t *out_handle)
{
    if (out_handle == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_i2c_bus_handle == NULL) {
        ESP_LOGE(TAG, "I2C bus not initialized");
        return ESP_ERR_INVALID_STATE;
    }

    for (size_t i = 0; i < s_i2c_dev_count; i++) {
        if (s_i2c_dev_slots[i].dev_addr == dev_addr) {
            *out_handle = s_i2c_dev_slots[i].handle;
            return ESP_OK;
        }
    }

    if (s_i2c_dev_count >= I2C_DEV_CACHE_SIZE) {
        ESP_LOGE(TAG, "I2C device cache full (max %d)", I2C_DEV_CACHE_SIZE);
        return ESP_ERR_NO_MEM;
    }

    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = dev_addr,
        .scl_speed_hz = I2C_BUS_FREQ_HZ,
    };

    i2c_master_dev_handle_t new_handle = NULL;
    esp_err_t err = i2c_master_bus_add_device(s_i2c_bus_handle, &dev_cfg, &new_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to add I2C dev 0x%02X: %s", dev_addr, esp_err_to_name(err));
        return err;
    }

    s_i2c_dev_slots[s_i2c_dev_count].dev_addr = dev_addr;
    s_i2c_dev_slots[s_i2c_dev_count].handle = new_handle;
    s_i2c_dev_count++;

    *out_handle = new_handle;
    return ESP_OK;
}

esp_err_t board_bsp_i2c_init(void)
{
    i2c_master_bus_config_t bus_cfg = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = (gpio_num_t)BOARD_PIN_I2C_SDA,
        .scl_io_num = (gpio_num_t)BOARD_PIN_I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .intr_priority = 0,
        .trans_queue_depth = 0,
        .flags.enable_internal_pullup = 1,
    };

    esp_err_t err = i2c_new_master_bus(&bus_cfg, &s_i2c_bus_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to initialize I2C master bus: %s", esp_err_to_name(err));
        return err;
    }

    const uint8_t core_dev_addrs[] = {
        I2C_ADDR_OLED,
        I2C_ADDR_GY30,
        I2C_ADDR_DS3231,
        I2C_ADDR_EEPROM,
        I2C_ADDR_SHT41,
        I2C_ADDR_SGP41
    };
    for (size_t i = 0; i < sizeof(core_dev_addrs); i++) {
        i2c_master_dev_handle_t dev_h = NULL;
        (void)get_or_add_i2c_device(core_dev_addrs[i], &dev_h);
    }

    return ESP_OK;
}

esp_err_t board_i2c_write(uint8_t dev_addr, const uint8_t *data, size_t len)
{
    if (data == NULL || len == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    SemaphoreHandle_t mutex = board_get_i2c_mutex();
    if (mutex == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    if (xSemaphoreTake(mutex, pdMS_TO_TICKS(I2C_BUS_TIMEOUT_MS)) != pdTRUE) {
        ESP_LOGE(TAG, "I2C bus mutex take timeout on write to 0x%02X", dev_addr);
        return ESP_ERR_TIMEOUT;
    }

    i2c_master_dev_handle_t dev_handle = NULL;
    esp_err_t err = get_or_add_i2c_device(dev_addr, &dev_handle);
    if (err == ESP_OK) {
        err = i2c_master_transmit(dev_handle, data, len, I2C_BUS_TIMEOUT_MS);
    }

    xSemaphoreGive(mutex);
    return err;
}

esp_err_t board_i2c_read(uint8_t dev_addr, uint8_t *data, size_t len)
{
    if (data == NULL || len == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    SemaphoreHandle_t mutex = board_get_i2c_mutex();
    if (mutex == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    if (xSemaphoreTake(mutex, pdMS_TO_TICKS(I2C_BUS_TIMEOUT_MS)) != pdTRUE) {
        ESP_LOGE(TAG, "I2C bus mutex take timeout on read from 0x%02X", dev_addr);
        return ESP_ERR_TIMEOUT;
    }

    i2c_master_dev_handle_t dev_handle = NULL;
    esp_err_t err = get_or_add_i2c_device(dev_addr, &dev_handle);
    if (err == ESP_OK) {
        err = i2c_master_receive(dev_handle, data, len, I2C_BUS_TIMEOUT_MS);
    }

    xSemaphoreGive(mutex);
    return err;
}

esp_err_t board_i2c_write_read(uint8_t dev_addr, const uint8_t *tx_data, size_t tx_len,
                               uint8_t *rx_data, size_t rx_len)
{
    if (tx_data == NULL || tx_len == 0 || rx_data == NULL || rx_len == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    SemaphoreHandle_t mutex = board_get_i2c_mutex();
    if (mutex == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    if (xSemaphoreTake(mutex, pdMS_TO_TICKS(I2C_BUS_TIMEOUT_MS)) != pdTRUE) {
        ESP_LOGE(TAG, "I2C bus mutex take timeout on write_read to 0x%02X", dev_addr);
        return ESP_ERR_TIMEOUT;
    }

    i2c_master_dev_handle_t dev_handle = NULL;
    esp_err_t err = get_or_add_i2c_device(dev_addr, &dev_handle);
    if (err == ESP_OK) {
        err = i2c_master_transmit_receive(dev_handle, tx_data, tx_len, rx_data, rx_len, I2C_BUS_TIMEOUT_MS);
    }

    xSemaphoreGive(mutex);
    return err;
}

bool board_i2c_is_device_online(uint8_t dev_addr)
{
    if (s_i2c_bus_handle == NULL) {
        return false;
    }

    SemaphoreHandle_t mutex = board_get_i2c_mutex();
    if (mutex != NULL && xSemaphoreTake(mutex, pdMS_TO_TICKS(I2C_BUS_TIMEOUT_MS)) == pdTRUE) {
        esp_err_t ret = i2c_master_probe(s_i2c_bus_handle, dev_addr, I2C_BUS_TIMEOUT_MS);
        xSemaphoreGive(mutex);
        return (ret == ESP_OK);
    }
    return false;
}
