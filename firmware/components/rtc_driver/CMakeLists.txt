idf_component_register(SRCS "rtc_driver.c"
                       INCLUDE_DIRS "include"
                       REQUIRES esp_common
                       PRIV_REQUIRES bell_config i2c_bus pthread)
