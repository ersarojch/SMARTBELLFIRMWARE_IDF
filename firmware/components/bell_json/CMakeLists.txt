idf_component_register(SRCS "bell_json.c"
                       INCLUDE_DIRS "include"
                       REQUIRES json
                       PRIV_REQUIRES bell_config pthread)
