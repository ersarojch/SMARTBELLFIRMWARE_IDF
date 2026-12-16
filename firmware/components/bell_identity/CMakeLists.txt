idf_component_register(SRCS "bell_identity.c"
                       INCLUDE_DIRS "include"
                       REQUIRES esp_common
                       PRIV_REQUIRES bell_config esp_hw_support log)
