idf_component_register(SRCS "bell_output.c"
                       INCLUDE_DIRS "include"
                       REQUIRES esp_common
                       PRIV_REQUIRES bell_config esp_driver_gpio esp_timer log pthread)
