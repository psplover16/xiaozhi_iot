idf_component_register(
    SRCS "system_types.c" "seq_record.c"
    INCLUDE_DIRS "include"
    REQUIRES freertos esp_rom
)
