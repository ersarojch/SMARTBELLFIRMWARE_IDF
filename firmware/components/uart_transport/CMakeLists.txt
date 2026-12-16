set(uart_sources)
if(CONFIG_SMARTBELL_UART_JSON)
    set(uart_sources "uart_transport.c")
endif()

idf_component_register(SRCS ${uart_sources}
                       INCLUDE_DIRS "include"
                       REQUIRES esp_common
                       PRIV_REQUIRES bell_commands bell_config esp_driver_uart freertos log)
