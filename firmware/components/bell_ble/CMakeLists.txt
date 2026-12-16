idf_component_register(SRCS "bell_ble.c" "bell_ble_transfer.c"
                       INCLUDE_DIRS "include"
                       PRIV_INCLUDE_DIRS "private"
                       REQUIRES esp_common
                       PRIV_REQUIRES bell_commands bell_config bell_identity bell_security bt esp_system esp_timer freertos log)
