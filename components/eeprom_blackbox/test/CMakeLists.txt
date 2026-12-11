idf_component_register(
    SRCS "test_eeprom_blackbox.c" "test_eeprom_search.c" "test_phase2_storage.c"
    INCLUDE_DIRS "."
    REQUIRES unity eeprom_blackbox board_config sd_media heap
)
