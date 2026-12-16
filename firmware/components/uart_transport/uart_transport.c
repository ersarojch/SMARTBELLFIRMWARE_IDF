#include "uart_transport.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include "bell_commands.h"
#include "bell_config.h"
#include "driver/uart.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "sdkconfig.h"

enum { UART_EVENT_QUEUE_LENGTH = 32 };

static const char *const TAG = "UART_JSON";
static const uart_port_t PORT = CONFIG_ESP_CONSOLE_UART_NUM;
static const bell_command_context_t CONTEXT = {.transport = BELL_TRANSPORT_UART};
_Static_assert(CONFIG_ESP_CONSOLE_UART_BAUDRATE == BELL_UART_BAUD_RATE, "Set the console baud rate to match SmartBell UART");

// Single receiver in app_main owns the frame state. One extra byte records an overlong frame.
static char request[BELL_UART_MAX_JSON_BYTES + 1];
static char response[BELL_UART_MAX_RESPONSE_BYTES + 1];
static size_t request_length;
static bool damaged_frame;

static void send_response(const char *input, size_t input_length)
{
    size_t length;
    esp_err_t error = bell_commands_process(input, input_length, &CONTEXT, response, sizeof(response), &length);
    if (error != ESP_OK) {
        static const char failure[] = "{\"status\":\"error\",\"cmd\":\"UNKNOWN\",\"message\":\"Unable to process command\"}";
        length = sizeof(failure) - 1;
        memcpy(response, failure, length);
    }

    // Native logging shares stdout. Submit the JSON and newline in one locked stream write.
    response[length++] = BELL_UART_FRAME_END;
    size_t sent = fwrite(response, 1, length, stdout);
    if (fflush(stdout) != 0 || sent != length) {
        ESP_LOGW(TAG, "Console response write failed");
    }
}

static bool blank_line(void)
{
    for (size_t i = 0; i < request_length; ++i) {
        if (!isspace((unsigned char)request[i])) {
            return false;
        }
    }
    return true;
}

static void receive_bytes(const char *data, size_t size)
{
    for (size_t i = 0; i < size; ++i) {
        char byte = data[i];
        if (byte == BELL_UART_FRAME_END) {
            if (damaged_frame) {
                send_response("{", 1);
            } else if (request_length > BELL_UART_MAX_JSON_BYTES || !blank_line()) {
                send_response(request, request_length);
            }
            request_length = 0;
            damaged_frame = false;
        } else if (byte != BELL_UART_IGNORED_BYTE && !damaged_frame && request_length < sizeof(request)) {
            request[request_length++] = byte;
        }
    }
}

static esp_err_t receive_event_data(size_t remaining)
{
    char input[128];
    while (remaining > 0) {
        size_t count = remaining < sizeof(input) ? remaining : sizeof(input);
        int received = uart_read_bytes(PORT, input, count, pdMS_TO_TICKS(BELL_UART_RX_TIMEOUT_MS));
        if (received <= 0) {
            return received == 0 ? ESP_ERR_TIMEOUT : ESP_FAIL;
        }
        receive_bytes(input, (size_t)received);
        remaining -= (size_t)received;
    }
    return ESP_OK;
}

static esp_err_t discard_damaged_input(QueueHandle_t events)
{
    request_length = 0;
    damaged_frame = true;
    esp_err_t error = uart_flush_input(PORT);
    xQueueReset(events);
    return error;
}

esp_err_t uart_transport_run(void)
{
    QueueHandle_t events;
    esp_err_t error = uart_driver_install(PORT, BELL_UART_RX_BUFFER_BYTES, 0, UART_EVENT_QUEUE_LENGTH, &events, 0);
    if (error != ESP_OK) {
        return error;
    }
    error = uart_set_rx_timeout(PORT, BELL_UART_RX_IDLE_SYMBOLS);
    if (error != ESP_OK) {
        uart_driver_delete(PORT);
        return error;
    }

    ESP_LOGI(TAG, "UART%d ready at %d baud. Send one JSON object followed by LF.", PORT, BELL_UART_BAUD_RATE);
    for (;;) {
        uart_event_t event;
        bool have_event = xQueueReceive(events, &event, pdMS_TO_TICKS(BELL_UART_RX_TIMEOUT_MS)) == pdTRUE;
        if (!have_event) {
            // Ordinary idle periods keep the partial line. Buffered data with no event means
            // synchronization was lost. Check again for an event posted during the inspection.
            size_t buffered = 0;
            error = uart_get_buffered_data_len(PORT, &buffered);
            if (error != ESP_OK) {
                break;
            }
            if (buffered == 0) {
                continue;
            }
            have_event = xQueueReceive(events, &event, 0) == pdTRUE;
        }
        if (have_event && uxQueueMessagesWaiting(events) < UART_EVENT_QUEUE_LENGTH - 1) {
            if (event.type == UART_DATA) {
                error = receive_event_data(event.size);
                if (error == ESP_OK) {
                    continue;
                }
                ESP_LOGW(TAG, "UART receive interrupted: %s", esp_err_to_name(error));
            } else if (event.type != UART_FIFO_OVF && event.type != UART_BUFFER_FULL &&
                       event.type != UART_FRAME_ERR && event.type != UART_PARITY_ERR && event.type != UART_BREAK) {
                continue;
            }
        }
        error = discard_damaged_input(events);
        if (error != ESP_OK) {
            break;
        }
    }
    uart_driver_delete(PORT);
    return error;
}
