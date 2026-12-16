idf_component_register(SRCS "bell_security.c" "bell_security_bluedroid.c" "bell_security_runtime.c"
                       INCLUDE_DIRS "include"
                       PRIV_INCLUDE_DIRS "private"
                       REQUIRES esp_common
                       PRIV_REQUIRES bell_config bell_storage bt esp_driver_gpio esp_system esp_timer freertos log nvs_flash pthread)
