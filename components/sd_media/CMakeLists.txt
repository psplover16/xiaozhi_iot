idf_component_register(
    SRCS "sd_media.c" "sd_media_wav.c" "sd_media_mp3.c"
         "sd_media_logger.c" "sd_media_legacy.c" "sd_media_mem.c" "sd_log_format.c"
    INCLUDE_DIRS "include"
    REQUIRES board_config board_bsp fatfs sdmmc driver esp_driver_i2s freertos heap
)
