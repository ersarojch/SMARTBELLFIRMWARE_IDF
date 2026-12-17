#include <assert.h>
#include <stdlib.h>
#include <string.h>

#include "bell_config.h"
#include "bell_nvs_host_mock.h"
#include "bell_security.h"
#include "bell_security_runtime.h"
#include "bell_storage.h"

static void seed_active(uint32_t pin, uint8_t required)
{
    mock_nvs_pairpin = (mock_nvs_scalar_t){NVS_TYPE_U32, pin};
    mock_nvs_needchg = (mock_nvs_scalar_t){NVS_TYPE_U8, required};
}

static uint32_t configured_factory_pin(void)
{
    return (uint32_t)strtoul(BELL_SECURITY_FACTORY_PIN_TEXT, NULL, 10);
}

static void test_initial_load(const char *scenario)
{
    esp_err_t expected = ESP_OK;
    bool required = true;
    unsigned commits = 0;
    uint32_t pin = configured_factory_pin();
    const uint32_t personal_pin = pin == 654321 ? 654322 : 654321;

    if (strcmp(scenario, "fresh") == 0) {
        commits = pin == BELL_SECURITY_LEGACY_FACTORY_PIN ? 2 : 4;
    } else if (strcmp(scenario, "interrupted-init") == 0) {
        mock_nvs_pairpin = (mock_nvs_scalar_t){NVS_TYPE_U32, pin};
        commits = 1;
    } else if (strcmp(scenario, "default-with-clear-flag") == 0) {
        mock_nvs_pairpin = (mock_nvs_scalar_t){NVS_TYPE_U32, pin};
        mock_nvs_needchg = (mock_nvs_scalar_t){NVS_TYPE_U8, 0};
    } else if (strcmp(scenario, "legacy-default") == 0) {
        pin = BELL_SECURITY_LEGACY_FACTORY_PIN;
        mock_nvs_pairpin = (mock_nvs_scalar_t){NVS_TYPE_U32, pin};
        commits = 1;
    } else if (strcmp(scenario, "legacy-pin") == 0 || strcmp(scenario, "required-with-legacy-pin") == 0) {
        pin = personal_pin;
        mock_nvs_pairpin = (mock_nvs_scalar_t){NVS_TYPE_U32, pin};
        required = strcmp(scenario, "required-with-legacy-pin") == 0;
        if (required) {
            mock_nvs_needchg = (mock_nvs_scalar_t){NVS_TYPE_U8, 1};
        }
    } else if (strcmp(scenario, "legacy-idle-marker") == 0) {
        pin = personal_pin;
        required = false;
        seed_active(pin, 0);
        mock_nvs_pending = (mock_nvs_scalar_t){NVS_TYPE_U32, 0};
    } else if (strcmp(scenario, "legacy-record-with-obsolete-key") == 0) {
        pin = personal_pin;
        required = false;
        seed_active(pin, 0);
        mock_nvs_setup_used = (mock_nvs_scalar_t){NVS_TYPE_U32, 42};
    } else if (strcmp(scenario, "orphan-flag") == 0) {
        mock_nvs_needchg = (mock_nvs_scalar_t){NVS_TYPE_U8, 1};
        expected = ESP_ERR_INVALID_STATE;
    } else if (strcmp(scenario, "wrong-type") == 0) {
        mock_nvs_pairpin = (mock_nvs_scalar_t){NVS_TYPE_STR, 654321};
        expected = ESP_ERR_NVS_TYPE_MISMATCH;
    } else if (strcmp(scenario, "invalid-value") == 0) {
        mock_nvs_pairpin = (mock_nvs_scalar_t){NVS_TYPE_U32, 1000000};
        expected = ESP_ERR_INVALID_STATE;
    } else if (strcmp(scenario, "invalid-pending") == 0) {
        seed_active(654321, 0);
        mock_nvs_pending = (mock_nvs_scalar_t){NVS_TYPE_U32, 1000001};
        expected = ESP_ERR_INVALID_STATE;
    } else {
        assert(strcmp(scenario, "init-commit-failure") == 0);
        mock_nvs_commit_error = ESP_ERR_NVS_INVALID_STATE;
        expected = mock_nvs_commit_error;
        commits = 1;
    }

    mock_nvs_scalar_t original_pin = mock_nvs_pairpin;
    mock_nvs_scalar_t original_pending = mock_nvs_pending;
    mock_nvs_scalar_t original_flag = mock_nvs_needchg;
    mock_nvs_scalar_t original_obsolete = mock_nvs_setup_used;
    assert(bell_security_init() == expected);
    assert(mock_nvs_security_commits == commits);
    assert(mock_nvs_pending.type == original_pending.type && mock_nvs_pending.value == original_pending.value);
    assert(mock_nvs_setup_used.type == original_obsolete.type && mock_nvs_setup_used.value == original_obsolete.value);
    assert(bell_security_is_ready() == (expected == ESP_OK));
    uint32_t actual_pin = 0;
    if (expected == ESP_OK) {
        assert(bell_security_get_passkey(&actual_pin) == ESP_OK && actual_pin == pin);
        assert(mock_nvs_pairpin.type == NVS_TYPE_U32 && mock_nvs_pairpin.value == pin);
        assert(bell_security_pin_change_required() == required);
        if (commits > 0) {
            assert(mock_nvs_needchg.type == NVS_TYPE_U8 && mock_nvs_needchg.value == 1);
        }
        assert(bell_security_init() == ESP_OK && mock_nvs_security_commits == commits);
    } else {
        assert(bell_security_get_passkey(&actual_pin) == ESP_ERR_INVALID_STATE && actual_pin == 0);
        assert(mock_nvs_pairpin.type == original_pin.type && mock_nvs_pairpin.value == original_pin.value);
        assert(mock_nvs_needchg.type == original_flag.type && mock_nvs_needchg.value == original_flag.value);
    }
}

static void test_resume_factory_setup(void)
{
    mock_nvs_pending = (mock_nvs_scalar_t){NVS_TYPE_U32, BELL_SECURITY_LEGACY_FACTORY_PIN};
    mock_nvs_security_fail_commit_at = 2;
    assert(bell_security_init() == ESP_ERR_NVS_INVALID_STATE);
    assert(!bell_security_is_ready() && mock_nvs_pairpin.type == NVS_TYPE_ANY);
    assert(mock_nvs_needchg.type == NVS_TYPE_U8 && mock_nvs_needchg.value == 1);
    assert(mock_nvs_pending.value == BELL_SECURITY_LEGACY_FACTORY_PIN);

    mock_nvs_security_fail_commit_at = 0;
    assert(bell_security_init() == ESP_OK && bell_security_pin_change_required());
    uint32_t passkey;
    assert(bell_security_get_passkey(&passkey) == ESP_OK && passkey == configured_factory_pin());
    assert(mock_nvs_pairpin.value == passkey && mock_nvs_pending.type == NVS_TYPE_ANY);
}

static void test_change(void)
{
    const char *current = BELL_SECURITY_FACTORY_PIN_TEXT;
    const char *incorrect = strcmp(current, "123455") == 0 ? "123454" : "123455";
    const char *new_pin = configured_factory_pin() == 0 ? "000042" : "000000";
    const uint32_t pending = configured_factory_pin() == 0 ? 42 : 1000000;
    seed_active(configured_factory_pin(), 1);
    assert(bell_security_init() == ESP_OK);
    const unsigned commits = mock_nvs_security_commits;
    assert(strcmp(bell_security_stage_pin_change(NULL, new_pin), "Use 6-digit PIN strings") == 0);
    assert(strcmp(bell_security_stage_pin_change(current, "12345"), "Invalid six-digit PIN") == 0);
    assert(strcmp(bell_security_stage_pin_change(current, "00000x"), "Invalid six-digit PIN") == 0);
    assert(strcmp(bell_security_stage_pin_change(incorrect, new_pin), "Current PIN incorrect") == 0);
    assert(strcmp(bell_security_stage_pin_change(current, current), "New PIN must differ") == 0);
    assert(mock_nvs_security_commits == commits);

    assert(bell_security_stage_pin_change(current, new_pin) == NULL);
    assert(mock_nvs_pending.type == NVS_TYPE_U32 && mock_nvs_pending.value == pending);
    assert(mock_nvs_pairpin.value == configured_factory_pin() && mock_nvs_needchg.value == 1);
    assert(mock_nvs_security_commits == commits + 1);
    assert(bell_security_pin_change_required() && bell_security_restart_pending() && !bell_security_is_ready());
    assert(strcmp(bell_security_stage_pin_change(current, "987654"), "Reboot already scheduled") == 0);
    assert(bell_security_stage_recovery(100) == ESP_ERR_INVALID_STATE);
    assert(!bell_security_restart_due(200000));

    bell_security_pin_reply_ready(true, 1000);
    assert(!bell_security_restart_due(6999) && bell_security_restart_due(7000));
    bell_security_pin_reply_ready(false, 2000);
    assert(bell_security_restart_due(7000));
}

static void test_stage_failure(bool uncertain)
{
    const uint32_t current_pin = configured_factory_pin() == 42 ? 43 : 42;
    const char *current = current_pin == 43 ? "000043" : "000042";
    const char *new_pin = configured_factory_pin() == 654321 ? "654322" : "654321";
    seed_active(current_pin, 0);
    assert(bell_security_init() == ESP_OK);
    assert(strcmp(bell_security_stage_pin_change(current, "123456"), "Choose a non-default PIN") == 0);
    assert(strcmp(bell_security_stage_pin_change(current, BELL_SECURITY_FACTORY_PIN_TEXT),
                  "Choose a non-default PIN") == 0);
    if (uncertain) {
        mock_nvs_security_fail_commit_at = 1;
    } else {
        mock_nvs_write_error = ESP_ERR_NVS_NOT_ENOUGH_SPACE;
    }
    assert(strcmp(bell_security_stage_pin_change(current, new_pin), "Unable to stage PIN in flash") == 0);
    assert(mock_nvs_pairpin.value == current_pin && mock_nvs_needchg.value == 0 && mock_nvs_pending.type == NVS_TYPE_ANY);
    assert(!bell_security_restart_pending());
    bell_security_pin_reply_ready(true, 10);
    assert(!bell_security_restart_due(100000) && bell_security_is_ready() == !uncertain);
    if (uncertain) {
        assert(strcmp(bell_security_stage_pin_change(current, new_pin), "Security NVS unavailable") == 0);
    } else {
        mock_nvs_write_error = ESP_OK;
        assert(bell_security_stage_pin_change(current, new_pin) == NULL);
        bell_security_pin_reply_ready(false, 10);
        assert(bell_security_restart_due(6010));
    }
}

static void test_recovery(void)
{
    const uint32_t personal_pin = configured_factory_pin() == 654321 ? 654322 : 654321;
    seed_active(personal_pin, 0);
    assert(bell_security_init() == ESP_OK);
    assert(bell_security_stage_recovery(100) == ESP_OK);
    assert(mock_nvs_pending.type == NVS_TYPE_U32 && mock_nvs_pending.value == BELL_SECURITY_LEGACY_FACTORY_PIN);
    assert(mock_nvs_pairpin.value == personal_pin && mock_nvs_needchg.value == 0);
    assert(!bell_security_pin_change_required() && !bell_security_is_ready());
    assert(!bell_security_restart_due(499) && bell_security_restart_due(500));
    assert(bell_security_stage_recovery(200) == ESP_ERR_INVALID_STATE && mock_nvs_security_commits == 1);
}

static void test_button(void)
{
    const int64_t debounce_ms = BELL_SECURITY_BUTTON_DEBOUNCE_MS;
    const int64_t recovery_ms = debounce_ms + BELL_SECURITY_RESET_HOLD_MS;
    bell_security_button_t button = {.pressed = true};
    assert(!bell_security_sample_button(&button, true, recovery_ms));
    assert(button.debounced_pressed && !button.armed);

    int64_t change_ms = recovery_ms + 20;
    assert(!bell_security_sample_button(&button, false, change_ms));
    assert(!bell_security_sample_button(&button, false, change_ms + debounce_ms - 1));
    assert(button.debounced_pressed && !button.armed);
    assert(!bell_security_sample_button(&button, false, change_ms + debounce_ms));
    assert(!button.debounced_pressed && button.armed);

    change_ms += debounce_ms + 20;
    assert(!bell_security_sample_button(&button, true, change_ms));
    assert(!bell_security_sample_button(&button, true, change_ms + debounce_ms - 1));
    assert(!button.debounced_pressed);
    assert(!bell_security_sample_button(&button, false, change_ms + debounce_ms - 1));
    assert(!button.debounced_pressed);

    change_ms += debounce_ms + 20;
    assert(!bell_security_sample_button(&button, true, change_ms));
    assert(!bell_security_sample_button(&button, true, change_ms + debounce_ms));
    assert(button.debounced_pressed);
    assert(!bell_security_sample_button(&button, false, change_ms + recovery_ms)); // HIGH breaks continuity.
    assert(button.debounced_pressed);

    change_ms += recovery_ms + 20;
    assert(!bell_security_sample_button(&button, true, change_ms));
    assert(!bell_security_sample_button(&button, true, change_ms + recovery_ms - 1));
    assert(bell_security_sample_button(&button, true, change_ms + recovery_ms));
    assert(!bell_security_sample_button(&button, true, change_ms + recovery_ms + 20));

    change_ms += recovery_ms + 40;
    assert(!bell_security_sample_button(&button, false, change_ms));
    assert(!bell_security_sample_button(&button, true, change_ms + debounce_ms - 1));
    assert(!bell_security_sample_button(&button, true, change_ms + debounce_ms + recovery_ms));
    assert(button.debounced_pressed && !button.armed);

    change_ms += debounce_ms + recovery_ms + 20;
    assert(!bell_security_sample_button(&button, false, change_ms));
    assert(!bell_security_sample_button(&button, false, change_ms + debounce_ms));
    assert(!button.debounced_pressed && button.armed);

    change_ms += debounce_ms + 20;
    assert(!bell_security_sample_button(&button, true, change_ms));
    assert(bell_security_sample_button(&button, true, change_ms + recovery_ms));
}

static unsigned purge_attempts;
static uint32_t expected_pending;
static esp_err_t purge_result;

static esp_err_t revoke_test_bonds(void)
{
    assert(!bell_security_is_ready());
    assert(mock_nvs_pending.type == NVS_TYPE_U32 && mock_nvs_pending.value == expected_pending);
    if (++purge_attempts == 1) {
        assert(mock_nvs_security_commits == 0 && mock_nvs_pairpin.value == 654321);
    }
    return purge_result;
}

static void test_boot_change(const char *scenario)
{
    expected_pending = 345678;
    if (strcmp(scenario, "pending-leading-zero") == 0) {
        expected_pending = 12345;
    } else if (strcmp(scenario, "pending-all-zero") == 0) {
        expected_pending = 1000000;
    } else if (strcmp(scenario, "pending-default") == 0) {
        expected_pending = BELL_SECURITY_LEGACY_FACTORY_PIN;
    }
    uint32_t expected_pin = expected_pending == 1000000 ? 0 : expected_pending;
    if (expected_pending == BELL_SECURITY_LEGACY_FACTORY_PIN) {
        expected_pin = configured_factory_pin();
    }
    bool required = expected_pin == configured_factory_pin();
    seed_active(654321, !required);
    mock_nvs_pending = (mock_nvs_scalar_t){NVS_TYPE_U32, expected_pending};

    assert(bell_security_init() == ESP_OK);
    assert(!bell_security_is_ready() && mock_nvs_security_commits == 0);
    uint32_t passkey = 0;
    assert(bell_security_get_passkey(&passkey) == ESP_ERR_INVALID_STATE);

    if (strcmp(scenario, "pending-bond-failure") == 0) {
        purge_result = ESP_ERR_TIMEOUT;
        assert(bell_security_apply_pending(revoke_test_bonds) == ESP_ERR_TIMEOUT && mock_nvs_security_commits == 0);
        assert(mock_nvs_pairpin.value == 654321 && mock_nvs_needchg.value == !required);
        purge_result = ESP_OK;
    } else {
        if (strcmp(scenario, "pending-active-write-failure") == 0) {
            mock_nvs_security_fail_commit_at = 1;
        } else if (strcmp(scenario, "pending-flag-write-failure") == 0) {
            mock_nvs_security_fail_commit_at = 2;
        } else if (strcmp(scenario, "pending-erase-failure") == 0) {
            mock_nvs_security_fail_commit_at = 3;
        }
        if (mock_nvs_security_fail_commit_at > 0) {
            assert(bell_security_apply_pending(revoke_test_bonds) == ESP_ERR_NVS_INVALID_STATE);
            assert(!bell_security_is_ready() && mock_nvs_pending.value == expected_pending);
            assert(mock_nvs_security_commits == mock_nvs_security_fail_commit_at);
            mock_nvs_security_fail_commit_at = 0;
        }
    }

    assert(bell_security_apply_pending(revoke_test_bonds) == ESP_OK && bell_security_is_ready());
    assert(bell_security_get_passkey(&passkey) == ESP_OK && passkey == expected_pin);
    assert(mock_nvs_pairpin.type == NVS_TYPE_U32 && mock_nvs_pairpin.value == expected_pin);
    assert(mock_nvs_needchg.type == NVS_TYPE_U8 && mock_nvs_needchg.value == required);
    assert(mock_nvs_pending.type == NVS_TYPE_ANY && bell_security_pin_change_required() == required);
    unsigned count = purge_attempts;
    assert(bell_security_apply_pending(revoke_test_bonds) == ESP_OK && purge_attempts == count);
}

int main(int argc, char **argv)
{
    assert(argc == 2 && bell_storage_init() == ESP_OK);
    const char *scenario = argv[1];
    if (strcmp(scenario, "resume-factory-setup") == 0) {
        test_resume_factory_setup();
    } else if (strcmp(scenario, "change") == 0) {
        test_change();
    } else if (strncmp(scenario, "stage-", 6) == 0) {
        test_stage_failure(strcmp(scenario, "stage-uncertain") == 0);
    } else if (strcmp(scenario, "recovery") == 0) {
        test_recovery();
    } else if (strcmp(scenario, "button") == 0) {
        test_button();
    } else if (strncmp(scenario, "pending", 7) == 0) {
        test_boot_change(scenario);
    } else {
        test_initial_load(scenario);
    }
    return 0;
}
