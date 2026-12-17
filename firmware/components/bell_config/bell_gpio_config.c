#include "bell_config.h"
#include "esp_log.h"
#include "soc/soc_caps.h"
#include "soc/uart_pins.h"

#ifdef SMARTBELL_INVALID_FIRMWARE_VERSION
#error "Set SmartBell Firmware version in menuconfig to 1-31 letters, digits, dots, hyphens, underscores or plus signs"
#endif

#define GPIO_BIT(pin) (1ULL << (pin))
#define OUTPUT_PINS (GPIO_BIT(BELL_LED_GPIO) | GPIO_BIT(BELL_RELAY_GPIO) | \
                     GPIO_BIT(RTC_SDA_PIN) | GPIO_BIT(RTC_SCL_PIN))
#define RECOVERY_PIN GPIO_BIT(BELL_SECURITY_RESET_GPIO)
#define SMARTBELL_PINS (OUTPUT_PINS | RECOVERY_PIN)
#define SPI_FLASH_PINS (GPIO_BIT(6) | GPIO_BIT(7) | GPIO_BIT(8) | \
                        GPIO_BIT(9) | GPIO_BIT(10) | GPIO_BIT(11))
#define STRAPPING_PINS (GPIO_BIT(0) | GPIO_BIT(2) | GPIO_BIT(5) | GPIO_BIT(12) | GPIO_BIT(15))
// GPIO20 is in the SDK controller mask but is unavailable on the supported ESP32 module.
#define BOARD_OUTPUT_PINS (SOC_GPIO_VALID_OUTPUT_GPIO_MASK & ~GPIO_BIT(20))

_Static_assert((OUTPUT_PINS & ~BOARD_OUTPUT_PINS) == 0,
               "LED, relay, SDA and SCL need output-capable ESP32 GPIOs");
// The ESP32 input-only GPIOs omit internal pull resistors.
_Static_assert((RECOVERY_PIN & ~BOARD_OUTPUT_PINS) == 0,
               "PIN recovery GPIO needs an ESP32 input with an internal pull resistor");
_Static_assert(__builtin_popcountll(SMARTBELL_PINS) == 5,
               "Give each SmartBell pin assignment a different GPIO");
_Static_assert((SMARTBELL_PINS & SPI_FLASH_PINS) == 0,
               "GPIO6 through GPIO11 are reserved for ESP32 SPI flash");
_Static_assert(RTC_I2C_FREQUENCY == 100000 || RTC_I2C_FREQUENCY == 400000,
               "DS3231 I2C clock must be 100 or 400 kHz");
_Static_assert(BELL_MIN_DURATION_MS > 0 && BELL_MIN_DURATION_MS <= BELL_BENCH_RING_DURATION_MS &&
               BELL_BENCH_RING_DURATION_MS <= BELL_MAX_DURATION_MS,
               "SmartBell minimum, bench and maximum ring durations must be in order");
_Static_assert(BELL_SCHEDULER_RTC_POLL_MS >= BELL_SCHEDULER_TICK_MS &&
               BELL_SCHEDULER_RTC_POLL_MS % BELL_SCHEDULER_TICK_MS == 0,
               "Scheduler evaluation interval must be a multiple of its 50 ms tick");
#ifdef CONFIG_SMARTBELL_SCHEDULER_ENABLED
_Static_assert(RTC_I2C_TIMEOUT <= BELL_SCHEDULER_RTC_POLL_MS,
               "RTC transaction timeout must fit within the scheduler evaluation interval");
#endif
_Static_assert(sizeof(BELL_PRODUCT_NAME) > 1 && sizeof(BELL_PRODUCT_NAME) <= 33 &&
               sizeof(BELL_PRODUCT_MODEL) <= 33 && sizeof(BELL_HARDWARE_REVISION) <= 33,
               "Use a nonempty product name and at most 32 bytes per product label");
_Static_assert(BELL_BLE_ADV_INTERVAL_MIN <= BELL_BLE_ADV_INTERVAL_MAX,
               "BLE minimum advertising interval must not exceed maximum");
_Static_assert(sizeof(BELL_SECURITY_FACTORY_PIN_TEXT) == 7 &&
               __builtin_strspn(BELL_SECURITY_FACTORY_PIN_TEXT, "0123456789") == 6,
               "SmartBell factory pairing PIN must contain exactly six digits");

#ifdef CONFIG_SPIRAM
#define PSRAM_PINS (GPIO_BIT(CONFIG_D0WD_PSRAM_CLK_IO) | GPIO_BIT(CONFIG_D0WD_PSRAM_CS_IO) | \
                    GPIO_BIT(CONFIG_D2WD_PSRAM_CLK_IO) | GPIO_BIT(CONFIG_D2WD_PSRAM_CS_IO) | \
                    GPIO_BIT(CONFIG_PICO_PSRAM_CS_IO))
_Static_assert((SMARTBELL_PINS & PSRAM_PINS) == 0,
               "SmartBell pin assignments must avoid the configured ESP32 PSRAM pins");
#endif

#ifdef CONFIG_ESP_CONSOLE_UART
enum {
#ifdef CONFIG_ESP_CONSOLE_UART_CUSTOM
    CONSOLE_TX_PIN = CONFIG_ESP_CONSOLE_UART_TX_GPIO >= 0 ? CONFIG_ESP_CONSOLE_UART_TX_GPIO : U0TXD_GPIO_NUM,
    CONSOLE_RX_PIN = CONFIG_ESP_CONSOLE_UART_RX_GPIO >= 0 ? CONFIG_ESP_CONSOLE_UART_RX_GPIO : U0RXD_GPIO_NUM,
#else
    CONSOLE_TX_PIN = U0TXD_GPIO_NUM,
    CONSOLE_RX_PIN = U0RXD_GPIO_NUM,
#endif
};
_Static_assert((SMARTBELL_PINS & (GPIO_BIT(CONSOLE_TX_PIN) | GPIO_BIT(CONSOLE_RX_PIN))) == 0,
               "SmartBell pin assignments must avoid the active console UART pins");
#endif

#if defined(CONFIG_SMARTBELL_MODE_PRODUCTION) && \
    (!defined(CONFIG_BT_BLUEDROID_ENABLED) || !defined(CONFIG_BTDM_CTRL_MODE_BLE_ONLY) || \
     !defined(CONFIG_BT_GATTS_ENABLE) || !defined(CONFIG_BT_BLE_SMP_ENABLE) || \
     !defined(CONFIG_BT_BLE_SMP_BOND_NVS_FLASH) || !defined(CONFIG_BT_BLE_42_ADV_EN))
#error "SmartBell Production requires BLE-only Bluedroid, GATT server, advertising and bonded security"
#endif

#if defined(CONFIG_SMARTBELL_MODE_PRODUCTION) && \
    (defined(CONFIG_SMARTBELL_MODE_DEVELOPMENT) || defined(CONFIG_SMARTBELL_UART_JSON) || \
     defined(CONFIG_SMARTBELL_BELL_OUTPUT_TEST) || defined(CONFIG_SMARTBELL_SCHEDULER_BENCH) || \
     defined(CONFIG_SMARTBELL_SERIAL_APP_COMMANDS) || defined(CONFIG_SMARTBELL_TASK_STACK_DIAGNOSTICS))
#error "SmartBell Production excludes Development UART and diagnostics"
#endif

#if (defined(CONFIG_BT_BLUEDROID_ENABLED) && !defined(CONFIG_BT_STACK_NO_LOG)) || defined(CONFIG_BT_HCI_LOG_DEBUG_EN)
#error "Disable Bluedroid traces and HCI logging to protect pairing credentials"
#endif

#ifdef CONFIG_ESP_COREDUMP_ENABLE_TO_UART
#error "Disable UART core dumps to keep private memory off the console"
#endif

void bell_config_report_strapping_pins(void)
{
    // The existing active-high LED circuit on GPIO2 has already been tested.
    const uint64_t tested_pins = BELL_LED_GPIO == 2 && BELL_LED_ACTIVE_LEVEL == 1 ? GPIO_BIT(2) : 0;
    const uint64_t other_straps = (SMARTBELL_PINS & STRAPPING_PINS) & ~tested_pins;
    if (other_straps != 0) {
        ESP_LOGW("CONFIG", "Verify reset-time bias on ESP32 strapping GPIOs in pin mask 0x%x",
                 (unsigned)other_straps);
    }
}
