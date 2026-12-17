#include <assert.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bell_ble_advertising.h"
#include "bell_nvs_host_mock.h"
#include "bell_security.h"
#include "bell_security_runtime.h"
#include "bell_storage.h"
#include "test_case.h"
#include "bell_identity.c"

static const uint8_t example_mac[FACTORY_MAC_BYTES] = {0xA4, 0xCF, 0x12, 0xAB, 0x12, 0x34};
static const uint8_t smartbell_uuid[ESP_UUID_LEN_128] = {
    0x01, 0x00, 0xbd, 0x09, 0x4e, 0x7a, 0x27, 0x92, 0x1f, 0x4c, 0xaa, 0x7c, 0x00, 0xd0, 0xa5, 0x28,
};
static uint8_t factory_mac[FACTORY_MAC_BYTES];
static esp_err_t factory_result;
static unsigned factory_reads;

esp_err_t esp_efuse_mac_get_default(uint8_t *out)
{
    ++factory_reads;
    if (factory_result == ESP_OK) {
        memcpy(out, factory_mac, sizeof(factory_mac));
    }
    return factory_result;
}

static void simulate_boot(const uint8_t mac[FACTORY_MAC_BYTES], esp_err_t result)
{
    atomic_store(&ready, false);
    memset(device_id, 0, sizeof(device_id));
    memset(ble_name, 0, sizeof(ble_name));
    memcpy(factory_mac, mac, sizeof(factory_mac));
    factory_result = result;
}

static void test_identity_and_configured_name(void)
{
    simulate_boot(example_mac, ESP_OK);
    assert(!bell_identity_is_ready());
    assert(bell_identity_get_device_id() == NULL && bell_identity_get_ble_name() == NULL);
    assert(bell_identity_init() == ESP_OK && bell_identity_is_ready());
    assert(strcmp(bell_identity_get_device_id(), CONFIG_SMARTBELL_DEVICE_ID_PREFIX "-A4CF12AB1234") == 0);
#ifdef CONFIG_SMARTBELL_BLE_AUTO_NAMING
    assert(strcmp(bell_identity_get_ble_name(), CONFIG_SMARTBELL_BLE_NAME_PREFIX "-AB1234") == 0);
#else
    assert(strcmp(bell_identity_get_ble_name(), CONFIG_SMARTBELL_BLE_LEGACY_NAME) == 0);
#endif
}

static void test_hexadecimal_and_leading_zeros(void)
{
    const uint8_t mac[FACTORY_MAC_BYTES] = {0x00, 0x0A, 0x01, 0x00, 0x00, 0x0A};
    simulate_boot(mac, ESP_OK);
    assert(bell_identity_init() == ESP_OK);
    assert(strcmp(bell_identity_get_device_id(), CONFIG_SMARTBELL_DEVICE_ID_PREFIX "-000A0100000A") == 0);
    char result[BELL_BLE_NAME_MAX_BYTES + 1];
    assert(format_label("SmartBell", mac + 3, 3, result, sizeof(result)) == ESP_OK);
    assert(strcmp(result, "SmartBell-00000A") == 0);
}

static void test_repeated_init_and_reboot(void)
{
    simulate_boot(example_mac, ESP_OK);
    assert(bell_identity_init() == ESP_OK);
    char id[DEVICE_ID_CAPACITY], name[BELL_BLE_NAME_MAX_BYTES + 1];
    strcpy(id, bell_identity_get_device_id());
    strcpy(name, bell_identity_get_ble_name());
    unsigned reads = factory_reads;
    factory_result = ESP_FAIL;
    assert(bell_identity_init() == ESP_OK && factory_reads == reads);
    assert(strcmp(id, bell_identity_get_device_id()) == 0 && strcmp(name, bell_identity_get_ble_name()) == 0);

    simulate_boot(example_mac, ESP_OK);
    assert(bell_identity_init() == ESP_OK && factory_reads == reads + 1);
    assert(strcmp(id, bell_identity_get_device_id()) == 0 && strcmp(name, bell_identity_get_ble_name()) == 0);
}

static void test_invalid_factory_mac(void)
{
    const uint8_t all_zero[FACTORY_MAC_BYTES] = {0};
    const uint8_t all_ff[FACTORY_MAC_BYTES] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    const uint8_t multicast[FACTORY_MAC_BYTES] = {0x01, 0x10, 0x20, 0x30, 0x40, 0x50};
    const uint8_t *invalid[] = {all_zero, all_ff, multicast};
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
        simulate_boot(invalid[i], ESP_OK);
        assert(bell_identity_init() == ESP_ERR_INVALID_MAC);
        assert(!bell_identity_is_ready() && bell_identity_get_device_id() == NULL && bell_identity_get_ble_name() == NULL);
    }
}

static void test_factory_read_failure(void)
{
    simulate_boot(example_mac, ESP_ERR_INVALID_CRC);
    assert(bell_identity_init() == ESP_ERR_INVALID_CRC);
    assert(!bell_identity_is_ready() && bell_identity_get_device_id() == NULL && bell_identity_get_ble_name() == NULL);
}

static void test_name_limits_and_characters(void)
{
    char name[BELL_BLE_NAME_MAX_BYTES + 1];
    const uint8_t *suffix = example_mac + 3;
    assert(format_label("ABCDEFGHIJKLMNOPQRSTUV", suffix, 3, name, sizeof(name)) == ESP_OK);
    assert(strcmp(name, "ABCDEFGHIJKLMNOPQRSTUV-AB1234") == 0 && name[BELL_BLE_NAME_MAX_BYTES] == '\0');
    assert(format_label("ABCDEFGHIJKLMNOPQRSTUVW", suffix, 3, name, sizeof(name)) == ESP_ERR_INVALID_SIZE);
    assert(strcmp(name, "ABCDEFGHIJKLMNOPQRSTUV-AB1234") == 0);
    assert(format_label("", suffix, 3, name, sizeof(name)) == ESP_ERR_INVALID_ARG);
    assert(format_label("   ", suffix, 3, name, sizeof(name)) == ESP_ERR_INVALID_ARG);
    assert(format_label("Bell\n", suffix, 3, name, sizeof(name)) == ESP_ERR_INVALID_ARG);
    assert(format_label("Bell\xc0\x80", suffix, 3, name, sizeof(name)) == ESP_ERR_INVALID_ARG);
    assert(format_label("Bell\xc2\x81", suffix, 3, name, sizeof(name)) == ESP_ERR_INVALID_ARG);
    assert(format_label("Bell \xc3\xa9", suffix, 3, name, sizeof(name)) == ESP_OK);
    assert(strcmp(name, "Bell \xc3\xa9-AB1234") == 0);

    assert(format_label("SmartBell-01", NULL, 0, name, sizeof(name)) == ESP_OK);
    assert(strcmp(name, "SmartBell-01") == 0);
    assert(format_label("ABCDEFGHIJKLMNOPQRSTUVWXYZ123", NULL, 0, name, sizeof(name)) == ESP_OK);
    assert(strlen(name) == BELL_BLE_NAME_MAX_BYTES && name[BELL_BLE_NAME_MAX_BYTES] == '\0');
    assert(format_label("ABCDEFGHIJKLMNOPQRSTUVWXYZ1234", NULL, 0, name, sizeof(name)) == ESP_ERR_INVALID_SIZE);
    assert(format_label("SB", suffix, 3, name, 9) == ESP_ERR_INVALID_SIZE);
    assert(format_label("SB", suffix, 3, name, 0) == ESP_ERR_INVALID_SIZE);
    assert(format_label("SB", suffix, 3, NULL, sizeof(name)) == ESP_ERR_INVALID_ARG);
}

static void test_suffix_collision(void)
{
    const uint8_t second_mac[FACTORY_MAC_BYTES] = {0x20, 0xD0, 0xE0, 0xAB, 0x12, 0x34};
    char first_id[DEVICE_ID_CAPACITY], first_name[BELL_BLE_NAME_MAX_BYTES + 1];
    char second_name[BELL_BLE_NAME_MAX_BYTES + 1];
    simulate_boot(example_mac, ESP_OK);
    assert(bell_identity_init() == ESP_OK);
    strcpy(first_id, bell_identity_get_device_id());
    assert(format_label("SmartBell", example_mac + 3, 3, first_name, sizeof(first_name)) == ESP_OK);

    simulate_boot(second_mac, ESP_OK);
    assert(bell_identity_init() == ESP_OK);
    assert(strcmp(first_id, bell_identity_get_device_id()) != 0);
    assert(format_label("SmartBell", second_mac + 3, 3, second_name, sizeof(second_name)) == ESP_OK);
    assert(strcmp(first_name, second_name) == 0);
}

static void test_nvs_failure_independence(void)
{
    mock_nvs_init_error = ESP_ERR_NVS_NO_FREE_PAGES;
    assert(bell_storage_init() == mock_nvs_init_error);
    simulate_boot(example_mac, ESP_OK);
    assert(bell_identity_init() == ESP_OK);
    assert(strcmp(bell_identity_get_device_id(), CONFIG_SMARTBELL_DEVICE_ID_PREFIX "-A4CF12AB1234") == 0);
    assert(mock_nvs_security_commits == 0);
    mock_nvs_init_error = ESP_OK;
}

static esp_err_t revoke_mock_bonds(void) { return ESP_OK; }

static void test_pin_recovery_preserves_identity(void)
{
    char id[DEVICE_ID_CAPACITY], name[BELL_BLE_NAME_MAX_BYTES + 1];
    simulate_boot(example_mac, ESP_OK);
    assert(bell_identity_init() == ESP_OK);
    strcpy(id, bell_identity_get_device_id());
    strcpy(name, bell_identity_get_ble_name());

    assert(bell_storage_init() == ESP_OK);
    mock_nvs_pairpin = (mock_nvs_scalar_t){.type = NVS_TYPE_U32, .value = 456789};
    mock_nvs_needchg = (mock_nvs_scalar_t){.type = NVS_TYPE_U8, .value = 0};
    mock_nvs_pending = (mock_nvs_scalar_t){.type = NVS_TYPE_U32, .value = BELL_SECURITY_LEGACY_FACTORY_PIN};
    assert(bell_security_init() == ESP_OK);
    assert(bell_security_apply_pending(revoke_mock_bonds) == ESP_OK);
    assert(bell_security_pin_change_required() && mock_nvs_pending.type == NVS_TYPE_ANY);

    simulate_boot(example_mac, ESP_OK);
    assert(bell_identity_init() == ESP_OK);
    assert(strcmp(id, bell_identity_get_device_id()) == 0 && strcmp(name, bell_identity_get_ble_name()) == 0);
}

typedef struct {
    char id[DEVICE_ID_CAPACITY];
    char suffix[2 * BLE_SUFFIX_MAC_BYTES + 1];
} sample_t;

static int compare_ids(const void *left, const void *right)
{
    return strcmp(((const sample_t *)left)->id, ((const sample_t *)right)->id);
}

static int compare_suffixes(const void *left, const void *right)
{
    return strcmp(((const sample_t *)left)->suffix, ((const sample_t *)right)->suffix);
}

static unsigned count_duplicates(sample_t *samples, unsigned count, int (*compare)(const void *, const void *))
{
    qsort(samples, count, sizeof(*samples), compare);
    unsigned duplicates = 0;
    for (unsigned i = 1; i < count; ++i) {
        duplicates += compare(&samples[i - 1], &samples[i]) == 0;
    }
    return duplicates;
}

static void test_ten_thousand_factory_addresses(void)
{
    const unsigned target = 10000;
    const uint32_t seed = UINT32_C(0x53424D43);
    uint32_t state = seed;
    sample_t *samples = calloc(target, sizeof(*samples));
    assert(samples != NULL);
    unsigned generated = 0, formatting_errors = 0, payload_errors = 0;

    for (unsigned i = 0; i < target; ++i) {
        state = state * UINT32_C(1664525) + UINT32_C(1013904223);
        const uint8_t mac[FACTORY_MAC_BYTES] = {2, i >> 8, i, state >> 24, state >> 16, state >> 8};
        simulate_boot(mac, ESP_OK);
        char name[BELL_BLE_NAME_MAX_BYTES + 1], expected_id[DEVICE_ID_CAPACITY], suffix[7];
        snprintf(expected_id, sizeof(expected_id), "%s-%02X%02X%02X%02X%02X%02X", CONFIG_SMARTBELL_DEVICE_ID_PREFIX,
                 (unsigned)mac[0], (unsigned)mac[1], (unsigned)mac[2],
                 (unsigned)mac[3], (unsigned)mac[4], (unsigned)mac[5]);
        snprintf(suffix, sizeof(suffix), "%06" PRIX32, state >> 8);
        if (bell_identity_init() != ESP_OK || strcmp(bell_identity_get_device_id(), expected_id) != 0 ||
            format_label(CONFIG_SMARTBELL_BLE_NAME_PREFIX, mac + 3, 3, name, sizeof(name)) != ESP_OK ||
            strcmp(name + strlen(CONFIG_SMARTBELL_BLE_NAME_PREFIX) + 1, suffix) != 0) {
            ++formatting_errors;
            continue;
        }
#ifdef CONFIG_SMARTBELL_BLE_AUTO_NAMING
        if (strcmp(bell_identity_get_ble_name(), name) != 0) {
            ++formatting_errors;
            continue;
        }
#endif
        strcpy(samples[generated].id, bell_identity_get_device_id());
        strcpy(samples[generated++].suffix, suffix);

        bell_ble_advertising_t packets;
        if (bell_ble_build_advertising(smartbell_uuid, name, &packets) != ESP_OK ||
            sizeof(packets.primary) != 21 || packets.scan_response_length > BELL_BLE_ADV_PACKET_BYTES ||
            packets.primary[4] != ESP_BLE_AD_TYPE_128SRV_CMPL ||
            memcmp(packets.primary + 5, smartbell_uuid, sizeof(smartbell_uuid)) != 0 ||
            packets.scan_response[1] != ESP_BLE_AD_TYPE_NAME_CMPL ||
            packets.scan_response[0] != strlen(name) + 1 ||
            memcmp(packets.scan_response + 2, name, strlen(name)) != 0) {
            ++payload_errors;
        }
    }
    unsigned id_duplicates = count_duplicates(samples, generated, compare_ids);
    unsigned suffix_duplicates = count_duplicates(samples, generated, compare_suffixes);
    free(samples);
    printf("METRIC {\"identity_seed\":%" PRIu32 ",\"devices\":%u,\"generated_ids\":%u,"
           "\"duplicate_full_ids\":%u,\"duplicate_suffixes\":%u,\"formatting_errors\":%u,\"payload_errors\":%u}\n",
           seed, target, generated, id_duplicates, suffix_duplicates, formatting_errors, payload_errors);
    assert(generated == target && id_duplicates == 0 && formatting_errors == 0 && payload_errors == 0);
}

int main(void)
{
    RUN_CASE(test_identity_and_configured_name);
    RUN_CASE(test_hexadecimal_and_leading_zeros);
    RUN_CASE(test_repeated_init_and_reboot);
    RUN_CASE(test_invalid_factory_mac);
    RUN_CASE(test_factory_read_failure);
    RUN_CASE(test_name_limits_and_characters);
    RUN_CASE(test_suffix_collision);
    RUN_CASE(test_nvs_failure_independence);
    RUN_CASE(test_pin_recovery_preserves_identity);
    RUN_CASE(test_ten_thousand_factory_addresses);
}
