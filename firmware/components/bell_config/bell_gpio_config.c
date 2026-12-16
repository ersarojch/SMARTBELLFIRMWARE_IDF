#include "bell_config.h"
#include "soc/soc_caps.h"
#include "soc/uart_pins.h"

#define GPIO_BIT(pin) (1ULL << (pin))
#define SMARTBELL_PINS (GPIO_BIT(BELL_LED_GPIO) | GPIO_BIT(BELL_RELAY_GPIO) | \
                        GPIO_BIT(RTC_SDA_PIN) | GPIO_BIT(RTC_SCL_PIN) | GPIO_BIT(BELL_SECURITY_RESET_GPIO))
#define SPI_FLASH_PINS (GPIO_BIT(6) | GPIO_BIT(7) | GPIO_BIT(8) | \
                        GPIO_BIT(9) | GPIO_BIT(10) | GPIO_BIT(11))

// ESP32 GPIOs with output capability also support the recovery button's internal pull-up.
_Static_assert((SMARTBELL_PINS & ~SOC_GPIO_VALID_OUTPUT_GPIO_MASK) == 0,
               "Select valid ESP32 GPIOs in SmartBell > Pin assignments");
_Static_assert(__builtin_popcountll(SMARTBELL_PINS) == 5,
               "Give each SmartBell pin assignment a different GPIO");
_Static_assert((SMARTBELL_PINS & SPI_FLASH_PINS) == 0,
               "GPIO6 through GPIO11 are reserved for ESP32 SPI flash");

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
