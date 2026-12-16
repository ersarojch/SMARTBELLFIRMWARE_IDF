#include "bell_security.h"

#include <pthread.h>
#include <stdatomic.h>
#include <string.h>

#include "bell_config.h"
#include "bell_security_runtime.h"
#include "bell_storage.h"
#include "esp_log.h"
#include "nvs.h"

typedef enum {
    SECURITY_UNINITIALIZED,
    SECURITY_BOOT_PENDING,
    SECURITY_READY,
    SECURITY_PIN_STAGED,
    SECURITY_RESTART_SCHEDULED,
    SECURITY_WRITE_UNCERTAIN,
} security_phase_t;

enum {
    MAX_PASSKEY = 999999,
    // Legacy images can leave pending=0 to mean idle.
    PENDING_ZERO_PASSKEY = MAX_PASSKEY + 1,
};

static const char *const TAG = "SECURITY";
static const char name_space[] = "bellsec";
static const char active_key[] = "pairpin";
static const char pending_key[] = "pending";
static const char required_key[] = "needchg";
static _Atomic security_phase_t phase;
static pthread_mutex_t pin_mutex = PTHREAD_MUTEX_INITIALIZER;
// Set during startup before any application session or button polling task.
static bool require_pin_change = true;
static uint32_t factory_pin;
static uint32_t active_pin;
static uint32_t persisted_pending;
static int64_t restart_at_ms;

static bool known_read(esp_err_t error)
{
    return error == ESP_OK || error == ESP_ERR_NVS_NOT_FOUND;
}

static bool parse_pin(const char *text, uint32_t *pin)
{
    if (strlen(text) != 6) {
        return false;
    }
    uint32_t value = 0;
    for (size_t i = 0; i < 6; ++i) {
        if (text[i] < '0' || text[i] > '9') {
            return false;
        }
        value = value * 10 + (uint32_t)(text[i] - '0');
    }
    *pin = value;
    return true;
}

static bool is_factory_pin(uint32_t pin)
{
    return pin == factory_pin || pin == BELL_SECURITY_LEGACY_FACTORY_PIN;
}

static esp_err_t seed_factory_pin(bool staged)
{
    const bool use_marker = staged || factory_pin != BELL_SECURITY_LEGACY_FACTORY_PIN;
    esp_err_t error = ESP_OK;
    // Record setup before writing a custom PIN so even a new build can resume it safely.
    if (use_marker && !staged) {
        error = bell_storage_write_u32(name_space, pending_key, BELL_SECURITY_LEGACY_FACTORY_PIN, NULL);
    }
    if (error == ESP_OK && use_marker) {
        error = bell_storage_write_u8(name_space, required_key, 1);
    }
    if (error == ESP_OK) {
        error = bell_storage_write_u32(name_space, active_key, factory_pin, NULL);
    }
    if (error == ESP_OK) {
        error = use_marker ? bell_storage_erase_key(name_space, pending_key) :
                             bell_storage_write_u8(name_space, required_key, 1);
    }
    return error;
}

esp_err_t bell_security_init(void)
{
    if (phase == SECURITY_READY || phase == SECURITY_BOOT_PENDING) {
        return ESP_OK;
    }
    if (phase != SECURITY_UNINITIALIZED) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!parse_pin(BELL_SECURITY_FACTORY_PIN_TEXT, &factory_pin)) {
        ESP_LOGE(TAG, "Factory pairing PIN must contain exactly six digits");
        return ESP_ERR_INVALID_ARG;
    }

    uint32_t pin = 0;
    uint32_t pending = 0;
    uint8_t flag = 0;
    esp_err_t pin_result = bell_storage_read_u32(name_space, active_key, &pin);
    esp_err_t pending_result = bell_storage_read_u32(name_space, pending_key, &pending);
    esp_err_t flag_result = bell_storage_read_u8(name_space, required_key, &flag);
    if (!known_read(pin_result) || !known_read(pending_result) || !known_read(flag_result)) {
        ESP_LOGE(TAG, "Security NVS unreadable; BLE disabled");
        return !known_read(pin_result) ? pin_result : !known_read(pending_result) ? pending_result : flag_result;
    }
    if (pin > MAX_PASSKEY || pending > PENDING_ZERO_PASSKEY || flag > 1) {
        ESP_LOGE(TAG, "Invalid stored pairing configuration; BLE disabled");
        return ESP_ERR_INVALID_STATE;
    }

    if (pin_result == ESP_ERR_NVS_NOT_FOUND) {
        bool setup_staged = pending_result == ESP_OK && pending == BELL_SECURITY_LEGACY_FACTORY_PIN &&
                            (flag_result == ESP_ERR_NVS_NOT_FOUND || flag == 1);
        if (!setup_staged && (pending_result == ESP_OK || flag_result == ESP_OK)) {
            ESP_LOGE(TAG, "Pairing PIN missing from existing security configuration");
            return ESP_ERR_INVALID_STATE;
        }
        esp_err_t error = seed_factory_pin(setup_staged);
        if (error != ESP_OK) {
            ESP_LOGE(TAG, "Initial security configuration could not be committed: %s", esp_err_to_name(error));
            return error;
        }
        pin = factory_pin;
        pending = 0;
        flag = 1;
        flag_result = ESP_OK;
    }
    active_pin = pin;
    require_pin_change = is_factory_pin(pin) || flag == 1;
    if (pending != 0) {
        persisted_pending = pending;
        phase = SECURITY_BOOT_PENDING;
        ESP_LOGI(TAG, "Pending PIN change detected");
        return ESP_OK;
    }
    if (is_factory_pin(pin) && flag_result == ESP_ERR_NVS_NOT_FOUND) {
        esp_err_t error = bell_storage_write_u8(name_space, required_key, 1);
        if (error != ESP_OK) {
            ESP_LOGE(TAG, "Mandatory PIN-change flag could not be committed: %s", esp_err_to_name(error));
            return error;
        }
    }

    phase = SECURITY_READY;
    ESP_LOGI(TAG, "Pairing configuration loaded; PIN change required: %s", require_pin_change ? "true" : "false");
    return ESP_OK;
}

esp_err_t bell_security_apply_pending(esp_err_t (*revoke_bonds)(void))
{
    if (phase == SECURITY_READY) {
        return ESP_OK;
    }
    if (phase != SECURITY_BOOT_PENDING || revoke_bonds == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t error = revoke_bonds();
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "Previous bonds could not be cleared; pending PIN retained: %s", esp_err_to_name(error));
        return error;
    }
    ESP_LOGI(TAG, "Previous bonds cleared");

    uint32_t pin = persisted_pending == PENDING_ZERO_PASSKEY ? 0 : persisted_pending;
    // The original factory value marks recovery even when a different build completes it.
    if (persisted_pending == BELL_SECURITY_LEGACY_FACTORY_PIN) {
        pin = factory_pin;
    }
    bool required = is_factory_pin(pin);
    error = bell_storage_write_u32(name_space, active_key, pin, NULL);
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "Could not persist the active PIN: %s", esp_err_to_name(error));
        return error;
    }
    error = bell_storage_write_u8(name_space, required_key, required);
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "Could not persist the PIN-change requirement: %s", esp_err_to_name(error));
        return error;
    }
    error = bell_storage_erase_key(name_space, pending_key);
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "Could not clear the completed pending PIN record: %s", esp_err_to_name(error));
        return error;
    }
    active_pin = pin;
    require_pin_change = required;
    persisted_pending = 0;
    phase = SECURITY_READY;
    ESP_LOGI(TAG, "New PIN committed");
    ESP_LOGI(TAG, "PIN change required: %s", required ? "true" : "false");
    return ESP_OK;
}

bool bell_security_is_ready(void)
{
    return phase == SECURITY_READY;
}

bool bell_security_pin_change_required(void)
{
    return require_pin_change;
}

esp_err_t bell_security_get_passkey(uint32_t *passkey)
{
    if (passkey == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!bell_security_is_ready()) {
        return ESP_ERR_INVALID_STATE;
    }
    *passkey = active_pin;
    return ESP_OK;
}

static esp_err_t store_pending_pin(uint32_t pin)
{
    bell_storage_stage_t stage;
    uint32_t pending = pin == 0 ? PENDING_ZERO_PASSKEY : pin;
    esp_err_t error = bell_storage_write_u32(name_space, pending_key, pending, &stage);
    if (error != ESP_OK &&
        (error == ESP_ERR_NVS_INVALID_STATE || stage == BELL_STORAGE_COMMIT ||
         (stage == BELL_STORAGE_WRITE && error != ESP_ERR_NVS_NOT_ENOUGH_SPACE))) {
        phase = SECURITY_WRITE_UNCERTAIN;
        ESP_LOGW(TAG, "PIN storage outcome uncertain; restart required");
    }
    return error;
}

static const char *stage_pin_change_locked(const char *current, const char *requested)
{
    if (bell_security_restart_pending() || phase == SECURITY_BOOT_PENDING) {
        return "Reboot already scheduled";
    }
    if (phase != SECURITY_READY) {
        return "Security NVS unavailable";
    }
    if (current == NULL || requested == NULL) {
        return "Use 6-digit PIN strings";
    }
    uint32_t current_pin, new_pin;
    if (!parse_pin(current, &current_pin) || !parse_pin(requested, &new_pin)) {
        return "Invalid six-digit PIN";
    }
    if (current_pin != active_pin) {
        return "Current PIN incorrect";
    }
    ESP_LOGI(TAG, "Current PIN validated");
    if (new_pin == active_pin) {
        return "New PIN must differ";
    }
    if (is_factory_pin(new_pin)) {
        return "Choose a non-default PIN";
    }
    esp_err_t error = store_pending_pin(new_pin);
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "Unable to stage PIN in flash: %s", esp_err_to_name(error));
        return "Unable to stage PIN in flash";
    }
    phase = SECURITY_PIN_STAGED;
    ESP_LOGI(TAG, "New PIN staged successfully");
    return NULL;
}

const char *bell_security_stage_pin_change(const char *current, const char *requested)
{
    ESP_LOGI(TAG, "PIN change request received");
    if (pthread_mutex_lock(&pin_mutex) != 0) {
        return "Security NVS unavailable";
    }
    const char *message = stage_pin_change_locked(current, requested);
    pthread_mutex_unlock(&pin_mutex);
    if (message != NULL) {
        ESP_LOGW(TAG, "PIN change rejected: %s", message);
    }
    return message;
}

static void schedule_restart(int64_t now_ms, int delay_ms)
{
    restart_at_ms = now_ms + delay_ms;
    phase = SECURITY_RESTART_SCHEDULED;
    ESP_LOGI(TAG, "Restart scheduled in %d ms", delay_ms);
}

void bell_security_pin_reply_ready(bool cached, int64_t now_ms)
{
    if (phase != SECURITY_PIN_STAGED || pthread_mutex_lock(&pin_mutex) != 0) {
        return;
    }
    if (phase == SECURITY_PIN_STAGED) {
        if (cached) {
            ESP_LOGI(TAG, "PIN change acknowledgment queued");
        } else {
            ESP_LOGW(TAG, "PIN staged but acknowledgment could not be queued");
        }
        schedule_restart(now_ms, BELL_SECURITY_PIN_RESTART_MS);
    }
    pthread_mutex_unlock(&pin_mutex);
}

bool bell_security_restart_pending(void)
{
    security_phase_t current = phase;
    return current == SECURITY_PIN_STAGED || current == SECURITY_RESTART_SCHEDULED;
}

bool bell_security_restart_due(int64_t now_ms)
{
    if (phase != SECURITY_RESTART_SCHEDULED || pthread_mutex_lock(&pin_mutex) != 0) {
        return false;
    }
    bool due = now_ms >= restart_at_ms;
    pthread_mutex_unlock(&pin_mutex);
    return due;
}

esp_err_t bell_security_stage_recovery(int64_t now_ms)
{
    if (pthread_mutex_lock(&pin_mutex) != 0) {
        return ESP_FAIL;
    }
    esp_err_t error = phase == SECURITY_READY ? store_pending_pin(BELL_SECURITY_LEGACY_FACTORY_PIN) :
                                               ESP_ERR_INVALID_STATE;
    if (error == ESP_OK) {
        ESP_LOGI(TAG, "Physical hold accepted; default PIN recovery staged");
        schedule_restart(now_ms, BELL_SECURITY_RECOVERY_RESTART_MS);
    }
    pthread_mutex_unlock(&pin_mutex);
    return error;
}

bool bell_security_sample_button(bell_security_button_t *button, bool pressed, int64_t now_ms)
{
    if (pressed != button->pressed) {
        button->pressed = pressed;
        button->level_since_ms = now_ms;
    }
    int64_t stable_ms = now_ms - button->level_since_ms;
    if (stable_ms < BELL_SECURITY_BUTTON_DEBOUNCE_MS) {
        return false;
    }
    button->debounced_pressed = pressed;
    if (!pressed) {
        button->armed = true;
    }
    if (pressed && button->armed &&
        stable_ms >= BELL_SECURITY_BUTTON_DEBOUNCE_MS + BELL_SECURITY_RESET_HOLD_MS) {
        button->armed = false;
        return true;
    }
    return false;
}
