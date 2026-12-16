# SmartBell M8 BLE security test

Use the SmartBell Android app already installed on your phone. On a fresh M8 board, **Set New Pairing PIN** is the expected result of successful pairing and the app's security check. That screen keeps the dashboard locked until the PIN change workflow is available in M10. The instructions below were checked against the local SmartBell app checkout at `fd20eb1`, whose Git remote is [SMARTBELLAPP](https://github.com/ersarojch/SMARTBELLAPP). Testing the installed APK on hardware is pending.

M8 builds for the classic ESP32 with ESP-IDF v5.5.4. The bench-scheduler build compiled without warnings. Its binary is 632,736 bytes in the existing 1,048,576-byte factory partition. A fresh-default build with the scheduler disabled compiled to 627,280 bytes. The bench build links 78,548 bytes of DRAM and 102,075 bytes of IRAM. Runtime heap and stack headroom during pairing and BLE traffic are part of hardware acceptance.

## Architecture and wire contract

`bell_security` loads the PIN configuration through `bell_storage` before Bluetooth initializes. `bell_ble` creates a BLE-only Bluedroid GATT server with one link. GAP and GATT callbacks track the link and copy complete ATT writes into a four-entry queue. A single worker calls the shared `bell_commands` parser in task context. It checks the connection generation again before publishing the result. UART keeps its independent command path and the scheduler and bell timer keep their existing execution paths.

The V1.8 device name is `SmartBell-01` and the primary service is `28a5d000-7caa-4c1f-9227-7a4e09bd0001`. Advertising uses legacy connectable `ADV_IND`, the public device address, all three channels, any scanner/central, and a 20–40 ms interval. The advertising packet includes the complete service UUID and discovery flags. Active scan response includes the name and TX power. Advertising restarts at least 300 ms after disconnection. The local MTU is 247.

| Attribute | UUID | Properties and permissions |
| --- | --- | --- |
| Status | `28a5d000-7caa-4c1f-9227-7a4e09bd0002` | Public read of `SmartBell V1.8 Secure`. The native permission is read-only. |
| RX | `28a5d000-7caa-4c1f-9227-7a4e09bd0003` | Write with response. Requires an encrypted MITM-authenticated link with a 16-byte key. |
| TX | `28a5d000-7caa-4c1f-9227-7a4e09bd0004` | Read and notify. Requires an authorized encrypted MITM link. After authorization a fresh connection reads `{"status":"ready"}`. Once a command completes, TX returns the latest frame for that connection. |
| TX CCCD | `0x2902` | Encrypted MITM read/write with a 16-byte key. `00 00` disables notifications and `01 00` enables them. M8 applies the same link protection to subscription as it does to TX access. |

On connection the device requests authenticated encryption. Pairing uses display-only IO, a static six-digit passkey, Secure Connections, MITM, 16-byte keys and bonding with encryption and identity key distribution in both directions. The firmware authorizes a link only after the current peer's successful authenticated result. A stored bond may let that peer reconnect without typing the passkey again. The saved bond alone grants no access. The device resets subscription, queued commands and cached responses at disconnection. The ESP-IDF stack owns bond persistence. The application refuses new peers at capacity and makes no bond-removal calls. Certain authentication failures can cause the stack to invalidate an individual peer's keys. [ESP-IDF v5.5.4 GAP API](https://docs.espressif.com/projects/esp-idf/en/v5.5.4/esp32/api-reference/bluetooth/esp_gap_ble.html), [ESP-IDF v5.5.4 GATT server API](https://docs.espressif.com/projects/esp-idf/en/v5.5.4/esp32/api-reference/bluetooth/esp_gatts.html).

The original application keys are `bellsec/pairpin` and `bellsec/pending` (U32), and `bellsec/needchg` (U8). An empty security configuration starts with the restricted factory PIN. M8 also enforces restrictions when the factory PIN has a stored zero flag. A staged PIN change, inconsistent values or unreadable security configuration blocks BLE startup. Local serial and manual controls continue. [Storage and backup](NVS_STORAGE_FORMAT.md#native-m8-security-persistence).

## Build, flash and open the UART console

Use the bench ESP32 and disconnect the external bell load. For a device with existing Arduino data, first verify its NVS geometry and make a backup. For the automatic ringing regression, verify `CONFIG_SMARTBELL_SCHEDULER_BENCH=y` in `sdkconfig`. Fresh defaults leave the bench scheduler disabled. Use `idf.py menuconfig` to enable the existing bench option if needed. Verify that the old GPIO/RTC text test console is disabled for this build.

~~~sh
export IDF_TOOLS_PATH=/media/saroj/soft/espressif
source /media/saroj/soft/espressif/esp-idf-v5.5.4/export.sh
cd /media/saroj/soft/esp/Starting/electronic_bell/firmware
idf.py --no-hints build
PORT=/dev/ttyUSB0
idf.py -p "$PORT" flash
python -m serial.tools.miniterm --echo --eol LF "$PORT" 115200
~~~

Set `PORT` to the actual bench device. Close other tools using the serial port before flashing. Miniterm echoes what you type and submits each line with LF. Exit with `Ctrl+]`. Use `idf.py -p "$PORT" monitor` as an alternative. Confirm the M8 banner, inactive outputs, and logs for security setup, Bluedroid initialization, GATT readiness and advertising. Record the reported heap after setup and worker stack minimum after the first BLE command. The current bench build uses a 5120-byte static worker stack plus a four-entry RX queue and a 4609-byte response buffer. [Back up the original device](NVS_STORAGE_FORMAT.md#back-up-the-original-device-before-flashing), [ESP-IDF build and monitor commands](https://docs.espressif.com/projects/esp-idf/en/v5.5.4/esp32/api-guides/tools/idf-py.html).

## Test with the installed SmartBell app

1. Keep the serial monitor open at 115200 baud. Confirm that M8 reaches `BLE: Advertising started`. If another nearby board also advertises as **SmartBell-01**, power it down for this test so the app selects the bench board.
2. Turn on Android Bluetooth, open **Smart Bell Controller**, and allow **Nearby devices** if prompted. Under **Nearby BLE Devices**, look for **SmartBell-01** and tap **Connect**. Use **Refresh Scan** if needed. The app may reconnect automatically to a saved board.
3. Accept Android's Bluetooth pairing prompt and enter `123456` on a fresh board. For a device with a known existing PIN, enter that PIN. An already bonded phone may reconnect without a prompt. The app checks RX and TX properties, reads protected TX, requests MTU 247, subscribes to notifications, and sends `GET_SECURITY_STATUS`. The app handles these exchanges automatically.
4. On a fresh board, check that **Set New Pairing PIN** appears and the bell controls are unavailable. The matching firmware reply is shown below. The app consumes it internally. Leave the form open for this test. If you submit **Change PIN**, M8 rejects it and the ESP32 stays up with the same PIN. The app can show a generic PIN-change rejection because it deliberately hides the firmware error detail.

   ```json
   {"status":"success","cmd":"GET_SECURITY_STATUS","pin_change_required":true,"reset_gpio":4}
   ```

5. Tap **Disconnect**, wait for advertising to resume, and reconnect from the app. Then reset the ESP32 and repeat. Check that the serial monitor shows authenticated encryption again and the app returns to **Set New Pairing PIN**. No new Android PIN prompt is expected when bond reuse succeeds. Allow the security exchange to finish before intentionally disconnecting.
6. For a rejected pairing check, cancel the Android prompt on a spare with an unbonded phone. Check that the app never reaches **Set New Pairing PIN** or the dashboard, and that UART `{"cmd":"GET_TIME"}` still replies. The disconnect and renewed advertising should appear in the monitor. Depending on how Android cancels, the ESP32 may also log `SECURITY: Authentication failed`.
7. If you already have a dedicated spare with a verified compatible nondefault PIN and `pin_change_required:false`, connect using its existing PIN. The **Smart Bell** dashboard should open. The app automatically attempts an RTC sync and loads the device plan. An M8 sync or list error is expected. After those requests settle, tap **Get RTC Time** and compare **RTC Date** and **RTC Time** to UART `{"cmd":"GET_TIME"}`. If the RTC is invalid, the app should show **The ESP32 RTC is unavailable.** With an empty holiday list, the app can also receive a short `GET_HOLIDAYS` reply on this setup. Carry dashboard tests forward to M10 if you only have a factory-PIN board.

### Expected ESP32 serial logs

Key lines from a fresh board are shown below. Timestamps and the memory counts vary. MTU negotiation and notification messages can appear more than once, and the order of the MTU event and authentication can vary.

```text
[SMARTBELL] Milestone M8
I (...) SECURITY: Pairing configuration loaded; PIN change required: yes
I (...) BLE: BLE controller initialized
I (...) BLE: Bluedroid initialized
I (...) SMARTBELL: Free heap after BLE setup: <bytes> bytes
I (...) BLE: GATT service ready
I (...) BLE: Advertising started
I (...) BLE: Device connected; awaiting authentication
I (...) SECURITY: Authenticated encrypted BLE link established
I (...) BLE: MTU negotiated: 247
I (...) BLE: Notifications enabled
I (...) BLE: Worker minimum free stack so far: <bytes> bytes
I (...) BLE: Notification accepted by stack
```

An unrestricted stored PIN reports `PIN change required: no` at boot. The firmware logs local notification acceptance. The app screen confirms that it interpreted the security response, which it can also read from TX if the notification times out. The serial log omits BLE JSON payloads and PIN values. On disconnect, expect `BLE: Device disconnected` followed by `BLE: Advertising started`. On an unrestricted dashboard, an oversized list produces `BLE: Response exceeds supported payload` and the app may show `SmartBell BLE error: TOO_LARGE.`

### What the app can verify by milestone

| App feature | What to expect |
| --- | --- |
| Scan, connect, native Android pairing and bonded reconnect | Test in M8. Verify **SmartBell-01** discovery, an authenticated log entry and the same outcome after reset. |
| Notifications, MTU and security status | Test in M8. The app requests MTU 247. Reaching **Set New Pairing PIN** on a fresh board verifies receipt of the restricted security status. |
| **Get RTC Time** | Test in M8 with a previously configured, unrestricted spare. The firmware allows `GET_TIME` with the factory PIN, but the app hides that button behind its required PIN setup screen. |
| **Sync RTC Time**, automatic sync and **Test Bell** | These are BLE state changes. M8 rejects them. Full BLE operation is deferred until after M8. Use the existing UART commands and automated scheduler checks for regression testing. |
| Schedules, profiles, holidays and vacations | M8 can deliver short reads on an unrestricted spare. Even an empty active-profile schedule response and the single Default profile response exceed the M8 TX cap. Complete lists and multipart writes need M9. M8 defers all BLE edits. Factory-PIN devices also need M10 onboarding to reach these controls. |
| **Change PIN**, reboot with the new PIN and physical recovery | M10. The M8 rejection leaves the previous PIN in effect. The app's **Forgot Pairing PIN?** instructions describe the V1.8 recovery flow, which M8 does not implement. |

### If the app cannot complete a test

- If a **fresh board** reaches **Set New Pairing PIN**, record the pairing and security-status checks as passed for that test. Record the MTU and notification acceptance shown in the serial monitor. The dashboard lock is the expected outcome.
- If Android reports an authentication problem, check the serial monitor for successful link authentication before looking for an application error. Test reuse of a migrated bond before forgetting the device. For a fresh pairing retry on the bench, use Android's Bluetooth settings to forget only that bench board if Android is holding a stale bond, then reconnect with its known current PIN.
- If the app shows a security-check or authentication error **after** the ESP32 logs an authenticated link, capture the log through disconnection with the actual MTU and notification lines. The `GET_SECURITY_STATUS` request is 29 bytes and its response is 90 or 91 bytes. A negotiated ATT MTU below 94 can prevent the full handshake. At ATT MTU 23 the app falls back to multipart, which Arduino V1.8 supports and M8 defers.
- If a retry follows an interrupted app command, the app can send `@CANCEL` while verifying the next connection. Arduino clears its transfers silently. M8 replies `@ERROR:UNSUPPORTED`, which can surface during the retry. Let the ESP32 advertise again, close and reopen the app, and repeat the clean connection without interrupting the security exchange.
- If the same app and phone work with Arduino but fail at the same step on M8, compare the ESP32 logs before changing any settings. Both firmwares advertise the same service and properties and protect RX and TX. M8 also protects the TX subscription descriptor and resets TX and subscription state on disconnect. Arduino sends large replies using `@START` and processes `@BEGIN` writes. M8 returns explicit transfer errors at those boundaries. [Arduino BLE source](../reference_arduino/BellBLE.cpp), [M8 BLE source](../firmware/components/bell_ble/bell_ble.c), [Command protocol](COMMAND_PROTOCOL.md#native-esp-idf-m8-short-ble-commands).

## M0–M7 regression on hardware

| Milestone | Check |
| --- | --- |
| M0 | Confirm the boot logs and installed v5.5.4 version after reset. Confirm UART is responsive before a phone connects. |
| M1 | Send UART `{"cmd":"TEST_BELL","duration":3000}` with a phone connected and again while advertising after disconnect. Confirm the LED and relay turn off after three seconds. Verify `{"cmd":"STOP_BELL"}` during another manual ring. |
| M2 | Send UART `{"cmd":"GET_TIME"}` twice. Check that the battery-backed clock advances and compare it with **Get RTC Time** if an unrestricted spare is available. |
| M3 | Send UART `{"cmd":"GET_SECURITY_STATUS"}` and `{"cmd":"CHANGE_PIN"}`. Each must return its normal `Unknown command` response. Check ordinary JSON, partial input and bad JSON as in [M3](M3_JSON_COMMAND_TEST.md). |
| M4 | Check `{"cmd":"GET_SCHEDULES","all":true}` before and after reboot. On bench data, add an unused schedule ID, verify persistence, then delete it. |
| M5 | On a bench-enabled build, schedule a controlled ring and exercise it while advertising and while a phone is pairing or exchanging requests. Check duration and stop timing. Use the [M5 schedule test](M5_AUTOMATIC_SCHEDULER_TEST.md). |
| M6 | Compare `{"cmd":"GET_PROFILES"}` and `{"cmd":"GET_SCHEDULES","profile_id":1}` with pre-flash UART results. Confirm inactive profiles stay ineligible during BLE traffic. [M6 profiles](M6_PROFILE_MANAGEMENT_TEST.md). |
| M7 | Send `{"cmd":"GET_HOLIDAYS"}` through UART. Check one matching holiday and one inclusive vacation boundary block automatic output while connected. A UART manual ring must still work. [M7 holidays and vacations](M7_HOLIDAY_VACATION_TEST.md). |

## M8 limits and next milestones

- RX accepts a complete short write of up to `min(MTU - 3, 244)` bytes. TX delivers one frame of up to `min(MTU - 3, 100)` bytes and reports larger replies with `@ERROR:TOO_LARGE`. State-changing BLE commands and multipart controls receive `@ERROR:UNSUPPORTED` when the default-PIN gate does not apply. A write acknowledgment reports ATT acceptance. A notification has no peer receipt acknowledgment. On notification trouble, read TX before submitting another command. A notification completion timeout disables further notifications until reconnect.
- The original Flutter UUIDs and short response formats are preserved. Full Flutter operation and reuse of an existing Arduino bond need physical validation. Older bonds that cannot provide the required authenticated link cannot authorize commands. Some peer addresses may need separate validation when the bond table is full.
- M9 covers `@BEGIN`/`@END` and `@START`/`@NEXT`/`@DATA`/`@DONE`, including transfer timeouts. M10 covers `CHANGE_PIN`, staged reboot, bond revocation and GPIO4 recovery. The GPIO number returned by `GET_SECURITY_STATUS` is reference metadata in M8.
