# Apply the saved version before ESP-IDF compiles the app descriptor.
if(NOT CONFIG_APP_PROJECT_VER_FROM_CONFIG)
    string(LENGTH "${CONFIG_SMARTBELL_FIRMWARE_VERSION}" smartbell_version_length)
    if(smartbell_version_length GREATER 31 OR NOT CONFIG_SMARTBELL_FIRMWARE_VERSION MATCHES "^[A-Za-z0-9._+-]+$")
        # Reject the build during compilation so menuconfig can still correct the value.
        idf_build_set_property(COMPILE_DEFINITIONS "SMARTBELL_INVALID_FIRMWARE_VERSION" APPEND)
    else()
        idf_build_set_property(PROJECT_VER "${CONFIG_SMARTBELL_FIRMWARE_VERSION}")
    endif()
    unset(smartbell_version_length)
endif()
