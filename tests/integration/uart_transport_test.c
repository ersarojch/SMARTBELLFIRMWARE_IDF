#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <stdlib.h>
#include <unistd.h>

#include "bell_output.h"
#include "rtc_driver.h"
#include "test_case.h"
#include "uart_transport.c"

static const char valid[] = "{\"cmd\":\"GET_TIME\"}";
static const char clock_reply[] = "{\"status\":\"success\",\"cmd\":\"GET_TIME\",\"rtc_ready\":true,"
                                  "\"datetime\":\"2026-12-16T10:00:00\"}";
static const char invalid[] = "{\"status\":\"error\",\"cmd\":\"UNKNOWN\",\"message\":\"Invalid JSON command\"}";
static const char too_long[] = "{\"status\":\"error\",\"cmd\":\"UNKNOWN\",\"message\":\"Command too long (max 1200 chars)\"}";
static unsigned clock_reads, starts, flushes, resets, deletes;
static esp_err_t install_result, timeout_result;
static StaticQueue_t fake_queue;
static int saved_stdout;
static FILE *capture;

typedef struct {
    uart_event_type_t type;
    const char *input;
    size_t reported_length;
} event_step_t;

static const event_step_t *script;
static size_t script_count, step;
static const char *unread;

esp_err_t rtc_driver_get_time(rtc_datetime_t *time)
{
    ++clock_reads;
    *time = (rtc_datetime_t){.year = 2026, .month = 12, .day = 16, .hour = 10, .day_of_week = 3};
    return ESP_OK;
}

esp_err_t rtc_driver_set_time(const rtc_datetime_t *time) { (void)time; abort(); }
esp_err_t bell_output_start(uint32_t ms) { (void)ms; ++starts; return ESP_OK; }
esp_err_t bell_output_stop(void) { abort(); }
bool bell_output_is_ringing(void) { return false; }

esp_err_t uart_driver_install(uart_port_t port, int rx, int tx, int queue_size, QueueHandle_t *queue, int flags)
{
    assert(port == PORT && rx == BELL_UART_RX_BUFFER_BYTES && tx == 0 && queue_size == UART_EVENT_QUEUE_LENGTH && flags == 0);
    *queue = &fake_queue;
    return install_result;
}

esp_err_t uart_driver_delete(uart_port_t port)
{
    assert(port == PORT);
    ++deletes;
    return ESP_OK;
}

esp_err_t uart_set_rx_timeout(uart_port_t port, uint8_t symbols)
{
    assert(port == PORT && symbols == BELL_UART_RX_IDLE_SYMBOLS);
    return timeout_result;
}

esp_err_t uart_get_buffered_data_len(uart_port_t port, size_t *length)
{
    assert(port == PORT);
    *length = 0;
    return step < script_count ? ESP_OK : ESP_FAIL;
}

esp_err_t uart_flush_input(uart_port_t port)
{
    assert(port == PORT);
    ++flushes;
    unread = "";
    return ESP_OK;
}

int uart_read_bytes(uart_port_t port, void *bytes, uint32_t length, TickType_t wait)
{
    assert(port == PORT && wait == pdMS_TO_TICKS(BELL_UART_RX_TIMEOUT_MS));
    size_t count = strlen(unread);
    if (count > length) {
        count = length;
    }
    memcpy(bytes, unread, count);
    unread += count;
    return (int)count;
}

BaseType_t xQueueReceive(QueueHandle_t queue, void *item, TickType_t wait)
{
    assert(queue == &fake_queue && wait == pdMS_TO_TICKS(BELL_UART_RX_TIMEOUT_MS));
    if (step == script_count) {
        return pdFALSE;
    }
    const event_step_t *next = &script[step++];
    unread = next->input ? next->input : "";
    if (next->type == UART_TEST_IDLE) {
        return pdFALSE;
    }
    *(uart_event_t *)item = (uart_event_t){.type = next->type, .size = next->reported_length ? next->reported_length : strlen(unread)};
    return pdTRUE;
}

UBaseType_t uxQueueMessagesWaiting(QueueHandle_t queue) { assert(queue == &fake_queue); return 0; }
BaseType_t xQueueReset(QueueHandle_t queue) { assert(queue == &fake_queue); ++resets; return pdTRUE; }

static void begin_capture(void)
{
    assert(fflush(stdout) == 0);
    saved_stdout = dup(STDOUT_FILENO);
    capture = tmpfile();
    assert(saved_stdout >= 0 && capture && dup2(fileno(capture), STDOUT_FILENO) == STDOUT_FILENO);
}

static void expect_captured(size_t count, const char *const *expected)
{
    char buffer[BELL_UART_MAX_RESPONSE_BYTES + 2];
    assert(fflush(stdout) == 0 && dup2(saved_stdout, STDOUT_FILENO) == STDOUT_FILENO && close(saved_stdout) == 0);
    rewind(capture);
    for (size_t i = 0; i < count; ++i) {
        assert(fgets(buffer, sizeof(buffer), capture) == buffer);
        size_t size = strlen(buffer);
        assert(size == strlen(expected[i]) + 1 && buffer[size - 1] == '\n');
        buffer[size - 1] = '\0';
        assert(strcmp(buffer, expected[i]) == 0);
    }
    assert(fgetc(capture) == EOF && !ferror(capture));
    assert(fclose(capture) == 0);
}

static void feed(const char *data) { receive_bytes(data, strlen(data)); }

static void test_partial_crlf_and_consecutive_messages(void)
{
    begin_capture();
    feed(" \t\r\n\n{\"cmd\":\"GET_");
    assert(clock_reads == 0 && request_length > 0);
    feed("TIME\"}\r\n{\"cmd\":\"GET_TIME\"}\n{broken}\n");
    feed(valid);
    feed("\n");
    const char *expected[] = {clock_reply, clock_reply, invalid, clock_reply};
    expect_captured(4, expected);
    assert(clock_reads == 3 && starts == 0 && request_length == 0);
}

static void test_frame_length_boundary_and_recovery(void)
{
    char line[BELL_UART_MAX_JSON_BYTES + 64];
    memset(line, ' ', sizeof(line));
    memcpy(line, valid, strlen(valid));
    begin_capture();
    receive_bytes(line, BELL_UART_MAX_JSON_BYTES);
    feed("\r\n");
    receive_bytes(line, sizeof(line));
    feed("\n");
    feed("{\"cmd\":\"GET_TIME\"}\n");
    const char *expected[] = {clock_reply, too_long, clock_reply};
    expect_captured(3, expected);
    assert(clock_reads == 5 && starts == 0);
}

static void test_driver_timeout_overflow_and_cleanup(void)
{
    const event_step_t steps[] = {
        {UART_DATA, "{\"cmd\":\"GET_", 0}, {UART_TEST_IDLE, NULL, 0}, {UART_DATA, "TIME\"}\n", 0},
        {UART_DATA, "{\"cmd\":\"TEST_BELL\",", 40},
        {UART_DATA, "\"duration\":3000}\n{\"cmd\":\"GET_TIME\"}\n", 0},
        {UART_DATA, "{\"cmd\":\"TEST_BELL\",", 0}, {UART_FIFO_OVF, NULL, 0},
        {UART_DATA, "\"duration\":3000}\n{\"cmd\":\"GET_TIME\"}\n", 0},
    };
    script = steps;
    script_count = sizeof(steps) / sizeof(steps[0]);
    begin_capture();
    assert(uart_transport_run() == ESP_FAIL);
    const char *expected[] = {clock_reply, invalid, clock_reply, invalid, clock_reply};
    expect_captured(5, expected);
    assert(starts == 0 && clock_reads == 8 && deletes == 1 && flushes == 2 && resets == 2);
}

static void test_driver_initialization_failure(void)
{
    install_result = ESP_ERR_NO_MEM;
    assert(uart_transport_run() == ESP_ERR_NO_MEM && deletes == 1);
    install_result = ESP_OK;
    timeout_result = ESP_ERR_INVALID_ARG;
    assert(uart_transport_run() == ESP_ERR_INVALID_ARG && deletes == 2);
}

int main(void)
{
    RUN_CASE(test_partial_crlf_and_consecutive_messages);
    RUN_CASE(test_frame_length_boundary_and_recovery);
    RUN_CASE(test_driver_timeout_overflow_and_cleanup);
    RUN_CASE(test_driver_initialization_failure);
}
