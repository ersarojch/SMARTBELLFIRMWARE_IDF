# SmartBell M1 LED and relay test

M1 adds the native LED and relay output driver on the same classic ESP32, ESP-IDF v5.5.4 and UART0 115200 baud configuration used for M0. The bench commands are available only when the UART test option is enabled and initialization succeeds. The normal build leaves both outputs inactive after startup. **The owner confirmed M1 hardware acceptance.** For the current firmware and shared UART bench menu, see the [M2 test guide](M2_RTC_DRIVER_TEST.md).

## GPIO and wiring

| Signal | ESP32 GPIO | Ringing | Idle | Bench connection |
| --- | --- | --- | --- | --- |
| LED | 2 | HIGH | LOW | Use the board's active-high indicator if fitted, or measure GPIO2 relative to ground. |
| Relay control | 16 | LOW | HIGH | Measure GPIO16 relative to ground. For a driver test, use the board's verified 3.3 V-compatible active-low relay input with a common logic ground. |

The Arduino setup makes both pins outputs and writes GPIO2 LOW and GPIO16 HIGH after its 500 ms startup delay. Ringing reverses those levels together. The relay model, supply and contact wiring are absent from the reference. Start on a USB-powered ESP32 DevKit with the external relay driver and bell load disconnected. GPIO2 is a boot strapping pin, and GPIO16 must be available on your module. To check load-driver behavior after the logic test, keep the bell load disconnected while verifying the relay module. See the [Arduino hardware analysis](HARDWARE_CONFIGURATION.md) and [ESP32 GPIO guide](https://docs.espressif.com/projects/esp-idf/en/v5.5.4/esp32/api-reference/peripherals/gpio.html).

M1 preloads the inactive levels before enabling the GPIO output drivers. Firmware control begins at application initialization. Levels before that point, including during reset and bootloader startup, depend on the module and attached hardware. Observe those intervals with a scope if you need to verify the relay input stays inactive from power-on.

## Public functions

All functions take task-context calls. Timing and GPIO state are serialized so subsequent UART, BLE and scheduler code can call the same driver.

| Function | Behavior |
| --- | --- |
| `esp_err_t bell_output_init(void)` | Drive the inactive levels and create one timer. Subsequent successful calls reuse that timer and leave the current ring state intact. Initialization failures propagate to `main`. |
| `esp_err_t bell_output_start(uint32_t duration_ms)` | Start one ring for an inclusive `1000`–`60000` ms. Returns `ESP_ERR_INVALID_ARG` outside the range. Returns `ESP_ERR_INVALID_STATE` for a valid request while ringing or before initialization. A busy rejection leaves the running timer alone. |
| `esp_err_t bell_output_stop(void)` | Force both outputs inactive and cancel the timer. Safe while idle after initialization. Returns `ESP_ERR_INVALID_STATE` before initialization. |
| `bool bell_output_is_ringing(void)` | Read the driver's active state. Returns `false` before initialization. |

Arduino checks elapsed `millis()` in its scheduler loop. M1 arms a task-dispatched one-shot `esp_timer` before driving the two GPIOs in succession. The timer is reused. A timer-arm failure leaves the pins inactive, and a GPIO start failure attempts to restore both inactive levels. The timer callback turns the outputs off after the interval without blocking for the ring duration. A callback already dispatched at the time of a manual stop cannot cut short the next armed ring. Software scheduling can add dispatch latency. [ESP-IDF ESP Timer](https://docs.espressif.com/projects/esp-idf/en/v5.5.4/esp32/api-reference/system/esp_timer.html).

## Enable, build, flash and monitor

Run these commands in the same terminal. In `idf.py menuconfig`, open **SmartBell → Enable M1 bell output UART test mode**, enable it, save and exit. This sets `CONFIG_SMARTBELL_BELL_OUTPUT_TEST=y` in the active `sdkconfig`. The option defaults to off.

```sh
export IDF_TOOLS_PATH=/media/saroj/soft/espressif
source /media/saroj/soft/espressif/esp-idf-v5.5.4/export.sh
cd /media/saroj/soft/esp/Starting/electronic_bell/firmware
idf.py menuconfig
idf.py build
PORT=/dev/ttyUSB0
idf.py -p "$PORT" flash
idf.py -p "$PORT" monitor
```

Set `PORT` to the test board's actual port and close other serial applications first. If you test on the original SmartBell, follow the [NVS backup and partition checks](NVS_STORAGE_FORMAT.md#back-up-the-original-device-before-m0) before the flash step. Exit the monitor with `Ctrl+]`. After the test, clear the same menu option, save, run `idf.py build`, and flash the normal image with `idf.py -p "$PORT" flash`. The normal image omits the bench command code. [ESP-IDF project configuration](https://docs.espressif.com/projects/esp-idf/en/v5.5.4/esp32/api-guides/kconfig/index.html), [ESP-IDF flash and monitor commands](https://docs.espressif.com/projects/esp-idf/en/v5.5.4/esp32/api-guides/tools/idf-py.html).

## Procedure and acceptance criteria

1. Boot or reset the board. Check for all five M0 lines, the M1 marker, the GPIO assignment log and `Initialization successful`. Measure GPIO2 LOW and GPIO16 HIGH once initialization completes. Confirm neither output enters the ringing state while waiting for input.
2. Send each command as a single character followed by Enter. Commands accept CR, LF, or CRLF. `?` should report `Ringing: no` before starting.

   | Command | Expected result |
   | --- | --- |
   | `1` | GPIO2 HIGH and GPIO16 LOW for about 1 s, then both idle. |
   | `3` | Same behavior for about 3 s. |
   | `5` | Same behavior for about 5 s. |
   | `s` | Stop an active ring immediately and restore both idle levels. |
   | `?` | Report `Ringing: yes` during a ring and `Ringing: no` after it ends. |
   | `i` | Submit 999 ms and log `Invalid duration`. |
   | `o` | Submit 60001 ms and log `Invalid duration`. |

3. Start `5`, then send `3` during the ring. Expect `Bell is already ringing` and a single pulse ending at the original 5 s deadline. Try `i` or `o` during a ring and check that it leaves that pulse intact. While idle, invalid durations must leave both GPIOs idle.
4. Start `5`, confirm the active status with `?`, then stop with `s` before timeout. Check idle levels and use `?` again. Start `3` after the stop and verify it gets its own full interval. Repeat several times, including a stop close to timer expiry.
5. Flash the normal build after disabling test mode. Check the startup banner and inactive levels on reset. `1` followed by Enter should produce no ringing or test output. Hardware acceptance requires the observed pin levels, manual stop, timeout and re-trigger behavior to match the steps above.

## Example serial output

Timestamps are omitted below. The actual line for free heap contains the number of bytes on the running device.

```text
[SMARTBELL] ESP-IDF firmware
[SMARTBELL] Milestone M0
[SMARTBELL] System initialized
[SMARTBELL] ESP-IDF version: v5.5.4
[SMARTBELL] Available heap: <free bytes> bytes
[SMARTBELL] Milestone M1
I (...) BELL_OUTPUT: LED GPIO2 active HIGH, relay GPIO16 active LOW
I (...) BELL_OUTPUT: Initialization successful
I (...) BELL_TEST: UART test enabled. Send one key followed by Enter.
I (...) BELL_TEST: 1/3/5=ring seconds, s=stop, ?=status, i/o=invalid duration
I (...) BELL_OUTPUT: Bell started
I (...) BELL_OUTPUT: Ring duration: 3000 ms
I (...) BELL_TEST: Ringing: yes
W (...) BELL_OUTPUT: Bell is already ringing
I (...) BELL_OUTPUT: Bell stopped
I (...) BELL_TEST: Ringing: no
W (...) BELL_OUTPUT: Invalid duration: 999 ms (allowed 1000..60000)
```

The reference also drives a buzzer on GPIO23. M1 exercises GPIO2 and GPIO16 only. Scheduler queueing, its scheduled-ring gap, RTC, persistent storage, JSON commands and BLE are deferred. The driver reports software ring state. Verify actual relay movement or contact switching at the bench when needed. Retain the serial capture and measured on-times for hardware sign-off.
