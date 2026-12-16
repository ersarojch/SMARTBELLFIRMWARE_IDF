# SmartBell M10 PIN management and recovery test

M9 explicitly returned `{"status":"error","cmd":"CHANGE_PIN","message":"PIN changes are unavailable until M10"}`. The notification could be sent successfully while the PIN request itself was rejected. M9 never wrote a pending PIN or scheduled a restart for that command, so SmartBell stayed on **Set New Pairing PIN**. M10 implements that transaction. Hardware acceptance is pending.

The procedure uses the Android SmartBell app already installed on your phone. The matching local app source at `fd20eb1` was reviewed in `ble_controller.dart`, `ble_command_request.dart`, `pairing_pin.dart`, `ble_security_screen.dart` and `ble_connection_screen.dart`. Android collects the pairing passkey. The app reads `GET_SECURITY_STATUS`, follows its Boolean `pin_change_required`, and matches replies by `cmd`. It waits about three seconds for a notification before trying a protected TX read, and shows an eight-second restart waiting period after a successful PIN change. [SmartBell app repository](https://github.com/ersarojch/SMARTBELLAPP).

## Build, flash and monitor

Use a bench ESP32 with the external bell load disconnected. For a board with existing device data, verify the partition geometry and take a backup before the first flash. To test automatic rings, use the existing bench-scheduler configuration or enable **SmartBell → Enable SmartBell automatic scheduler for bench testing**. Fresh defaults leave that scheduler disabled. [NVS backup and restore](NVS_STORAGE_FORMAT.md#back-up-the-original-device-before-flashing).

```sh
export IDF_TOOLS_PATH=/media/saroj/soft/espressif
source /media/saroj/soft/espressif/esp-idf-v5.5.4/export.sh
cd /media/saroj/soft/esp/Starting/electronic_bell/firmware
idf.py --no-hints build size
PORT=/dev/ttyUSB0
idf.py -p "$PORT" flash
python -m serial.tools.miniterm --echo --eol LF "$PORT" 115200
```

Set `PORT` to the board's actual serial port and close any other terminal that is using it before flashing. Use `idf.py -p "$PORT" monitor` if you only need the logs. Check for `[SMARTBELL] Milestone M10` after flashing. On older hardware wired for GPIO4, configure the recovery pin before building as described below.

For the full diagnostic log examples on this page, disable **SmartBell → Show only app commands and recovery button events on serial** in `idf.py menuconfig` before building. With that option enabled, the serial monitor shows app command names and debounced PIN recovery button presses and releases. Early boot messages may appear on reset. Commands entered over UART still receive their normal JSON replies.

## Change the PIN in SmartBell

1. Turn on Android Bluetooth and open **Smart Bell Controller**. Select **SmartBell-01** and tap **Connect**. Accept the Android pairing prompt if it appears. Enter the factory PIN `123456` on a fresh device, or the known current PIN on a previously configured board. An existing valid bond can reconnect without a pairing prompt.
2. On a fresh board, confirm SmartBell shows **Set New Pairing PIN**. On an unrestricted board, open **Settings → BLE Security**. Enter **Current PIN**, a different six-digit **New PIN**, and **Confirm New PIN**. Choose a value other than `123456` and keep it available privately for the next pairing. A six-digit value beginning with zero exercises leading-zero support.
3. Tap **Change PIN**. Expect **Pairing PIN saved** and the restart notice. The ESP32 should reboot about six seconds after queuing the acknowledgment. Wait for `New PIN committed`, `PIN change required: false`, and `Advertising started` in the serial monitor.
4. If Android retains the old pairing, open Android **Settings → Bluetooth**, select that bench **SmartBell-01**, and tap **Forget** or **Unpair**. In SmartBell, reconnect and enter the **new** PIN in the Android prompt. Expect the **Smart Bell** dashboard and a fresh authenticated-link log. Use **Refresh Scan** if the app is still showing the previous connection.
5. Reset the ESP32 normally once more and reconnect. The new PIN and unrestricted status should persist. The phone may reuse its new bond. Try **Get RTC Time** and **Refresh device plan**. Verify the clock, lists and counts from before the change.

For a negative check on the bench, enter a valid-looking but incorrect **Current PIN** in the app's PIN form and submit. The app shows its generic rejection. Serial should report `PIN change rejected: Current PIN incorrect` with no subsequent staged or restart log. Reconnect with the existing correct PIN. The form itself blocks a mistyped length, mismatched confirmation, equal current and new values, or the factory PIN as the new value.

### Wire replies and expected logs

With the default wiring, successful factory onboarding starts with `{"status":"success","cmd":"GET_SECURITY_STATUS","pin_change_required":true,"reset_gpio":25}`. After the PIN transition the same request returns `pin_change_required:false`. A GPIO4 build reports `reset_gpio:4`.

```json
{"status":"success","cmd":"CHANGE_PIN","message":"PIN staged; rebooting"}
```

At MTU 247 this acknowledgment also remains readable on TX during the restart delay. At a smaller MTU the 73-byte acknowledgment can use the existing multipart `@START`/`@NEXT` sequence. The current authenticated peer can drain it during the countdown. A command rejected with `@ERROR:RESTARTING` leaves the cached acknowledgment available.

```text
I (...) SECURITY: Authenticated encrypted BLE link established
I (...) BLE: MTU negotiated: 247
I (...) SECURITY: PIN change request received
I (...) SECURITY: Current PIN validated
I (...) SECURITY: New PIN staged successfully
I (...) SECURITY: PIN change acknowledgment queued
I (...) SECURITY: Restart scheduled in 6000 ms
I (...) SECURITY: Restarting to apply staged PIN and revoke bonds
[SMARTBELL] Milestone M10
I (...) SECURITY: Pending PIN change detected
I (...) SECURITY: Previous bonds cleared
I (...) SECURITY: New PIN committed
I (...) SECURITY: PIN change required: false
I (...) BLE: Advertising started
```

If the connection drops after the PIN is persisted but before the app receives the acknowledgment, the ESP32 can still reboot and apply the new PIN. Check the serial log through the subsequent boot before retrying. If revocation or a required commit fails, record the error and the next boot's pending state. Advertising stays off until the transaction can be completed. [NVS transition and rollback details](NVS_STORAGE_FORMAT.md#native-m10-pin-transitions).

## Physical PIN recovery

1. With the board powered off, connect the normally open push button between the configured recovery GPIO and GND. A fresh build uses **GPIO25**. In `idf.py menuconfig`, open **SmartBell → Pin assignments** and set **PIN recovery button GPIO** to **4** for a board wired to the executable Arduino reference. Set **SmartBell → PIN recovery button hold time (ms)**. The default is `10000` and the range is `1000`–`60000`. Build and flash the selected configuration. [Wiring reference](HARDWARE_CONFIGURATION.md#native-m10-pin-recovery-button).
2. Boot with the button released. Press for about half a second and release. Check for `PIN recovery button pressed` and `PIN recovery button released`. The short press leaves the PIN unchanged.
3. Hold continuously for the configured time plus 50 ms of debounce. With full diagnostics, look for `Physical hold accepted; default PIN recovery staged` and `Restart scheduled in 400 ms`. Release the button. Check the bond-removal and commit messages and then `PIN change required: true`. A hold maintained through reset needs a stable release before the monitor can arm again.
4. Forget the old Android pairing for the bench board if necessary. Reconnect in SmartBell with the recovered factory PIN `123456`. Expect **Set New Pairing PIN**. Change it again to reopen the dashboard. Verify the prior schedules, active profile, holidays and vacations are still present and DS3231 time continued advancing.

## M0–M9 checks and interrupted reboot test

- Capture `GET_TIME`, `GET_PROFILES`, `GET_SCHEDULES` with `all:true`, and `GET_HOLIDAYS` through UART before testing. Compare these after PIN change and physical recovery. The RTC should advance normally.
- On a dedicated spare, start another PIN change and reset or power-cycle after the serial monitor shows the PIN staged. Verify boot finds the pending record, clears old bonds and commits the staged PIN before advertising. If the reset happens before the acknowledgment, the installed app can show a confirmation error even though boot completes the change.
- Verify UART commands and the connected app's **Test Bell** function still work. Verify the relay turns off at the configured duration. Exercise an automatic bench schedule, switch profiles, and confirm an enabled holiday or vacation blocks only the scheduled ring.
- In SmartBell, retrieve and edit a multi-date schedule, refresh larger lists and disconnect during a transfer. Reconnect and repeat the refresh. This exercises the unchanged multipart framing and `@CANCEL`. [M9 SmartBell multipart procedure](M9_BLE_MULTIPART_TEST.md).
- After building, run `bash tests/run_command_tests.sh` from `firmware/`. Host tests cover authenticated command routing, exact success and error replies, leading zeros, both button boundaries, the pre-restart reply interval, bond-removal failure at the security interface, and NVS failure before each final boot commit. GAP callbacks, actual bond revocation, Android re-pairing, and physical button operation still need a bench run.

The ESP-IDF v5.5.4 classic ESP32 default GPIO25 bench image is 639,744 bytes in the 1,048,576-byte application partition. The GPIO4 compatibility image also builds. The PIN recovery task uses a 3584-byte stack. Verify runtime Bluetooth and relay behavior on the bench.
