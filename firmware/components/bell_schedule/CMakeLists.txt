idf_component_register(SRCS "bell_schedule.c" "schedule_json.c"
                       INCLUDE_DIRS "include"
                       REQUIRES bell_config bell_json esp_common
                       PRIV_REQUIRES bell_date bell_profiles bell_storage log nvs_flash)
