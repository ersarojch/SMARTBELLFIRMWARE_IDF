#include <assert.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "bell_nvs_host_mock.h"
#include "bell_storage.h"
#include "esp_gap_ble_api.h"
#include "test_case.h"
#include "bell_security_runtime.c"

static char logs[4096];
static size_t log_length;
static unsigned task_creates;
static int level = !BELL_SECURITY_RESET_ACTIVE_LEVEL;

void host_log(const char *tag, const char *format, ...)
{
    (void)tag;
    va_list values;
    va_start(values, format);
    int written = vsnprintf(logs + log_length, sizeof(logs) - log_length, format, values);
    va_end(values);
    assert(written >= 0 && (size_t)written + 1 < sizeof(logs) - log_length);
    log_length += (size_t)written;
    logs[log_length++] = '\n';
    logs[log_length] = '\0';
}

esp_err_t gpio_config(const gpio_config_t *config)
{
    assert(config->pin_bit_mask == (1ULL << BELL_SECURITY_RESET_GPIO));
    assert(config->mode == GPIO_MODE_INPUT);
    assert(config->pull_up_en == (BELL_SECURITY_RESET_ACTIVE_LEVEL ? GPIO_PULLUP_DISABLE : GPIO_PULLUP_ENABLE));
    assert(config->pull_down_en == (BELL_SECURITY_RESET_ACTIVE_LEVEL ? GPIO_PULLDOWN_ENABLE : GPIO_PULLDOWN_DISABLE));
    return ESP_OK;
}

int gpio_get_level(int gpio)
{
    assert(gpio == BELL_SECURITY_RESET_GPIO);
    return level;
}

TaskHandle_t xTaskCreateStatic(void (*entry)(void *), const char *name, uint32_t stack_bytes, void *arg,
                               UBaseType_t priority, StackType_t *stack, StaticTask_t *buffer)
{
    assert(entry != NULL && strcmp(name, "bell_security") == 0 && arg == NULL);
    assert(stack_bytes == sizeof(monitor_stack) && priority == MONITOR_PRIORITY && stack && buffer);
    ++task_creates;
    return buffer;
}

int64_t esp_timer_get_time(void) { abort(); }
TickType_t xTaskGetTickCount(void) { abort(); }
void vTaskDelayUntil(TickType_t *last_wake, TickType_t interval) { (void)last_wake; (void)interval; abort(); }
void esp_restart(void) { abort(); }

static void init_security(void)
{
    mock_nvs_pairpin = (mock_nvs_scalar_t){.type = NVS_TYPE_U32, .value = 571};
    mock_nvs_needchg = (mock_nvs_scalar_t){.type = NVS_TYPE_U8, .value = 0};
    assert(bell_storage_init() == ESP_OK && bell_security_init() == ESP_OK);
}

static void test_security_authentication_modes(void)
{
    uint8_t required = ESP_LE_AUTH_REQ_SC_MITM_BOND;
    assert(bell_security_accepts_auth_mode(required));
    assert(!bell_security_accepts_auth_mode(0));
    for (unsigned i = 0; i < 8; ++i) {
        uint8_t mask = 1U << i;
        if (required & mask) {
            assert(!bell_security_accepts_auth_mode(required & ~mask));
        }
    }
}

static void test_mocked_recovery_button_and_restart_deadline(void)
{
    init_security();
    const char profiles[] = "{\"active_profile_id\":1,\"profiles\":[]}";
    mock_nvs_profiles = profiles;
    mock_nvs_holidays = "[]";
    mock_nvs_list_exists = true;
    strcpy(mock_nvs_list, "[]");
    assert(bell_security_start_monitor(NULL) == ESP_OK && bell_security_start_monitor(NULL) == ESP_OK);
    assert(task_creates == 1);
    bell_security_button_t button = {0};
    poll_recovery_button(&button, 50);
    assert(button.armed);
    level = BELL_SECURITY_RESET_ACTIVE_LEVEL;
    poll_recovery_button(&button, 100);
    poll_recovery_button(&button, 150);
    assert(strstr(logs, "PIN recovery button pressed") != NULL);
    level = !BELL_SECURITY_RESET_ACTIVE_LEVEL;
    poll_recovery_button(&button, 600);
    poll_recovery_button(&button, 650);
    assert(strstr(logs, "PIN recovery button released") != NULL && mock_nvs_security_commits == 0);

    int64_t hold = BELL_SECURITY_RESET_HOLD_MS + BELL_SECURITY_BUTTON_DEBOUNCE_MS;
    level = BELL_SECURITY_RESET_ACTIVE_LEVEL;
    poll_recovery_button(&button, 1000);
    poll_recovery_button(&button, 1000 + hold - 1);
    assert(mock_nvs_security_commits == 0 && !bell_security_restart_pending());
    poll_recovery_button(&button, 1000 + hold);
    poll_recovery_button(&button, 1200 + hold);
    assert(mock_nvs_pending.value == BELL_SECURITY_LEGACY_FACTORY_PIN && mock_nvs_security_commits == 1);
    assert(!bell_security_restart_due(1399 + hold) && bell_security_restart_due(1400 + hold));
    assert(mock_nvs_profiles == profiles && strcmp(mock_nvs_holidays, "[]") == 0 && strcmp(mock_nvs_list, "[]") == 0);
    assert(strstr(logs, "000571") == NULL);
}

static void test_pairing_secrets_absent_from_logs(void)
{
    const char *new_pin = strcmp(BELL_SECURITY_FACTORY_PIN_TEXT, "052741") == 0 ? "052742" : "052741";
    init_security();
    assert(strcmp(bell_security_stage_pin_change("951246", "052741"), "Current PIN incorrect") == 0);
    assert(bell_security_stage_pin_change("000571", new_pin) == NULL);
    bell_security_pin_reply_ready(true, 50);
    assert(strstr(logs, "PIN change acknowledgment queued") != NULL);
    assert(strstr(logs, "000571") == NULL && strstr(logs, new_pin) == NULL && strstr(logs, "951246") == NULL);
}

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "logs") == 0) {
        RUN_CASE(test_pairing_secrets_absent_from_logs);
        return 0;
    }
    assert(argc == 1);
    RUN_CASE(test_security_authentication_modes);
    RUN_CASE(test_mocked_recovery_button_and_restart_deadline);
}
