idf_component_register(SRCS "bell_profiles.c"
                       INCLUDE_DIRS "include"
                       REQUIRES bell_config bell_json esp_common
                       PRIV_REQUIRES bell_storage log nvs_flash pthread)
