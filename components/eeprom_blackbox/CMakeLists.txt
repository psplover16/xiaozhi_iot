idf_component_register(
    SRCS "eeprom_blackbox.c" "eeprom_io.c" "eeprom_state.c"
    INCLUDE_DIRS "include"
    REQUIRES board_config board_bsp freertos heap
)