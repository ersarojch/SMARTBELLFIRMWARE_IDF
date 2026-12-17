"""Compile SmartBell's real configuration guards with isolated ESP32 settings."""

from pathlib import Path
import subprocess
import sys
import tempfile


ROOT = Path(__file__).resolve().parents[2]
CONFIG = ROOT / "firmware/components/bell_config"
IDENTITY = CONFIG.parent / "bell_identity/bell_identity.c"

PRODUCTION = {
    "SMARTBELL_MODE_PRODUCTION": 1, "SMARTBELL_MODE_DEVELOPMENT": None,
    "SMARTBELL_UART_JSON": None, "SMARTBELL_BELL_OUTPUT_TEST": None,
    "SMARTBELL_SCHEDULER_BENCH": None, "SMARTBELL_SERIAL_APP_COMMANDS": None,
    "SMARTBELL_TASK_STACK_DIAGNOSTICS": None,
}

CASES = (
    ("selected_configuration", {}, None),
    ("alternative_board", {
        "SMARTBELL_LED_GPIO": 18, "SMARTBELL_LED_ACTIVE_LEVEL": 0,
        "SMARTBELL_RELAY_GPIO": 19, "SMARTBELL_RELAY_ACTIVE_LEVEL": 1,
        "SMARTBELL_RTC_SDA_GPIO": 25, "SMARTBELL_RTC_SCL_GPIO": 26,
        "SMARTBELL_PIN_RECOVERY_GPIO": 27, "SMARTBELL_PIN_RECOVERY_ACTIVE_LEVEL": 1,
        "SMARTBELL_RTC_I2C_CLOCK_HZ": 400000, "SMARTBELL_RTC_I2C_TIMEOUT_MS": 30,
        "SMARTBELL_SCHEDULER_RTC_POLL_MS": 350,
    }, None),
    ("conflicting_i2c_pins", {"SMARTBELL_RTC_SCL_GPIO": "CONFIG_SMARTBELL_RTC_SDA_GPIO"},
     "Give each SmartBell pin assignment a different GPIO"),
    ("input_only_relay_pin", {"SMARTBELL_RELAY_GPIO": 34}, "need output-capable ESP32 GPIOs"),
    ("unavailable_module_pin", {"SMARTBELL_RELAY_GPIO": 20}, "need output-capable ESP32 GPIOs"),
    ("recovery_pin_without_internal_pull", {"SMARTBELL_PIN_RECOVERY_GPIO": 35},
     "needs an ESP32 input with an internal pull resistor"),
    ("spi_flash_pin", {"SMARTBELL_LED_GPIO": 9}, "reserved for ESP32 SPI flash"),
    ("console_pin", {"SMARTBELL_RELAY_GPIO": 1, "ESP_CONSOLE_UART": 1, "ESP_CONSOLE_UART_CUSTOM": None},
     "must avoid the active console UART pins"),
    ("configured_psram_pin", {
        "SMARTBELL_RELAY_GPIO": 16, "SPIRAM": 1, "D0WD_PSRAM_CLK_IO": 17, "D0WD_PSRAM_CS_IO": 16,
        "D2WD_PSRAM_CLK_IO": 9, "D2WD_PSRAM_CS_IO": 10, "PICO_PSRAM_CS_IO": 10,
    }, "must avoid the configured ESP32 PSRAM pins"),
    ("unsupported_i2c_clock", {"SMARTBELL_RTC_I2C_CLOCK_HZ": 800000}, "must be 100 or 400 kHz"),
    ("inconsistent_ring_durations", {}, "minimum, bench and maximum ring durations must be in order"),
    ("misaligned_scheduler_interval", {"SMARTBELL_SCHEDULER_RTC_POLL_MS": 75},
     "Scheduler evaluation interval must be a multiple"),
    ("scheduler_i2c_timeout_too_long", {
        "SMARTBELL_SCHEDULER_ENABLED": 1, "SMARTBELL_RTC_I2C_TIMEOUT_MS": 150,
        "SMARTBELL_SCHEDULER_RTC_POLL_MS": 100,
    }, "RTC transaction timeout must fit"),
    ("reversed_advertising_intervals", {"SMARTBELL_BLE_ADV_INTERVAL_MIN": 96, "SMARTBELL_BLE_ADV_INTERVAL_MAX": 32},
     "BLE minimum advertising interval must not exceed maximum"),
    ("advertised_name_does_not_fit",
     {"SMARTBELL_BLE_AUTO_NAMING": 1, "SMARTBELL_BLE_NAME_PREFIX": '"12345678901234567890123"'},
     "BLE name prefix must be 1 to 22 bytes"),
    ("legacy_name_does_not_fit",
     {"SMARTBELL_BLE_AUTO_NAMING": None, "SMARTBELL_BLE_LEGACY_NAME": '"123456789012345678901234567890"'},
     "Legacy BLE name must be 1 to 29 bytes"),
    ("invalid_device_id_prefix", {"SMARTBELL_DEVICE_ID_PREFIX": '"sb "'},
     "Device ID prefix must be 1 to 12 uppercase ASCII letters or digits"),
    ("missing_product_name", {"SMARTBELL_PRODUCT_NAME": '""'}, "Use a nonempty product name"),
    ("short_factory_pin", {"SMARTBELL_FACTORY_PAIRING_PIN": '"12345"'}, "factory pairing PIN must contain exactly six digits"),
    ("non_numeric_factory_pin", {"SMARTBELL_FACTORY_PAIRING_PIN": '"12345x"'}, "factory pairing PIN must contain exactly six digits"),
    ("production_requires_bonding", {**PRODUCTION, "BT_BLE_SMP_BOND_NVS_FLASH": None},
     "Production requires BLE-only Bluedroid"),
    ("production_rejects_uart", {**PRODUCTION, "SMARTBELL_UART_JSON": 1},
     "Production excludes Development UART and diagnostics"),
    ("production_rejects_bench_console", {**PRODUCTION, "SMARTBELL_BELL_OUTPUT_TEST": 1},
     "Production excludes Development UART and diagnostics"),
    ("production_rejects_diagnostics", {**PRODUCTION, "SMARTBELL_TASK_STACK_DIAGNOSTICS": 1},
     "Production excludes Development UART and diagnostics"),
    ("bluedroid_traces_expose_credentials", {"BT_STACK_NO_LOG": None}, "protect pairing credentials"),
    ("hci_logging_exposes_credentials", {"BT_HCI_LOG_DEBUG_EN": 1}, "protect pairing credentials"),
    ("uart_core_dump_exposes_memory", {"ESP_COREDUMP_ENABLE_TO_UART": 1}, "keep private memory off the console"),
)


def check(compiler, sdkconfig, name, overrides, expected_error):
    with tempfile.TemporaryDirectory(prefix="smartbell-config-") as directory:
        fixture = Path(directory)
        symbols = [sdkconfig]
        for symbol, value in overrides.items():
            symbols.append(f"#undef CONFIG_{symbol}")
            if value is not None:
                symbols.append(f"#define CONFIG_{symbol} {value}")
        (fixture / "sdkconfig.h").write_text("\n".join(symbols) + "\n")

        if name == "inconsistent_ring_durations":
            header = (CONFIG / "include/bell_config.h").read_text()
            original = "BELL_BENCH_RING_DURATION_MS = 3000"
            assert original in header
            (fixture / "bell_config.h").write_text(header.replace(original, "BELL_BENCH_RING_DURATION_MS = 999"))

        first_include = compiler.index("-I")
        identity_cases = {"advertised_name_does_not_fit", "legacy_name_does_not_fit", "invalid_device_id_prefix"}
        source = IDENTITY if name in identity_cases else CONFIG / "bell_gpio_config.c"
        result = subprocess.run([*compiler[:first_include], "-I", directory, *compiler[first_include:], "-fsyntax-only",
                                 str(source)], capture_output=True, text=True, timeout=15)
    if expected_error is None:
        return result.returncode == 0, result.stderr
    return result.returncode != 0 and expected_error in result.stderr, result.stderr


def main():
    sdkconfig = Path(sys.argv[1]).read_text()
    failed = False
    for name, overrides, expected_error in CASES:
        print(f"CASE START {name}", flush=True)
        passed, diagnostic = check(sys.argv[2:], sdkconfig, name, overrides, expected_error)
        if passed:
            print(f"CASE PASS {name}", flush=True)
        else:
            print(f"{name} produced an unexpected compile result.\n{diagnostic}", file=sys.stderr)
            failed = True
    return int(failed)


if __name__ == "__main__":
    raise SystemExit(main())
