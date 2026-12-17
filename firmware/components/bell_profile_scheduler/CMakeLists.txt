idf_component_register(SRCS "bell_profile_scheduler.c"
                       INCLUDE_DIRS "include"
                       REQUIRES bell_profiles rtc_driver
                       PRIV_REQUIRES bell_config bell_date bell_json bell_storage log nvs_flash)
