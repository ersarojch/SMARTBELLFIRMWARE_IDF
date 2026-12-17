# SmartBell V1.8 hardware configuration

The reference targets an ESP32 Dev Module on a classic ESP32 DevKit / ESP32-WROOM-32 with a DS3231 RTC. GPIO numbers below are SoC GPIO numbers. The repository has firmware and setup notes without a circuit schematic or board BOM. The wiring table covers signals that can be established from the reference.

| Signal | GPIO | Wiring or role | Active state | Arduino initialization |
| --- | --- | --- | --- | --- |
| Bell indicator (`LED_PIN`) | 2 | GPIO2 LED or compatible indicator circuit | HIGH during a ring | `OUTPUT`, then LOW after the 500 ms setup delay |
| Relay control (`RELAY_PIN`) | 16 | GPIO16 to an active-low relay input or compatible driver | LOW during a ring | `OUTPUT`, then HIGH after the 500 ms delay |
| Buzzer control (`Buzzer_PIN`) | 23 | GPIO23 to an active-high buzzer input or compatible driver | HIGH during a ring, held steadily for the duration | `OUTPUT`, then LOW after the 500 ms delay |
| DS3231 `SDA` (`RTC_SDA`) | 21 | DS3231 SDA, I²C data | Open-drain bus, idle HIGH through pull-up | `Wire.begin(21, 22)` before RTC probe |
| DS3231 `SCL` (`RTC_SCL`) | 22 | DS3231 SCL, I²C clock | Open-drain bus, idle HIGH through pull-up | Same `Wire.begin` call |
| Pairing PIN recovery (`PAIR_RESET_PIN`) | **4** | Normally open button from GPIO4 to GND | LOW pressed, HIGH released | `INPUT_PULLUP` during security init after the RTC probe and record loading |
| UART0 TX/RX | 1 / 3 | Classic ESP32 Dev Module default UART0, normally routed through the DevKit USB–UART bridge | UART signals, 115200 baud | `Serial.begin(115200)` first in the sketch. GPIO1/3 are Arduino core board defaults and are not assigned by the sketch. |

Sources are [BellConfig.h](../reference_arduino/BellConfig.h), [BellSecurity.h](../reference_arduino/BellSecurity.h), [BellSecurity.cpp](../reference_arduino/BellSecurity.cpp), [setup](../reference_arduino/ESP32_Smart_Bell_V1_8.ino#L22) and [BellScheduler.cpp](../reference_arduino/BellScheduler.cpp). The DS3231's 7-bit I²C address is `0x68`. The sketch relies on RTClib for it. The installed Arduino core supplies a default 100 kHz I²C clock and 50 ms Wire transaction timeout. [Adafruit RTClib DS3231 driver](https://github.com/adafruit/RTClib/blob/master/src/RTC_DS3231.cpp), [DS3231 datasheet](https://www.analog.com/media/en/technical-documentation/data-sheets/DS3231.pdf#page=17).

## Wiring details and limits of the reference

- Use a common ground for the ESP32 and the peripheral logic. Ensure SDA/SCL pull-ups are compatible with 3.3 V ESP32 inputs, including any pull-ups already fitted to a DS3231 breakout. Confirm the breakout's supply and backup battery requirements against the module fitted. The firmware assigns only SDA/SCL and leaves DS3231 `INT/SQW` and `32kHz` unused. [DS3231 datasheet](https://www.analog.com/media/en/technical-documentation/data-sheets/DS3231.pdf).
- Confirm the fitted LED, relay and buzzer circuits against the table before relying on it for load wiring. The sketch defines GPIO logic only. It gives no LED resistor value, relay or buzzer supply voltage/current, driver part, relay contact connections or peripheral power sequencing. GPIO16 must be available on the module used. GPIO2 participates in ESP32 boot strapping. Test the output levels and reset transients with the bell load disconnected. [ESP32 GPIO guide](https://docs.espressif.com/projects/esp-idf/en/v5.5.4/esp32/api-reference/peripherals/gpio.html).
- The compiled Arduino source uses GPIO4 and reports `reset_gpio:4` over BLE. The Arduino README, recovery walkthrough and Serial message say GPIO25. Both specify a normally open contact to GND with an internal pull-up. The Arduino source requires 10050 ms sampled continuously LOW before staging a reset.
- In Arduino, the pins are driven to the off levels only when `setup()` reaches the output configuration. The reference does not define levels from power-on until that point, and a configured direction precedes its initial output write. For M0 the firmware does not configure the bell outputs. Use a bare USB-powered DevKit or disconnect the external bell load and its drivers for the first M0 boot. The active-low relay input needs particular attention when its GPIO is left at reset state.

See [M0 hardware test](MIGRATION_ROADMAP.md#m0-hardware-test) for the USB-only test and [NVS backup procedure](NVS_STORAGE_FORMAT.md#back-up-the-original-device-before-m0) before using the original unit.

## Configure native ESP-IDF pin assignments

From `firmware/`, run `idf.py menuconfig` and open **SmartBell Configuration → Hardware Configuration**. Save the settings, build the firmware, and flash it after matching the wiring to the selected pins.

| Setting | Fresh build default |
| --- | --- |
| LED GPIO | GPIO2 |
| Relay GPIO | GPIO16 |
| DS3231 SDA GPIO | GPIO21 |
| DS3231 SCL GPIO | GPIO22 |
| PIN recovery button GPIO | GPIO4 (GPIO25 in the saved rollback configuration) |

Give each signal a distinct GPIO. The build rejects invalid GPIO numbers, input-only GPIOs, flash pins GPIO6–11, and the active UART console pins. The recovery button uses the ESP32's internal pull-up. Check your module pinout for pins reserved by memory or other hardware. GPIO16 and GPIO17 can be reserved by PSRAM, and strapping pins need the correct levels at boot. [ESP32 GPIO guide](https://docs.espressif.com/projects/esp-idf/en/v5.5.4/esp32/api-reference/peripherals/gpio.html).

## Native M10 PIN recovery button

The saved rollback build uses **GPIO25**. Set **PIN recovery button GPIO** to **4** for a unit wired to the compiled Arduino source. The selected pin appears in `GET_SECURITY_STATUS` and in the boot log.

Wire the selected GPIO through a normally open push button to GND. Set **SmartBell Configuration → Security Configuration → PIN recovery button hold time (ms)** in `idf.py menuconfig`. The default is 10000 ms and the range is 1000–60000 ms. The monitor arms after a stable HIGH release and stages recovery after a continuous sampled LOW hold for the selected time plus 50 ms of debounce. Press and release messages appear even with quiet serial logging. A hold that spans the restart must be released before the monitor can arm again. [M10 recovery test](M10_PIN_MANAGEMENT_TEST.md#physical-pin-recovery), [ESP32 GPIO guide](https://docs.espressif.com/projects/esp-idf/en/v5.5.4/esp32/api-reference/peripherals/gpio.html).
