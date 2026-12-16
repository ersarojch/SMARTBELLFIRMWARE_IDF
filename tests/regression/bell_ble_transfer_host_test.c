#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "bell_ble_transfer.h"
#include "test_case.h"

static bell_ble_transfer_t transfer;

static bell_ble_transfer_result_t receive(const char *text, int64_t now_ms)
{
    return bell_ble_transfer_receive(&transfer, text, strlen(text), BELL_BLE_SHORT_TX_BYTES, now_ms, false);
}

static void expect(bell_ble_transfer_result_t result, bell_ble_action_t action, const char *text)
{
    assert(result.action == action);
    if (action == BELL_BLE_TRANSFER_NONE) {
        assert(result.bytes == NULL && result.length == 0);
    } else {
        assert(result.length == strlen(text) && memcmp(result.bytes, text, result.length) == 0);
    }
}

static void test_receiver(void)
{
    const bell_ble_action_t idle = BELL_BLE_TRANSFER_NONE;
    const bell_ble_action_t frame = BELL_BLE_TRANSFER_FRAME;
    const bell_ble_action_t command = BELL_BLE_TRANSFER_COMMAND;
    const char *const get = "{\"cmd\":\"GET_TIME\"}";

    expect(receive(get, 1), command, get);
    expect(receive("@NEXT", 2), frame, "@ERROR:NO_RESPONSE");
    expect(receive("@END", 3), frame, "@ERROR:NO_RX_TRANSFER");
    expect(receive(" \r@BEGIN\t", 4), idle, NULL);
    expect(receive("@NEXT", 5), frame, "@ERROR:RX_IN_PROGRESS");
    expect(receive("@END", 6), frame, "@ERROR:EMPTY_JSON");

    expect(receive("@BEGIN", 10), idle, NULL);
    expect(receive("previous data", 20), idle, NULL);
    expect(receive("@BEGIN", 30), idle, NULL);
    expect(receive("{\"cmd\":\"GET_TIME\",\"ignored\":\"☀ prefix @END \xe0", 40), idle, NULL);
    expect(receive("\xa4\x95  tail\"}  ", 50), idle, NULL);
    expect(receive("@END", 60), command, "{\"cmd\":\"GET_TIME\",\"ignored\":\"☀ prefix @END क  tail\"}  ");
    expect(receive("@END", 61), frame, "@ERROR:NO_RX_TRANSFER");

    char maximum[BELL_BLE_MAX_JSON_BYTES];
    memset(maximum, ' ', sizeof(maximum));
    memcpy(maximum, get, strlen(get));
    for (int attempt = 0; attempt < 2; ++attempt) {
        expect(receive("@BEGIN", 100), idle, NULL);
        for (size_t offset = 0; offset < sizeof(maximum); offset += BELL_BLE_SHORT_RX_BYTES) {
            size_t length = sizeof(maximum) - offset;
            if (length > BELL_BLE_SHORT_RX_BYTES) {
                length = BELL_BLE_SHORT_RX_BYTES;
            }
            expect(bell_ble_transfer_receive(&transfer, maximum + offset, length, 100, 200, false), idle, NULL);
        }
        if (attempt == 0) {
            bell_ble_transfer_result_t result = receive("@END", 210);
            assert(result.action == command && result.length == sizeof(maximum));
            assert(memcmp(result.bytes, maximum, sizeof(maximum)) == 0);
        } else {
            expect(receive(" ", 210), frame, "@ERROR:RX_TOO_LARGE");
            expect(receive(get, 220), idle, NULL);
            expect(receive("@END", 230), frame, "@ERROR:NO_RX_TRANSFER");
            expect(receive(get, 240), command, get);
        }
    }

    expect(receive("@BEGIN", 250), idle, NULL);
    expect(receive("{\"cmd\":", 260), idle, NULL);
    bell_ble_transfer_rx_lost(&transfer, 270);
    expect(receive(get, 280), idle, NULL);
    expect(receive("@END", 290), frame, "@ERROR:NO_RX_TRANSFER");
    expect(receive(get, 300), command, get);
    expect(receive("@BEGIN", 310), idle, NULL);
    expect(receive(get, 320), idle, NULL);
    expect(receive("@CANCEL", 330), idle, NULL);
    expect(receive("@END", 340), frame, "@ERROR:NO_RX_TRANSFER");
}

static void test_response(size_t limit, size_t length)
{
    char expected[BELL_BLE_MAX_RESPONSE_BYTES];
    memset(expected, 'x', length);
    // With a 20-byte value the first 12 payload bytes include the first byte of this code point.
    memcpy(expected + 11, "☀", sizeof("☀") - 1);
    memcpy(transfer.response, expected, length);
    bell_ble_transfer_result_t result = bell_ble_transfer_reply(&transfer, length, limit, 100);
    char start[32];
    snprintf(start, sizeof(start), "@START:%zu", length);
    expect(result, BELL_BLE_TRANSFER_FRAME, start);
    expect(receive("{\"cmd\":\"GET_TIME\"}", 110), BELL_BLE_TRANSFER_FRAME, "@ERROR:TX_BUSY");
    expect(receive("@BEGIN", 120), BELL_BLE_TRANSFER_FRAME, "@ERROR:TX_BUSY");
    bell_ble_transfer_rx_lost(&transfer, 125); // A rejected write leaves the pending TX data intact.
    expect(bell_ble_transfer_receive(&transfer, "@NEXT", 5, 8, 130, false), BELL_BLE_TRANSFER_FRAME, "@ERROR:MTU");

    size_t offset = 0;
    for (unsigned sequence = 1; offset < length; ++sequence) {
        char prefix[24];
        int written = snprintf(prefix, sizeof(prefix), "@DATA:%u:", sequence);
        assert(written > 0);
        size_t prefix_size = (size_t)written;
        result = bell_ble_transfer_receive(&transfer, "@NEXT", 5, limit, 140 + sequence, false);
        size_t remaining = length - offset;
        size_t payload = limit - prefix_size;
        if (remaining < payload) {
            payload = remaining;
        }
        assert(result.action == BELL_BLE_TRANSFER_FRAME && result.length == prefix_size + payload);
        assert(memcmp(result.bytes, prefix, prefix_size) == 0);
        assert(memcmp(result.bytes + prefix_size, expected + offset, payload) == 0);
        offset += payload;
    }
    expect(receive("@BEGIN", 3000), BELL_BLE_TRANSFER_FRAME, "@ERROR:TX_BUSY");
    expect(receive("@NEXT", 3010), BELL_BLE_TRANSFER_DONE, "@DONE");
    expect(receive("@NEXT", 3020), BELL_BLE_TRANSFER_FRAME, "@ERROR:NO_RESPONSE");
}

static void test_cleanup(void)
{
    const char *const get = "{\"cmd\":\"GET_TIME\"}";
    expect(receive("@BEGIN", 100), BELL_BLE_TRANSFER_NONE, NULL);
    expect(receive(get, 200), BELL_BLE_TRANSFER_NONE, NULL);
    bell_ble_transfer_expire(&transfer, 200 + BELL_BLE_RX_IDLE_MS);
    expect(receive("@NEXT", 200 + BELL_BLE_RX_IDLE_MS), BELL_BLE_TRANSFER_FRAME, "@ERROR:RX_IN_PROGRESS");
    bell_ble_transfer_expire(&transfer, 201 + BELL_BLE_RX_IDLE_MS);
    expect(receive("@END", 201 + BELL_BLE_RX_IDLE_MS), BELL_BLE_TRANSFER_FRAME, "@ERROR:NO_RX_TRANSFER");
    expect(receive(get, 202 + BELL_BLE_RX_IDLE_MS), BELL_BLE_TRANSFER_COMMAND, get);

    int64_t now = 40000;
    memset(transfer.response, 'x', 180);
    expect(bell_ble_transfer_reply(&transfer, 180, 100, now), BELL_BLE_TRANSFER_FRAME, "@START:180");
    now += BELL_BLE_TX_IDLE_MS;
    bell_ble_transfer_expire(&transfer, now);
    assert(receive("@NEXT", now).length == 100);
    bell_ble_transfer_expire(&transfer, now + 1);
    expect(receive(get, now + 1), BELL_BLE_TRANSFER_FRAME, "@ERROR:TX_BUSY");
    now += BELL_BLE_TX_IDLE_MS + 1;
    bell_ble_transfer_expire(&transfer, now);
    expect(receive("@NEXT", now), BELL_BLE_TRANSFER_FRAME, "@ERROR:NO_RESPONSE");

    expect(bell_ble_transfer_reply(&transfer, 180, 100, now), BELL_BLE_TRANSFER_FRAME, "@START:180");
    expect(receive("@CANCEL", now), BELL_BLE_TRANSFER_NONE, NULL);
    expect(receive("@NEXT", now), BELL_BLE_TRANSFER_FRAME, "@ERROR:NO_RESPONSE");
    expect(bell_ble_transfer_reply(&transfer, 180, 100, now), BELL_BLE_TRANSFER_FRAME, "@START:180");
    assert(bell_ble_transfer_reset(&transfer));
    expect(receive("@NEXT", now), BELL_BLE_TRANSFER_FRAME, "@ERROR:NO_RESPONSE");
    expect(receive("@BEGIN", now), BELL_BLE_TRANSFER_NONE, NULL);
    expect(receive(get, now), BELL_BLE_TRANSFER_NONE, NULL);
    assert(bell_ble_transfer_reset(&transfer));
    expect(receive("@END", now), BELL_BLE_TRANSFER_FRAME, "@ERROR:NO_RX_TRANSFER");
    assert(!bell_ble_transfer_reset(&transfer));
}

static void test_pin_restart_frames(void)
{
    static const char reply[] = "{\"status\":\"success\",\"cmd\":\"CHANGE_PIN\",\"message\":\"PIN staged; rebooting\"}";
    strcpy(transfer.response, reply);
    expect(bell_ble_transfer_reply(&transfer, sizeof(reply) - 1, 100, 0), BELL_BLE_TRANSFER_FRAME, reply);
    expect(bell_ble_transfer_receive(&transfer, "@CANCEL", 7, 100, 1, true),
           BELL_BLE_TRANSFER_NOTIFY_ONLY, "@ERROR:RESTARTING");
    expect(bell_ble_transfer_receive(&transfer, "@NEXT", 5, 100, 2, true),
           BELL_BLE_TRANSFER_NOTIFY_ONLY, "@ERROR:NO_RESPONSE");
    assert(strcmp(transfer.response, reply) == 0);

    expect(bell_ble_transfer_reply(&transfer, sizeof(reply) - 1, 20, 3), BELL_BLE_TRANSFER_FRAME, "@START:73");
    expect(bell_ble_transfer_receive(&transfer, "@BEGIN", 6, 20, 4, true),
           BELL_BLE_TRANSFER_NOTIFY_ONLY, "@ERROR:RESTARTING");
    size_t offset = 0;
    unsigned sequence = 1;
    while (offset < sizeof(reply) - 1) {
        bell_ble_transfer_result_t frame = bell_ble_transfer_receive(&transfer, "@NEXT", 5, 20, 4 + sequence, true);
        char prefix[16];
        int prefix_bytes = snprintf(prefix, sizeof(prefix), "@DATA:%u:", sequence++);
        assert(prefix_bytes > 0 && frame.action == BELL_BLE_TRANSFER_FRAME && frame.length <= 20);
        assert(memcmp(frame.bytes, prefix, (size_t)prefix_bytes) == 0);
        size_t count = frame.length - (size_t)prefix_bytes;
        assert(count <= sizeof(reply) - 1 - offset && count > 0);
        assert(memcmp(frame.bytes + prefix_bytes, reply + offset, count) == 0);
        offset += count;
    }
    expect(bell_ble_transfer_receive(&transfer, "@NEXT", 5, 20, 15, true),
           BELL_BLE_TRANSFER_DONE, "@DONE");
}

static void test_direct_response_limits(void)
{
    strcpy(transfer.response, "{\"status\":\"ready\"}");
    expect(bell_ble_transfer_reply(&transfer, strlen(transfer.response), 20, 1),
           BELL_BLE_TRANSFER_FRAME, "{\"status\":\"ready\"}");
    memset(transfer.response, 'x', 100);
    bell_ble_transfer_result_t direct = bell_ble_transfer_reply(&transfer, 100, 100, 2);
    assert(direct.action == BELL_BLE_TRANSFER_FRAME && direct.bytes == transfer.response && direct.length == 100);
    expect(bell_ble_transfer_reply(&transfer, BELL_BLE_MAX_RESPONSE_BYTES + 1, 100, 3),
           BELL_BLE_TRANSFER_FRAME, "@ERROR:TOO_LARGE");
}

static void test_full_multipart_stress(void)
{
    char request[BELL_BLE_MAX_JSON_BYTES];
    const char short_request[] = "{\"cmd\":\"GET_TIME\",\"sample\":\"परीक्षा\"}";
    memset(request, ' ', sizeof(request));
    memcpy(request, short_request, sizeof(short_request) - 1);
    for (unsigned run = 0; run < 1000; ++run) {
        size_t limit = run % 2 == 0 ? 20 : 100;
        expect(receive("@BEGIN", 1), BELL_BLE_TRANSFER_NONE, NULL);
        for (size_t offset = 0; offset < sizeof(request); offset += 20) {
            size_t remaining = sizeof(request) - offset;
            expect(bell_ble_transfer_receive(&transfer, request + offset, remaining < 20 ? remaining : 20,
                                              limit, 2, false), BELL_BLE_TRANSFER_NONE, NULL);
        }
        bell_ble_transfer_result_t command = receive("@END", 3);
        assert(command.action == BELL_BLE_TRANSFER_COMMAND && command.length == sizeof(request));
        assert(memcmp(command.bytes, request, sizeof(request)) == 0);
        test_response(limit, BELL_BLE_MAX_RESPONSE_BYTES);
    }
    test_response(100, 101);
    puts("METRIC {\"multipart_round_trips\":1000,\"max_rx_bytes\":3500,\"max_tx_bytes\":12000}");
}

int main(void)
{
    RUN_CASE(test_receiver);
    RUN_CASE(test_direct_response_limits);
    RUN_CASE(test_full_multipart_stress);
    RUN_CASE(test_cleanup);
    RUN_CASE(test_pin_restart_frames);
}
