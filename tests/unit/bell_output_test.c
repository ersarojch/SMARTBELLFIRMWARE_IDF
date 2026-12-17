#define _XOPEN_SOURCE 700
#include <assert.h>
#include <pthread.h>
#include <string.h>

#include "bell_config.h"
#include "bell_output.h"
#include "driver/gpio.h"
#include "esp_timer.h"
#include "test_case.h"

typedef struct mock_esp_timer {
    esp_timer_create_args_t callback;
    uint64_t duration_us;
    bool active;
} mock_timer_t;

static mock_timer_t timer;
static esp_err_t create_error, start_error, stop_error;
static unsigned configure_calls, create_calls, start_calls, off_attempts, failed_off_writes;
static int led = -1, relay = -1;
static bool fail_relay_on;

static void expect_off(void)
{
    assert(led == !BELL_LED_ACTIVE_LEVEL && relay == !BELL_RELAY_ACTIVE_LEVEL);
}

static void expect_on(void)
{
    assert(led == BELL_LED_ACTIVE_LEVEL && relay == BELL_RELAY_ACTIVE_LEVEL);
}

esp_err_t gpio_config(const gpio_config_t *config)
{
    assert(config->pin_bit_mask == ((1ULL << BELL_LED_GPIO) | (1ULL << BELL_RELAY_GPIO)));
    assert(config->mode == GPIO_MODE_OUTPUT && config->intr_type == GPIO_INTR_DISABLE);
    assert(config->pull_up_en == GPIO_PULLUP_DISABLE && config->pull_down_en == GPIO_PULLDOWN_DISABLE);
    expect_off(); // The pins must already contain inactive levels when output mode is enabled.
    ++configure_calls;
    return ESP_OK;
}

esp_err_t gpio_set_level(int gpio, uint32_t level)
{
    assert(level <= 1);
    if (gpio == BELL_LED_GPIO) {
        led = level;
        return ESP_OK;
    }
    assert(gpio == BELL_RELAY_GPIO);
    if (level != BELL_RELAY_ACTIVE_LEVEL) {
        ++off_attempts;
        if (failed_off_writes > 0) {
            --failed_off_writes;
            return ESP_FAIL;
        }
    } else {
        assert(timer.active); // Hardware energizes only after arming the one-shot.
        if (fail_relay_on) {
            return ESP_FAIL;
        }
    }
    relay = level;
    return ESP_OK;
}

esp_err_t esp_timer_create(const esp_timer_create_args_t *args, esp_timer_handle_t *handle)
{
    expect_off();
    assert(args->callback != NULL && args->dispatch_method == ESP_TIMER_TASK && strcmp(args->name, "bell_output") == 0);
    ++create_calls;
    if (create_error == ESP_OK) {
        timer.callback = *args;
        *handle = &timer;
    }
    return create_error;
}

esp_err_t esp_timer_start_once(esp_timer_handle_t handle, uint64_t timeout_us)
{
    assert(handle == &timer && !timer.active);
    ++start_calls;
    if (start_error == ESP_OK) {
        timer.duration_us = timeout_us;
        timer.active = true;
    }
    return start_error;
}

esp_err_t esp_timer_stop(esp_timer_handle_t handle)
{
    assert(handle == &timer);
    if (stop_error != ESP_OK) {
        return stop_error;
    }
    if (!timer.active) {
        return ESP_ERR_INVALID_STATE;
    }
    timer.active = false;
    return ESP_OK;
}

bool esp_timer_is_active(esp_timer_handle_t handle)
{
    assert(handle == &timer);
    return timer.active;
}

static void expire(void)
{
    assert(timer.active);
    timer.active = false;
    timer.callback.callback(timer.callback.arg);
}

static void test_output_initialization_and_retry(void)
{
    assert(bell_output_start(3000) == ESP_ERR_INVALID_STATE && !bell_output_is_ringing());
    create_error = ESP_ERR_NO_MEM;
    assert(bell_output_init() == ESP_ERR_NO_MEM && create_calls == 1);
    expect_off();
    assert(bell_output_start(3000) == ESP_ERR_INVALID_STATE);
    create_error = ESP_OK;
    assert(bell_output_init() == ESP_OK && bell_output_init() == ESP_OK);
    assert(create_calls == 2 && configure_calls == 2 && !bell_output_is_ringing());
    expect_off();
}

static void test_duration_limits_and_normal_expiry(void)
{
    unsigned before = start_calls;
    assert(bell_output_start(0) == ESP_ERR_INVALID_ARG);
    assert(bell_output_start(BELL_MIN_DURATION_MS - 1) == ESP_ERR_INVALID_ARG);
    assert(bell_output_start(BELL_MAX_DURATION_MS + 1) == ESP_ERR_INVALID_ARG);
    assert(bell_output_start(UINT32_MAX) == ESP_ERR_INVALID_ARG && start_calls == before);
    expect_off();
    const uint32_t durations[] = {BELL_MIN_DURATION_MS, 1234, BELL_MAX_DURATION_MS};
    for (size_t i = 0; i < sizeof(durations) / sizeof(durations[0]); ++i) {
        assert(bell_output_start(durations[i]) == ESP_OK && bell_output_is_ringing());
        assert(timer.duration_us == durations[i] * 1000ULL);
        assert(bell_output_start(3000) == ESP_ERR_INVALID_STATE && timer.duration_us == durations[i] * 1000ULL);
        expect_on();
        expire();
        expect_off();
        assert(!bell_output_is_ringing());
    }
}

static void test_manual_stop_and_stale_callback(void)
{
    assert(bell_output_start(3000) == ESP_OK && bell_output_stop() == ESP_OK);
    expect_off();
    assert(!bell_output_is_ringing() && !timer.active);
    assert(bell_output_start(1200) == ESP_OK);
    timer.callback.callback(timer.callback.arg);
    assert(bell_output_is_ringing() && timer.active);
    expect_on();
    expire();
    assert(bell_output_stop() == ESP_OK);
    expect_off();
}

static void test_manual_stop_retries_off(void)
{
    assert(bell_output_start(3000) == ESP_OK);
    unsigned before = off_attempts;
    failed_off_writes = 1;
    assert(bell_output_stop() == ESP_OK);
    expect_off();
    assert(off_attempts == before + 2 && !timer.active && !bell_output_is_ringing());
}

static void test_start_failure_and_gpio_rollback(void)
{
    start_error = ESP_ERR_NO_MEM;
    assert(bell_output_start(3000) == ESP_ERR_NO_MEM && !timer.active);
    expect_off();
    start_error = ESP_OK;
    fail_relay_on = true;
    unsigned before = off_attempts;
    assert(bell_output_start(3000) == ESP_FAIL && off_attempts == before + 1);
    assert(!timer.active && !bell_output_is_ringing());
    expect_off();
    fail_relay_on = false;
    assert(bell_output_start(3000) == ESP_OK);
    stop_error = ESP_FAIL;
    assert(bell_output_stop() == ESP_FAIL && !bell_output_is_ringing());
    expect_off();
    stop_error = ESP_OK;
    assert(bell_output_stop() == ESP_OK && !timer.active);
}

static pthread_barrier_t barrier;

static void *start_concurrently(void *arg)
{
    esp_err_t *result = arg;
    pthread_barrier_wait(&barrier);
    *result = bell_output_start(3500);
    return NULL;
}

static void test_concurrent_start(void)
{
    pthread_t first, second;
    esp_err_t a, b;
    assert(pthread_barrier_init(&barrier, NULL, 2) == 0);
    assert(pthread_create(&first, NULL, start_concurrently, &a) == 0);
    assert(pthread_create(&second, NULL, start_concurrently, &b) == 0);
    assert(pthread_join(first, NULL) == 0 && pthread_join(second, NULL) == 0);
    assert(pthread_barrier_destroy(&barrier) == 0);
    assert((a == ESP_OK && b == ESP_ERR_INVALID_STATE) || (b == ESP_OK && a == ESP_ERR_INVALID_STATE));
    expect_on();
    expire();
    expect_off();
}

static void test_relay_inactive_after_transient_expiry_fault(void)
{
    assert(bell_output_init() == ESP_OK && bell_output_start(1000) == ESP_OK);
    unsigned before = off_attempts;
    failed_off_writes = 1;
    expire();
    expect_off();
    assert(off_attempts == before + 2 && !timer.active && !bell_output_is_ringing());
}

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "expiry-fault") == 0) {
        RUN_CASE(test_relay_inactive_after_transient_expiry_fault);
        return 0;
    }
    assert(argc == 1);
    RUN_CASE(test_output_initialization_and_retry);
    RUN_CASE(test_duration_limits_and_normal_expiry);
    RUN_CASE(test_manual_stop_and_stale_callback);
    RUN_CASE(test_manual_stop_retries_off);
    RUN_CASE(test_start_failure_and_gpio_rollback);
    RUN_CASE(test_concurrent_start);
}
