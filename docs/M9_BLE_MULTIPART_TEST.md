# SmartBell M9 BLE multipart test

M9 uses the installed SmartBell Android app and the Arduino V1.8 BLE contract. M0–M8 were accepted on hardware. M9 builds and passes host tests. M9 hardware acceptance is pending.

To unlock the app on a factory-PIN board, use the [M10 PIN management test](M10_PIN_MANAGEMENT_TEST.md) first, then return here for the multipart dashboard tests.

## Wire protocol

The preferred ATT MTU is 247. Each RX write with response carries up to `min(MTU - 3, 244)` bytes. Each TX notification carries up to `min(MTU - 3, 100)` bytes. At MTU 247 these are 244 and 100 bytes. At MTU 23 both are 20 bytes. SmartBell requests 247 and sends multipart RX data in 20-byte writes.

- **RX** sends one complete JSON object as a short write, or sends `@BEGIN`, raw bytes in one or more writes and `@END`. The server assembles up to 3500 bytes. Control recognition matches the entire ATT write after trimming whitespace. Data appends the actual received bytes, including whitespace. The dispatcher validates complete JSON and UTF-8 once after assembly.
- **TX** sends a short response directly as JSON. A longer response of up to 12000 bytes starts with `@START:<total_bytes>`. The first `@NEXT` returns `@DATA:1:<bytes>`. Each subsequent `@NEXT` advances the decimal sequence. After the final data chunk, send one more `@NEXT` to receive `@DONE` and release the reply.
- Each `@DATA:<sequence>:` prefix counts toward the TX frame limit. At sequence 1 the prefix is eight bytes, leaving 92 data bytes at MTU 247 or 12 at MTU 23. At sequence 10 the prefix is nine bytes. A chunk may divide a UTF-8 code point. The app concatenates the raw bytes before decoding.

For example, these four RX writes form the same `GET_TIME` request as a short write. Send no line endings.

```text
@BEGIN
{"cmd":"GET_
TIME"}
@END
```

With a valid clock, an example response is `{"status":"success","cmd":"GET_TIME","rtc_ready":true,"datetime":"2026-12-15T11:27:02"}`. It fits one notification at MTU 247. At ATT MTU 23 this 87-byte reply starts with `@START:87`, and the first `@NEXT` returns `@DATA:1:{"status":"s`. The reply date and time come from the actual RTC. [Command protocol and exact errors](COMMAND_PROTOCOL.md#ble-multipart-framing-and-bounds), [Arduino framing source](../reference_arduino/BellBLE.cpp).

## Transfer state and recovery

| Event | Behavior |
| --- | --- |
| `@BEGIN` with no TX reply in progress | Open an RX assembly or replace an earlier RX assembly. |
| `@END` | Dispatch the completed request once. Empty RX gives `@ERROR:EMPTY_JSON`. A repeated `@END` with no assembly gives `@ERROR:NO_RX_TRANSFER` when TX is idle. While a reply is pending it gives `@ERROR:TX_BUSY`. |
| `@NEXT` | Send one TX data frame or the final `@DONE`. During RX assembly it gives `@ERROR:RX_IN_PROGRESS`. With no TX reply or active RX assembly it gives `@ERROR:NO_RESPONSE`. |
| New command while TX is pending | Return `@ERROR:TX_BUSY`, with `@NEXT` and `@CANCEL` handled first. |
| `@CANCEL` | Clear both transfers silently on BLE. This is used by the installed app when recovering from interrupted commands. |
| RX exceeds 3500 bytes or a GATT write is lost | Oversized assembly reports `@ERROR:RX_TOO_LARGE`. A rejected write produces an ATT error. M9 discards the remaining request until `@END`, `@CANCEL`, a fresh `@BEGIN`, or the idle timeout. |
| RX idle for more than 30 seconds | Clear the assembly. The interval is measured from `@BEGIN` or the last accepted fragment. |
| TX idle for more than 120 seconds | Release the response. The interval is measured from `@START` or the last prepared data frame. Both idle timeouts log locally and send no timeout frame. |
| Missing CCCD subscription, congestion or notification failure | The latest complete, MTU-sized frame is available on authenticated TX reads. The worker tracks one active notification submission. A timeout waiting for local notification completion pauses notification submission until the delayed completion arrives or the link reconnects. |
| Disconnect or loss of session authorization | Drop queued writes, reset assemblies, clear cached TX and subscription, and require authorization on the next connection. |

M9 retains the Arduino convention that a transfer control must fit the negotiated frame. `@ERROR:RX_IN_PROGRESS` and `@ERROR:NO_RX_TRANSFER` are 21 bytes each. At MTU 23 their attempted sends are logged and skipped. Arduino requests a notification after setting TX and advances its data offset without a delivery acknowledgment. M9 caches each frame for the session and uses Bluedroid's local completion event to pace notification submissions. The client's `@NEXT` is the application handshake. If the app loses a connection during a write, check the refreshed list before retrying. A mutation that already finished in firmware can survive a lost acknowledgment. [ESP-IDF v5.5.4 GATT server API](https://docs.espressif.com/projects/esp-idf/en/v5.5.4/esp32/api-reference/bluetooth/esp_gatts.html).

The four-entry GATT queue copies callback data. One worker owns the RX assembly, TX response and formatting storage. The 3500-byte RX buffer and 12005-byte TX serialization buffer are static. The latter includes five bytes of cJSON print headroom and still advertises at most 12000 JSON bytes. The scheduled ringing task and output timer remain independent of the transfer. The worker only locks shared session state for short snapshots and copying the single cached frame.

M9 uses the same device name, UUIDs, MTU preference, Secure Connections bonding and MITM authentication as M8. The firmware checks the live session on every frame and before dispatch and publishing. A factory-PIN device still restricts BLE to `GET_TIME`, `GET_SECURITY_STATUS` and an explicit deferred error for `CHANGE_PIN`. A previously configured, unrestricted spare can run ordinary RTC, manual bell, schedule, profile and holiday commands through the existing JSON handlers. PIN secrets and complete payloads stay out of the serial log.

## Build, flash and monitor

Use a bench ESP32 with the external bell load disconnected. For an original board, back up and verify its NVS partition before flashing. The existing local build enables the bench scheduler. A fresh default build leaves it disabled. Enable **SmartBell → Enable SmartBell automatic scheduler for bench testing** in `idf.py menuconfig` when running the scheduled-ring steps. [NVS backup instructions](NVS_STORAGE_FORMAT.md#back-up-the-original-device-before-flashing).

```sh
export IDF_TOOLS_PATH=/media/saroj/soft/espressif
source /media/saroj/soft/espressif/esp-idf-v5.5.4/export.sh
cd /media/saroj/soft/esp/Starting/electronic_bell/firmware
idf.py --no-hints build size
PORT=/dev/ttyUSB0
idf.py -p "$PORT" flash
python -m serial.tools.miniterm --echo --eol LF "$PORT" 115200
```

Use your actual serial port and close any other terminal using it before flashing. Miniterm echoes UART test commands as you type. Exit with `Ctrl+]`. Use `idf.py -p "$PORT" monitor` if you only want to view logs.

## Test with SmartBell on Android

1. Open the already installed **Smart Bell Controller** app. Allow Bluetooth and **Nearby devices** if prompted. Scan, select **SmartBell-01**, tap **Connect**, and accept Android's pairing prompt using the known current PIN. Check the Serial Monitor for authenticated encryption, negotiated MTU and notifications enabled.
2. On a fresh board, Android uses the factory PIN and the app shows **Set New Pairing PIN**. Confirm the app returns to that screen after a bonded reconnect and ESP32 reset. The dashboard is gated until M10. Use an authorized bench spare with a previously configured compatible nondefault PIN for the remaining dashboard steps. If none is available, carry those steps forward to M10/M11 and run the host tests below.
3. On the unrestricted spare, wait for the **Smart Bell** dashboard. Wait for the app's initial clock sync and device plan retrieval. Tap **Get RTC Time** and compare **RTC Date** and **RTC Time** with UART `{"cmd":"GET_TIME"}`. Verify **Sync RTC Time** and **Test Bell** using the detached bench load. The test ring should end after three seconds.
4. Locate **Schedule Profiles**, **Bell Schedules** and **Holidays & Vacations**. Tap **Refresh device plan** and verify lists and counts. On UART you can compare with `{"cmd":"GET_PROFILES"}`, `{"cmd":"GET_SCHEDULES"}` and `{"cmd":"GET_HOLIDAYS"}`. Both the Default-only profile list and an empty active-profile schedule list use multipart TX at MTU 247.
5. In **Bell Schedules**, tap **Add Schedule**. Choose **Specific Dates**, add at least three dates with **Add date**, select the desired profile, choose a time, and set the duration to three seconds. Use future dates for the storage test. Tap **Save Schedule**. Verify one new record with all chosen dates, then refresh and confirm it persists after an ESP32 reset. The app uses multipart RX for this operation even at MTU 247.
6. Under **Holidays & Vacations**, tap **Add Holiday**, choose **Holiday**, enter a name, and select several dates using **Add Holiday Date**. Tap **Save to Smart Bell** and refresh. Verify all dates and one saved record. At MTU 247 the app may send the holiday write directly if it fits. The returned list exercises multipart as it grows. A test vacation can also verify inclusive boundary suppression.
7. Add several more bench records with distinct names and dates. Refresh the device plan ten times. Compare list counts and fields each time. Record the heap and stack readings at the start and after the completed transfers. The lifetime minimum can decrease as a larger request exercises a new path. Current free heap after the same workload is the useful comparison for repeated transfers.
8. While a large refresh is loading, tap **Disconnect** or turn off phone Bluetooth. Confirm the ESP32 logs disconnection and restarted advertising. Reconnect from SmartBell and repeat the refresh. Verify list counts and data match. Repeat while sending a new schedule on the bench and check the list before retrying the save. The app can send `@CANCEL` on reconnect. A firmware cancellation log with no BLE reply is expected.
9. With the bench scheduler enabled, choose an eligible RTC minute a few minutes ahead. Add an enabled three-second ring to the active profile for the current RTC date. Keep that date free of enabled holidays or vacations. Run repeated device-plan refreshes across the scheduled minute. Check the LED/relay activates once and turns off after three seconds. Schedule a second controlled event, disconnect the app and verify the event runs offline. Delete the bench test entries after verifying persistence and timing.

## Serial Monitor examples

Timestamps, counts and resource readings are examples. A short app request can produce only the normal M8 notification log. Per-chunk diagnostics are at debug level. Normal info logging records transfer boundaries and warnings.

```text
[SMARTBELL] Milestone M9
I (...) SMARTBELL: Free heap after BLE setup: <bytes> bytes
I (...) BLE: Advertising started
I (...) SECURITY: Authenticated encrypted BLE link established
I (...) BLE: MTU negotiated: 247
I (...) BLE: Notifications enabled
I (...) BLE_RX: Multipart transfer started
I (...) BLE_RX: Multipart request complete: 180 bytes
I (...) BLE_TX: Multipart transfer started: 1250 bytes
I (...) BLE_TX: Transfer completed; heap <bytes> bytes, minimum <bytes> bytes, worker stack minimum <bytes> bytes
```

The RX example can be from a schedule save and the TX example from its list refresh. Interrupted transfers may show `BLE: Transfer cleared after session ended`. Idle or oversized tests can show `BLE_RX: Transfer timeout`, `BLE_RX: Maximum payload exceeded` or `BLE_TX: Transfer timeout`.

## Host tests and regressions

After activation and build, run `bash tests/run_command_tests.sh` from `firmware/`. The host tests exercise 20-byte and 100-byte TX frames, UTF-8 split across boundaries, up to 3500 RX and 12000 TX bytes, overflow, repeated controls, both idle limits, interruption and reset. Shared command tests cover authorization, factory-PIN restrictions, incomplete JSON, persistent multipart schedule edits, UART, and schedule, profile and holiday behavior. The bench-scheduler test covers output eligibility independently of BLE. Android pairing, real notifications, timing under radio activity and on-device heap measurements are hardware checks.

| Milestone | Bench regression |
| --- | --- |
| M0–M2 | Check the M9 startup and ESP-IDF logs, inactive output after boot, UART manual ring duration, and RTC ticking across reset. |
| M3 | Send UART `GET_TIME` and a malformed JSON line during BLE activity. Verify normal UART replies. UART still rejects BLE-only commands. |
| M4–M6 | Check schedule reloading, disabled schedules, profile switching and that only the active profile rings. |
| M7 | Verify an enabled holiday and an inclusive vacation boundary suppress scheduled ringing while the app is connected. Check manual ringing remains available. |
| M8 | Check fresh Android pairing, failed pairing, MTU negotiation, security status and a bonded reconnect after reset. Verify a factory-PIN board still shows **Set New Pairing PIN**. |

## Build and memory baseline

ESP-IDF v5.5.4, classic ESP32, builds with no compiler warnings. The bench image is 635,424 bytes in the existing 1,048,576-byte app partition. A fresh configuration builds a 630,016-byte image with the scheduler off. The bench build links 89,612 bytes of DRAM and 102,075 bytes of IRAM. The 15,648-byte static transfer object includes both JSON buffers, the frame scratch buffer and state. The BLE worker stack remains 5120 bytes. Final runtime headroom depends on the loaded configuration and Bluetooth link activity.

M10 covers changing the PIN, staged reboot, bond revocation and GPIO4 recovery. Carry authenticated dashboard tests forward to M10/M11 if a previously configured unrestricted spare is unavailable. Use the installed app for acceptance and the host tests for deliberate framing errors and exact boundary conditions.
