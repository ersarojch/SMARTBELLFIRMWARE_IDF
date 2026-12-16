# SmartBell M2 DS3231 RTC test

M2 adds the native ESP-IDF v5.5.4 I²C master and DS3231 driver for the classic ESP32. It retains the M0 startup output and the hardware-tested M1 bell driver. **M2 hardware acceptance is pending.**

The normal and bench variants built without warnings. Host checks with simulated peripherals covered all 36,525 supported calendar dates, 12-hour conversion, failed transaction recovery, write verification before OSF clearing, and the shared M1/M2 UART commands.

## Reference behavior

Arduino initializes USB serial, waits 500 ms, sets the bell outputs inactive and calls `Wire.begin(21, 22)`. `rtc.begin()` probes the DS3231 at 7-bit address `0x68`. On a failed probe, the sketch reports the failure and loops before NVS, scheduling and BLE startup. A successful probe is followed by `!rtc.lostPower() && rtc.now().isValid()`. The lost-power call reads the DS3231 oscillator-stop flag (OSF). The sketch reads the battery-backed clock on restart and only adjusts it when commanded. The installed Arduino-ESP32 3.3.4 Wire defaults are controller 0, 100 kHz and a 50 ms transaction timeout. The installed RTClib 2.1.1 handles the DS3231 address and register conversion. [Arduino setup](../reference_arduino/ESP32_Smart_Bell_V1_8.ino#L22), [Arduino Wire source](https://github.com/espressif/arduino-esp32/blob/3.3.4/libraries/Wire/src/Wire.cpp), [Arduino ESP32 I²C defaults](https://github.com/espressif/arduino-esp32/blob/3.3.4/cores/esp32/esp32-hal-i2c.c), [RTClib DS3231 source](https://github.com/adafruit/RTClib/blob/2.1.1/src/RTC_DS3231.cpp).

Arduino uses RTClib `DateTime` with a 2000-based year and binary month/day/hour/minute/second fields. It computes weekday from the calendar using Sunday 0 through Saturday 6. When programming the DS3231 weekday register, Arduino maps Sunday to 7 and keeps Monday through Saturday as 1–6. Shared date helpers validate Gregorian dates in 2000–2099 and use `YYYYMMDD` keys for timetable comparisons. `GET_TIME` reports `rtc_ready` and `YYYY-MM-DDTHH:MM:SS`, even when the readiness flag is false. The set command is `SYNC_RTC`. It accepts that exact local timestamp in `datetime`, calls `rtc.adjust()`, then sets readiness and resets scheduler clock state. RTClib clears OSF in `adjust()` without a verified calendar readback. SmartBell uses local wall time with no UTC conversion or daylight-saving calculation. [Arduino commands](../reference_arduino/BellCommands.cpp#L60), [Arduino date validation](../reference_arduino/BellStorage.cpp#L5), [Arduino weekday use](../reference_arduino/BellScheduler.cpp#L14), [RTClib weekday mapping](https://github.com/adafruit/RTClib/blob/2.1.1/src/RTClib.h).

## Wiring and I²C settings

| Item | Connection or setting |
| --- | --- |
| SDA | DS3231 SDA to ESP32 GPIO21 |
| SCL | DS3231 SCL to ESP32 GPIO22 |
| Power and ground | Use a breakout supply compatible with the module and common ESP32/DS3231 ground. SDA and SCL pull-ups must go to 3.3 V. |
| Battery | Use the backup battery specified for the breakout to test time retention. |
| Bus | ESP32 I²C controller 0, 100 kHz, address `0x68` (7-bit, unshifted) |
| Timeout | 50 ms passed to the native driver for each probe, register read or register write |

The clock and timeout match the Arduino core. M2 selects the ESP-IDF default clock source, a seven-cycle glitch filter and internal pull-ups. Use suitable external pull-ups or verified pull-ups already on the breakout. Bus and device handles are reused. The driver serializes bus operations and reads the time registers in one combined register-select and read transfer. The DS3231 latches the calendar on START, so ordinary reads yield a coherent timestamp across a rollover. [ESP-IDF v5.5.4 I²C master guide](https://docs.espressif.com/projects/esp-idf/en/v5.5.4/esp32/api-reference/peripherals/i2c.html), [DS3231 datasheet](https://www.analog.com/media/en/technical-documentation/data-sheets/DS3231.pdf).

## RTC driver contract

`rtc_datetime_t` has `uint16_t year` and `uint8_t month`, `day`, `hour`, `minute`, `second` and `day_of_week`. Valid values are Gregorian year `2000–2099`, month `1–12`, day `1` through the month's last day, hour `0–23` and minute/second `0–59`. The output weekday is calculated from the calendar. Setting time ignores the caller's weekday and programs the matching DS3231 value. Native reads validate BCD and decode either 12-hour (including midnight/noon) or 24-hour registers. Writes use 24-hour encoding. A set century bit is outside the supported range and invalidates the timestamp rather than aliasing a year in 2000–2099. [DS3231 register map](https://www.analog.com/media/en/technical-documentation/data-sheets/DS3231.pdf#page=11).

| Public function | Behavior |
| --- | --- |
| `rtc_driver_init()` | Initialize/reuse the bus and device handle, then probe address `0x68`. It leaves the clock and flags intact. A successful probe means that the address responded. |
| `rtc_driver_get_time(&datetime)` | Return a usable timestamp only when the calendar is valid, OSF is clear and no local write remains unverified. On error the output argument retains its previous value. Untrusted time returns `ESP_ERR_INVALID_RESPONSE`. I²C errors propagate. |
| `rtc_driver_set_time(&datetime)` | Validate input, program the seven registers in one write, verify the time and hardware weekday, then clear OSF if it was set. Invalid input returns `ESP_ERR_INVALID_ARG` before I²C writes. Failed verification returns an error. |
| `rtc_driver_get_status(&status)` | Read fresh availability, calendar validity, OSF and combined time validity. `ESP_OK` can accompany invalid time. OSF is meaningful only while available. |
| `rtc_driver_is_available()` | Return the last observed communication state without reading hardware. Use `rtc_driver_get_status()` or `rtc_driver_init()` for a fresh check. |

RTC operations take task-context calls. One RTC lock keeps the write, readback, OSF update and verify sequence from interleaving with other RTC calls. The readback accepts the requested second or the following second, including a valid date rollover. The driver writes OSF only after verification and reads the status register again to confirm that it cleared. It preserves the alarm flags and 32 kHz enable setting. A failed or interrupted write detected in the current boot leaves a RAM flag that makes subsequent timestamps untrusted until a new verified set. Across an ESP32 restart validity is inferred from the battery-backed calendar and hardware OSF. The driver uses no application NVS. [DS3231 OSF and alarm flag behavior](https://www.analog.com/media/en/technical-documentation/data-sheets/DS3231.pdf#page=14).

Compared with Arduino, M2 logs a missing RTC and keeps startup and the bench console usable. Native reads reject untrusted timestamps and check the status on each request. M2 writes require readback before clearing OSF and handle 12-hour hardware values explicitly. The verified M1 bell output initialization still runs first, and the RTC work does not ring the bell or adjust time at boot. The production JSON commands, scheduler and BLE synchronization are future milestones.

## Enable and flash the bench build

Use a spare classic ESP32 DevKit with the external bell load disconnected. If using the original unit, complete the [NVS backup and partition checks](NVS_STORAGE_FORMAT.md#back-up-the-original-device-before-m0) before flashing. Set `PORT` to the actual board and close other serial applications.

```sh
export IDF_TOOLS_PATH=/media/saroj/soft/espressif
source /media/saroj/soft/espressif/esp-idf-v5.5.4/export.sh
cd /media/saroj/soft/esp/Starting/electronic_bell/firmware
idf.py menuconfig
```

In the menu, enable **SmartBell → Enable SmartBell UART bench commands**, save and exit. The existing `CONFIG_SMARTBELL_BELL_OUTPUT_TEST` controls the shared reader. It defaults to disabled. M2 was built with the workspace option disabled, so enable it before flashing the bench build.

```sh
PORT=/dev/ttyUSB0
idf.py --no-hints build
idf.py -p "$PORT" flash
idf.py -p "$PORT" monitor
```

Use 115200 baud and send each command followed by Enter. Monitor exits with `Ctrl+]`. After testing, clear the same menu option, save and run `idf.py --no-hints build` again for the normal image. [ESP-IDF flash and monitor commands](https://docs.espressif.com/projects/esp-idf/en/v5.5.4/esp32/api-guides/tools/idf-py.html).

## Bench commands and acceptance checks

| Send | Expected result |
| --- | --- |
| `RTC_PROBE` | Reports detection at `0x68`, no response, or a probe error. A probe never changes date/time or OSF. |
| `RTC_STATUS` | Reports availability, whether the calendar decodes, `OSF: set/clear` and combined time validity. An I²C failure reports `OSF: unknown`. |
| `RTC_READ` | Displays `YYYY-MM-DDTHH:MM:SS` and weekday if valid. Otherwise it reports an error or unconfirmed clock validity without printing a timestamp. |
| `RTC_SET 2028-02-29T23:59:58` | Sets a valid leap-day local timestamp and reports `Time set and verified`. Reads on either side of midnight should give a valid Tuesday-to-Wednesday rollover if taken close enough to the set. |
| `RTC_SET 2027-02-29T12:00:00` | Rejects an invalid leap day. `RTC_SET 2100-01-01T00:00:00` and `RTC_SET 2028-02-29T24:00:00` are also rejected. |

1. With the DS3231 connected, reset the ESP32. Verify all five M0 lines and both M1 and M2 markers. After M1's initialization log, expect I²C setup and RTC detection. A previously valid clock should report date, time and validity. Check idle GPIO2 LOW and GPIO16 HIGH with the bell load disconnected.
2. Send `RTC_PROBE`, `RTC_STATUS`, and `RTC_READ`. Wait two or more seconds and send `RTC_READ` again. Confirm the clock advances. Send a valid `RTC_SET`, read it back and confirm it advances again. Test invalid values and confirm they do not change the running clock. Restore the desired local date and time afterward.
3. With a known good backup battery, reset the ESP32 and confirm the RTC keeps time. On a spare RTC module, optionally remove both its main supply and backup battery with the module powered down. Reconnect a suitable supply and check `RTC_STATUS` and `RTC_READ`. If OSF is set, `RTC_READ` must report unconfirmed time. Verify the flag stays set through a probe and subsequent read, clears only after a valid set succeeds, and the clock then advances.
4. Power off the ESP32, disconnect the RTC and boot again. Confirm it reports the missing device, with the M1 outputs idle and the bench console responsive. Reconnect with power off and reboot to verify detection and RTC reads recover.
5. Repeat the M1 `1`, `3`, `5`, `s`, `?`, `i` and `o` commands. Send `3` during `5` and confirm busy rejection without extending the pulse. Send `RTC_STATUS` while a five-second ring is active and verify it still times out normally. Flash the normal variant with the shared menu option off and confirm it boots, reports RTC status and stays idle with bench commands unavailable. See [M1 bell output tests](M1_BELL_OUTPUT_TEST.md).

### Example startup and UART output

This example assumes a valid clock and the bench build. Native log prefixes include timestamps that depend on the test board.

```text
[SMARTBELL] Milestone M2
I (...) I2C: Bus initialized
I (...) I2C: SDA=21 SCL=22
I (...) RTC: DS3231 detected at address 0x68
I (...) RTC: Initialization successful
I (...) RTC: Date: 2028-02-29
I (...) RTC: Time: 23:59:58
I (...) RTC: Time valid
I (...) RTC: Available: yes, Calendar valid: yes, OSF: clear, Time valid: yes
I (...) RTC: 2028-02-29T23:59:59 weekday=2 (Sun=0)
```

An absent chip can show `DS3231 not detected at address 0x68`. A bus fault produces an I²C error and an untrusted clock shows `Clock validity not confirmed`. RTC logging occurs at startup or on request. The driver does not measure drift or monitor the clock continuously. Send two reads to verify progression and use the hardware checks above to verify the breakout, wiring and backup supply.
