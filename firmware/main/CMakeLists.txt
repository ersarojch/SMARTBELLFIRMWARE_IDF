idf_component_register(SRCS "main.c"
                       PRIV_REQUIRES bell_ble bell_config bell_holidays bell_identity bell_output bell_profile_scheduler bell_profiles bell_schedule bell_scheduler bell_security bell_storage esp_app_format esp_system freertos log
                                     rtc_driver uart_transport)

if(CONFIG_SMARTBELL_BELL_OUTPUT_TEST)
    target_sources(${COMPONENT_LIB} PRIVATE "bell_output_test.c")
endif()
