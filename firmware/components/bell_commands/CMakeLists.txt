idf_component_register(SRCS "bell_commands.c" "profile_scheduler_commands.c"
                       INCLUDE_DIRS "include"
                       REQUIRES esp_common
                       PRIV_REQUIRES bell_config bell_date bell_holidays bell_json bell_output bell_profile_scheduler bell_profiles bell_schedule bell_scheduler bell_security rtc_driver)
