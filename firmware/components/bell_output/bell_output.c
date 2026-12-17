#include "bell_output.h"

#include <errno.h>
#include <inttypes.h>
#include <pthread.h>

#include "bell_config.h"
#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"

static const char *const TAG = "BELL_OUTPUT";
static pthread_mutex_t output_mutex = PTHREAD_MUTEX_INITIALIZER;
static esp_timer_handle_t ring_timer;
static bool ringing;

static esp_err_t lock_output(void)
{
    int error = pthread_mutex_lock(&output_mutex);
    if (error != 0) {
        ESP_LOGE(TAG, "Output lock failed (%d)", error);
        return (error == ENOMEM || error == EAGAIN) ? ESP_ERR_NO_MEM : ESP_FAIL;
    }
    return ESP_OK;
}

static esp_err_t set_outputs(bool active)
{
    esp_err_t led_error = gpio_set_level(BELL_LED_GPIO,
                                        active ? BELL_LED_ACTIVE_LEVEL : !BELL_LED_ACTIVE_LEVEL);
    if (active && led_error != ESP_OK) {
        return led_error;
    }
    esp_err_t relay_error = gpio_set_level(BELL_RELAY_GPIO,
                                          active ? BELL_RELAY_ACTIVE_LEVEL : !BELL_RELAY_ACTIVE_LEVEL);
    return led_error != ESP_OK ? led_error : relay_error;
}

static esp_err_t stop_locked(void)
{
    esp_err_t error = set_outputs(false);
    if (error != ESP_OK) {
        // Retry once, including when the one-shot has already expired.
        error = set_outputs(false);
    }
    if (error != ESP_OK) {
        return error;
    }
    ringing = false;
    error = esp_timer_stop(ring_timer);
    // An expired or already stopped one-shot has no outstanding alarm to cancel.
    return error == ESP_ERR_INVALID_STATE ? ESP_OK : error;
}

static void ring_expired(void *arg)
{
    if (lock_output() != ESP_OK) {
        return;
    }
    // An already dispatched callback can arrive after a manual stop and new start.
    // The current ring's one-shot is armed until its own expiry is dispatched.
    bool expired = ringing && !esp_timer_is_active(ring_timer);
    esp_err_t error = expired ? stop_locked() : ESP_OK;
    pthread_mutex_unlock(&output_mutex);

    if (error != ESP_OK) {
        ESP_LOGE(TAG, "Timed stop failed: %s", esp_err_to_name(error));
    } else if (expired) {
        ESP_LOGI(TAG, "Bell stopped");
    }
}

static esp_err_t initialize_outputs(void)
{
    const gpio_config_t gpio = {
        .pin_bit_mask = (1ULL << BELL_LED_GPIO) | (1ULL << BELL_RELAY_GPIO),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    const esp_timer_create_args_t timer = {
        .callback = ring_expired,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "bell_output",
    };

    // Preload the inactive latches before enabling the output drivers.
    ESP_RETURN_ON_ERROR(set_outputs(false), TAG, "Setting inactive levels failed");
    ESP_RETURN_ON_ERROR(gpio_config(&gpio), TAG, "GPIO configuration failed");
    return esp_timer_create(&timer, &ring_timer);
}

esp_err_t bell_output_init(void)
{
    esp_err_t error = lock_output();
    if (error != ESP_OK) {
        return error;
    }
    bool first_init = ring_timer == NULL;
    error = first_init ? initialize_outputs() : ESP_OK;
    pthread_mutex_unlock(&output_mutex);

    if (first_init && error == ESP_OK) {
        ESP_LOGI(TAG, "LED GPIO%d active %s, relay GPIO%d active %s",
                 BELL_LED_GPIO, BELL_LED_ACTIVE_LEVEL ? "HIGH" : "LOW",
                 BELL_RELAY_GPIO, BELL_RELAY_ACTIVE_LEVEL ? "HIGH" : "LOW");
        ESP_LOGI(TAG, "Initialization successful");
    }
    return error;
}

esp_err_t bell_output_start(uint32_t duration_ms)
{
    if (duration_ms < BELL_MIN_DURATION_MS || duration_ms > BELL_MAX_DURATION_MS) {
        ESP_LOGW(TAG, "Invalid duration: %" PRIu32 " ms (allowed %d..%d)",
                 duration_ms, BELL_MIN_DURATION_MS, BELL_MAX_DURATION_MS);
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t error = lock_output();
    if (error != ESP_OK) {
        return error;
    }
    if (ring_timer == NULL || ringing) {
        bool busy = ringing;
        pthread_mutex_unlock(&output_mutex);
        ESP_LOGW(TAG, "%s", busy ? "Bell is already ringing" : "Output is uninitialized");
        return ESP_ERR_INVALID_STATE;
    }

    // Arm the off timer before energizing either output.
    error = esp_timer_start_once(ring_timer, (uint64_t)duration_ms * 1000);
    if (error == ESP_OK) {
        ringing = true;
        error = set_outputs(true);
        if (error != ESP_OK) {
            esp_err_t cleanup_error = stop_locked();
            if (cleanup_error != ESP_OK) {
                ESP_LOGE(TAG, "Start rollback failed: %s", esp_err_to_name(cleanup_error));
            }
        }
    }
    pthread_mutex_unlock(&output_mutex);

    if (error == ESP_OK) {
        ESP_LOGI(TAG, "Bell started");
        ESP_LOGI(TAG, "Ring duration: %" PRIu32 " ms", duration_ms);
    } else {
        ESP_LOGE(TAG, "Start failed: %s", esp_err_to_name(error));
    }
    return error;
}

esp_err_t bell_output_stop(void)
{
    esp_err_t error = lock_output();
    if (error != ESP_OK) {
        return error;
    }
    bool was_ringing = ringing;
    error = ring_timer != NULL ? stop_locked() : ESP_ERR_INVALID_STATE;
    pthread_mutex_unlock(&output_mutex);

    if (error != ESP_OK) {
        ESP_LOGE(TAG, "Stop failed: %s", esp_err_to_name(error));
    } else if (was_ringing) {
        ESP_LOGI(TAG, "Bell stopped");
    }
    return error;
}

bool bell_output_is_ringing(void)
{
    if (lock_output() != ESP_OK) {
        return false;
    }
    bool active = ringing;
    pthread_mutex_unlock(&output_mutex);
    return active;
}
