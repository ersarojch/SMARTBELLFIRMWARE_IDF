# SmartBell M3 UART JSON tests

M3 uses the installed ESP-IDF v5.5.4 cJSON component on classic ESP32. Both the normal JSON firmware and the M1/M2 bench variant build without compiler warnings. Host tests cover parser validation, driver dispatch, simulated allocation failure and released parse allocations. The M0–M2 hardware results were confirmed by the owner. **M3 hardware acceptance is pending.**

## Architecture and UART limits

- `bell_commands_process()` takes a request pointer and byte length, a UART or BLE context, a caller-owned response buffer and capacity, and an output response length. It accepts a length-delimited request without a trailing NUL, uses case-sensitive names and checks depth before cJSON recursion. The processor releases the cJSON tree after dispatch. Replies are serialized directly into the caller's buffer. An `ESP_OK` result has a NUL-terminated JSON reply, with the returned length excluding that NUL. A command error still returns an `ESP_OK` API result if the error reply was serialized. The minimum capacity is `BELL_COMMAND_MIN_RESPONSE_CAPACITY` (128 bytes). It is checked before dispatch so an undersized buffer cannot start the bell or set the RTC. An unauthenticated BLE context returns an API error with no JSON reply. A future BLE transport must still apply the reference forced-PIN-change gate and handle pairing/security commands. Only the four shared commands below exist in M3. [cJSON parsing and printing API](https://github.com/DaveGamble/cJSON/blob/master/README.md).
- `uart_transport_run()` owns console UART0 RX in `app_main`, using ESP-IDF's UART event queue. The console stays at **115200 baud, 8N1**, on the standard ESP32 UART0 pins. There is no extra application task. The RX ring is 2048 bytes, the command frame allows 1200 bytes excluding CR and LF, and the response allows 1280 JSON bytes plus line framing. LF submits a command and CR is stripped, including in CRLF. Blank lines are ignored. Reads can split or coalesce commands. One reply line is written through the console's locked stdout stream, which keeps normal diagnostics between JSON frames. [ESP-IDF UART driver](https://docs.espressif.com/projects/esp-idf/en/v5.5.4/esp32/api-reference/peripherals/uart.html), [ESP-IDF console stream locking](https://docs.espressif.com/projects/esp-idf/en/v5.5.4/esp32/api-guides/stdio.html).
- Native RX waits are bounded at 100 ms while idle partial lines remain buffered. An overlong frame retains only enough bytes to report the original size error and recovers after LF. UART receive errors or detected loss of event synchronization discard damaged data through LF. The Arduino command frame limit is also 1200 bytes. The Arduino ESP32 core's default RX ring was 256 bytes and the sketch had no explicit UART reply cap. BLE packet, assembly and response limits are separate. See [Arduino BLE framing](COMMAND_PROTOCOL.md#ble-multipart-framing-and-bounds).

## Exact request and reply examples

| Send one JSON line | Expected reply |
| --- | --- |
| `{"cmd":"GET_TIME"}` with a valid RTC | `{"status":"success","cmd":"GET_TIME","rtc_ready":true,"datetime":"2026-12-15T10:56:00"}`. The timestamp is the actual clock value. |
| `{"cmd":"GET_TIME"}` with an invalid or unavailable RTC | `{"status":"error","cmd":"GET_TIME","rtc_ready":false,"datetime":null}` |
| `{"cmd":"SYNC_RTC","datetime":"2026-12-15T10:56:00"}` | `{"status":"success","cmd":"SYNC_RTC","message":"DS3231 RTC synchronized to supplied local date/time"}` |
| `{"cmd":"TEST_BELL","duration":3000}` | `{"status":"success","cmd":"TEST_BELL","message":"Manual LED test started"}` |
| `{"cmd":"STOP_BELL"}` | `{"status":"success","cmd":"STOP_BELL","message":"Bell stopped and pending rings cleared"}` |
| `{"cmd":"TEST_BELL","duration":1000}` while a ring is active | `{"status":"error","cmd":"TEST_BELL","message":"Bell is already ringing"}` |
| `{"cmd":"TEST_BELL"}` or `{"cmd":"TEST_BELL","duration":3000.0}` | `{"status":"error","cmd":"TEST_BELL","message":"duration must be 1000..60000 milliseconds"}` |
| `{"cmd":"SYNC_RTC"}` | `{"status":"error","cmd":"SYNC_RTC","message":"datetime is required: YYYY-MM-DDTHH:MM:SS"}` |
| `{"cmd":"SYNC_RTC","datetime":"2027-02-29T10:56:00"}` | `{"status":"error","cmd":"SYNC_RTC","message":"Invalid local datetime; use YYYY-MM-DDTHH:MM:SS"}` |
| A valid `SYNC_RTC` request with the RTC disconnected or write verification failing | `{"status":"error","cmd":"SYNC_RTC","message":"Unable to synchronize DS3231 RTC"}` |
| `{` | `{"status":"error","cmd":"UNKNOWN","message":"Invalid JSON command"}` |
| `{}` or `{"cmd":42}` | `{"status":"error","cmd":"UNKNOWN","message":"cmd must be a string"}` |
| `{"cmd":"SET_TIME"}` | `{"status":"error","cmd":"SET_TIME","message":"Unknown command"}` |
| `{"cmd":"CHANGE_PIN"}` | `{"status":"error","cmd":"CHANGE_PIN","message":"Unknown command"}` |
| Line over 1200 non-CR bytes followed by LF | `{"status":"error","cmd":"UNKNOWN","message":"Command too long (max 1200 chars)"}` |

Use the current local time when setting the RTC. `SYNC_RTC` accepts exact `YYYY-MM-DDTHH:MM:SS` in Gregorian years 2000–2099 and acknowledges after M2 readback verification. `TEST_BELL` requires a whole-number JSON token from 1000 through 60000 ms. Arduino uses strict integer types here and requires a duration on every request. `STOP_BELL` is safe while idle. Its message is the original Arduino text in M3, where scheduling is deferred. The outputs in M3 are the M1 GPIO2 LED and GPIO16 relay. The original Arduino also operates GPIO23 for the buzzer.

Deferred schedules are `GET_SCHEDULES`, `ADD_SCHEDULE`, `UPDATE_SCHEDULE`, `DELETE_SCHEDULE`, `CLEAR_SCHEDULES`. Deferred profiles are `GET_PROFILES`, `ADD_PROFILE`, `UPDATE_PROFILE`, `DELETE_PROFILE`, `SET_ACTIVE_PROFILE`. Deferred holiday/vacation commands are `GET_HOLIDAYS`, `ADD_HOLIDAY`, `UPDATE_HOLIDAY`, `DELETE_HOLIDAY`, `CLEAR_HOLIDAYS`. BLE, `GET_SECURITY_STATUS`, `CHANGE_PIN`, NVS application storage and automatic schedule execution are outside M3.

## Build, flash and monitor

Use a spare classic ESP32 and start with the external bell load disconnected. If testing the original SmartBell, complete the [NVS backup and partition checks](NVS_STORAGE_FORMAT.md#back-up-the-original-device-before-m0) before flashing. Close any other serial app on the port.

```sh
export IDF_TOOLS_PATH=/media/saroj/soft/espressif
source /media/saroj/soft/espressif/esp-idf-v5.5.4/export.sh
cd /media/saroj/soft/esp/Starting/electronic_bell/firmware
idf.py menuconfig
```

Ensure **SmartBell → Enable SmartBell UART bench commands** is unchecked, save and exit. This selects the normal JSON receiver. Check the option instead for a separate build using the earlier M1 single-key and M2 `RTC_READ`, `RTC_STATUS`, `RTC_PROBE`, and `RTC_SET` commands. One build uses one receiver. The workspace configuration defaults to JSON for M3.

```sh
PORT=/dev/ttyUSB0
idf.py --no-hints build
idf.py -p "$PORT" flash
python -m serial.tools.miniterm --echo --eol LF "$PORT" 115200
```

Use the board's actual port. Open Miniterm and press the board's EN/reset button to see the M0–M3 banners, bell and RTC startup messages, and `UART_JSON: UART0 ready at 115200 baud. Send one JSON object followed by LF.` The `--echo` option shows what you type, and `--eol LF` makes Enter submit a JSON frame. The installed `idf.py monitor` defaults to CR on ESP32. For its log decoding features, start it directly with `python -m esp_idf_monitor -p "$PORT" -b 115200 --target esp32 --eol LF build/smartbell.elf`. Exit either terminal with `Ctrl+]`. [ESP-IDF flash and monitor commands](https://docs.espressif.com/projects/esp-idf/en/v5.5.4/esp32/api-guides/tools/idf-py.html).

If the startup tag is `BELL_TEST` and a JSON line yields `Unknown test command`, the board is running bench firmware. Clear the bench option in `menuconfig`, rebuild, and flash the JSON firmware. The `UART_JSON` startup tag identifies the image that accepts JSON.

## Hardware acceptance and regressions

1. Verify the original five M0 startup lines and the M1–M3 markers. Check that GPIO2 is LOW and GPIO16 is HIGH after startup. Verify the UART receiver reports readiness and that startup produces no ring or RTC write.
2. Send `{"cmd":"GET_TIME"}` twice a few seconds apart. Verify local time advances. Set the correct local time with `SYNC_RTC`, read it back, reset the ESP32 and confirm it persists. Reject `2027-02-29T10:56:00` without disturbing the current time.
3. With a disconnected bell load, send `{"cmd":"TEST_BELL","duration":5000}` and then send a second valid `TEST_BELL` before expiry. Expect one pulse at GPIO2 HIGH and GPIO16 LOW, a busy error, and no extension. Start a separate ring and send `STOP_BELL` before expiry. The outputs must return to idle promptly. Try missing, string, Boolean, floating-point and out-of-range durations while idle. All must leave both outputs idle.
4. Send two JSON objects on separate lines without a pause. Confirm two complete replies in order. Split a `GET_TIME` across serial writes, wait longer than 100 ms before sending the rest and a newline, and confirm one reply. Try LF, CRLF, and blank lines. Check that each parsed reply occupies a complete line even when native bell logs appear around it.
5. Send a 1201-byte line followed by LF, then send a fresh `GET_TIME`. The monitor should show the exact size error and the next valid response. To generate an overlength line that would otherwise start the bell, run the shell command below and paste the entire generated line. The relay should stay idle.

   ```sh
   python3 -c 'start = "{\"cmd\":\"TEST_BELL\",\"duration\":3000,\"extra\":\""; print(start + "x" * (1199-len(start)) + "\"}")'
   ```

6. Power off, disconnect the DS3231 and boot. `GET_TIME` must return `rtc_ready:false` with `datetime:null`. `TEST_BELL` and `STOP_BELL` must still work. Reconnect the RTC with power off. Use a bench-mode build for the direct M2 OSF diagnostics if needed. [M2 RTC bench tests](M2_RTC_DRIVER_TEST.md).

Run the host command tests after building once and activating the installed IDF environment. The harness uses the same cJSON sources as the firmware and replaces the RTC and bell hardware calls with controlled fixtures.

```sh
bash tests/run_command_tests.sh
```

M3 keeps the Arduino replies for ordinary supported requests. Compatibility differences are concentrated in invalid input and device failures. The native processor requires one complete JSON object, rejects ambiguous command keys and nonstandard number spellings, and produces a null timestamp when the clock is untrusted. Unsupported commands use the Arduino `Unknown command` envelope. Busy requests leave the current ring deadline intact, and the LED/relay driver continues timing on its own.
