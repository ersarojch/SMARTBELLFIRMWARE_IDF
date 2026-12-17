#pragma once

typedef enum { ESP_LOG_NONE, ESP_LOG_ERROR, ESP_LOG_WARN, ESP_LOG_INFO, ESP_LOG_DEBUG, ESP_LOG_VERBOSE } esp_log_level_t;

void esp_log_level_set(const char *tag, esp_log_level_t level);

#ifdef SMARTBELL_TEST_LOG_CAPTURE
__attribute__((format(printf, 2, 3))) void host_log(const char *tag, const char *format, ...);
#else
static inline __attribute__((format(printf, 2, 3))) void host_log(const char *tag, const char *format, ...)
{
    (void)tag;
    (void)format;
}
#endif

#define ESP_LOGE(...) host_log(__VA_ARGS__)
#define ESP_LOGW(...) host_log(__VA_ARGS__)
#define ESP_LOGI(...) host_log(__VA_ARGS__)
#define ESP_LOGD(...) host_log(__VA_ARGS__)
