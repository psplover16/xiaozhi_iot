idf_component_register(SRCS "board_bsp.c" "board_i2c.c" "time_sync.c" "test/test_board_bsp.c" "test/test_phase0_types.c"
                       INCLUDE_DIRS "include" "../board_config/include"
                       REQUIRES board_config lwip esp_timer driver esp_driver_gpio esp_driver_i2c esp_driver_i2s esp_driver_spi esp_psram unity
                       WHOLE_ARCHIVE)
