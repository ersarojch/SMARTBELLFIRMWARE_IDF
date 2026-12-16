idf_component_register(SRCS "uart_transport.c"
                       INCLUDE_DIRS "include"
                       REQUIRES esp_common
                       PRIV_REQUIRES bell_commands bell_config esp_driver_uart freertos log)
