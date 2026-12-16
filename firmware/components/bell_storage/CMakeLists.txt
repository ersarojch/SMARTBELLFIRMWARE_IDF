idf_component_register(SRCS "bell_storage.c"
                       INCLUDE_DIRS "include"
                       REQUIRES esp_common
                       PRIV_REQUIRES log nvs_flash pthread)
