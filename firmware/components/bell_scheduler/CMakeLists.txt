idf_component_register(SRCS "bell_scheduler.c"
                       INCLUDE_DIRS "include"
                       REQUIRES esp_common rtc_driver
                       PRIV_REQUIRES bell_config bell_holidays bell_output bell_profile_scheduler bell_profiles bell_schedule esp_timer freertos log pthread)
