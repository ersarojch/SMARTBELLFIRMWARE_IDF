# M14 identity verification

Software verification used ESP-IDF **v5.5.4**, the existing **classic ESP32** target, and the working M13 configuration as the baseline. All alternate build profiles used their own temporary `sdkconfig`. The active configuration uses automatic naming. The M13 factory PIN setting, hardware settings and scheduler configuration were preserved. [Identity and packet reference](M14_DEVICE_IDENTIFICATION.md).

## Build verification

| Image | Naming | Binary size | Result |
| --- | --- | ---: | --- |
| M13 working baseline | Fixed `SmartBell-01` | 640,432 B | PASS |
| M14 Development | Automatic | 642,560 B | PASS |
| M14 Development | Legacy | 642,560 B | PASS |
| M14 Production | Automatic | 627,104 B | PASS |
| M14 Production | Legacy | 627,120 B | PASS |
| M14 clean copy using shipped defaults | Automatic | 642,480 B | PASS |

All six builds completed without compiler warnings. The working image grew by 2,128 bytes and leaves 406,016 bytes in the existing 1,048,576-byte factory partition. The generated partition table is byte-identical across all builds. The clean copy built using only firmware files and selected automatic naming. Security and storage sources, the Arduino reference, and the Flutter snapshot were checked against their pre-M14 contents.

From the project root, use the installed toolchain and build the working configuration.

```sh
export IDF_TOOLS_PATH=/media/saroj/soft/espressif
source /media/saroj/soft/espressif/esp-idf-v5.5.4/export.sh
cd firmware
idf.py menuconfig
idf.py --no-hints build size
```

Open **SmartBell Configuration → Device Identification**. The default automatic name is `SmartBell-XXXXXX`, where the suffix comes from the board's MAC. For a separate legacy regression build, copy the working settings and clear **Enable automatic BLE device naming** in the isolated menu. The **Legacy BLE advertising name** field defaults to `SmartBell-01`. Use **Development Configuration → Firmware build mode** in that same temporary build to select Production if needed.

```sh
smartbell_legacy_dir="$(mktemp -d)"
cp sdkconfig "$smartbell_legacy_dir/sdkconfig"
idf.py -B "$smartbell_legacy_dir/build" -D "SDKCONFIG=$smartbell_legacy_dir/sdkconfig" menuconfig
idf.py -B "$smartbell_legacy_dir/build" -D "SDKCONFIG=$smartbell_legacy_dir/sdkconfig" build size
```

These commands generate application images. To test on hardware, manually flash your selected image to the spare using its actual port. For a working Development build in `firmware/`, the manual command is `idf.py -p /dev/ttyUSB0 flash monitor`. For an isolated build, retain that image's build-directory and SDK configuration arguments. [ESP-IDF v5.5.4 command reference](https://docs.espressif.com/projects/esp-idf/en/v5.5.4/esp32/api-guides/tools/idf-py.html).

## Automated verification

The full working-configuration suite recorded **155 PASS, 3 FAIL, 1 SKIPPED**. The same three M12 tests reproduced the two missing-storage cases and the injected relay-off fault. LeakSanitizer was unavailable under ptrace. AddressSanitizer and UndefinedBehaviorSanitizer ran. The scheduler still produced all 42 expected rings over 32 virtual days with zero duplicates, missing or unexpected rings. There were no new failures in M14. [Per-case results](../tests/results/m14-host.md), [M12 findings](M12_RELIABILITY_REPORT.md#findings-and-proposed-corrections).

| M14 check | Result |
| --- | --- |
| Identity and formatting | All 10 cases passed with actual production code. They include the full ID, uppercase and leading zeros, both label modes, repeated init, reboot, rejected MACs and factory read error, bounded lengths and invalid characters. |
| NVS and PIN recovery | A simulated NVS initialization failure did not block identity creation. Applying a staged PIN recovery through the existing security component preserved both labels across a simulated reboot. |
| Advertising and reconnect | The mocked GATT session checks verified exact raw bytes, the existing service UUID and public address mode, rejection of oversized names, submission and callback failures, waiting for both packet completions, and reusing the packets after disconnect. |
| Legacy and Production checks | Development legacy identity, Production legacy BLE session and Production auto security-runtime suites passed. Both naming choices and their defaults were verified in menuconfig. |
| App source contract | The four current GitHub app files match the earlier reviewed blob versions. The unchanged UUID, ID-keyed discovery and recent-store comparisons passed. JSON command names and BLE multipart controls also matched. |

### 10,000 simulated devices

The sample used seed **1396854083** and 10,000 distinct synthetic unicast MACs. It ran the production formatter and packet builder with each MAC, compared the outputs with expected byte strings, and counted duplicates in both lists.

| Metric | Result |
| --- | ---: |
| Generated full IDs | 10,000 |
| Duplicate full IDs | 0 |
| Short suffix repeats beyond the first occurrence | 4 |
| Formatting violations | 0 |
| Advertising payload violations | 0 |

The explicit collision case pairs `A4:CF:12:AB:12:34` and `20:D0:E0:AB:12:34`. Both produce `SmartBell-AB1234`, with distinct complete IDs. The sample tests formatting and packet capacity. Future factory MAC allocations determine actual suffix collision rates.

Repeat the host tests from the repository root. If supplied, `SMARTBELL_FLUTTER_SOURCE` points to the reviewed app source and enables the source comparison.

```sh
python3 tools/run_all_tests.py --suite identity
python3 tools/run_all_tests.py --suite ble_session
SMARTBELL_FLUTTER_SOURCE=/tmp/smartbell-m11-app python3 tools/run_all_tests.py --sanitizers required --output tests/results/m14-host.json
python3 tools/generate_test_report.py tests/results/m14-host.json --output tests/results/m14-host.md
```

## Installed-app hardware acceptance

These steps remain pending. Use the existing SmartBell app, a spare classic ESP32 and a DS3231. Disconnect the external bell load and observe the LED or isolated relay indicator. Keep the current board wiring and PIN settings when building the spare. [M13 bench setup](M13_MENUCONFIG_GUIDE.md#remaining-physical-acceptance).

1. **Check the generated labels.** Boot the automatic Development image. The startup summary should contain one `[IDENTITY]` line with the full ID and BLE name. Check that the suffix is the last six digits of the ID. Clear the app-command-only serial option on a diagnostic build to see `Advertising configuration complete` and `Advertising started`. Production omits the identifier summary.
2. **Scan and discover.** Open the installed SmartBell app and use **Refresh Scan**. Confirm a connectable `SmartBell-XXXXXX` entry and compare it with the startup summary. A previous name may be cached in Android or stored in Recent Devices. Disconnect and refresh the scan, then close and reopen the app or toggle Bluetooth if the display is still stale. Keep existing bonds for this name-only upgrade.
3. **Connect and check security status.** Select the device and complete the normal Android pairing prompt if shown. Use the saved PIN for an existing device, or the configured factory PIN on a fresh device. Confirm `GET_SECURITY_STATUS` appears on the Development command trace. The app should open the dashboard after authentication and any required first-use PIN change. [Existing app pairing flow](M11_FLUTTER_INTEGRATION_TEST.md#redmi-note-10-pro-hardware-acceptance).
4. **Check the existing dashboard.** Use **Get RTC Time** or **Sync RTC Time** and compare with the phone's local time. Tap **Test Bell** and confirm the indicator returns idle after three seconds. Refresh the plans, confirm the saved schedules and active profile, and check a holiday/vacation record. Disconnect the phone before an eligible bench event to check offline ringing.
5. **Check reconnect and Recent Devices.** Disconnect and reconnect from the scan list, then try the app's Recent Devices entry. Verify it points to the same Bluetooth device and that the saved name updates after a successful connection with the new scan label. One board should occupy one recent-device ID.
6. **Power-cycle the board.** Scan again and compare the suffix and Development ID with the first boot. Reconnect using the existing bond or saved PIN. Verify plans still load. On a spare where PIN recovery is part of the test, perform the configured physical hold and confirm the labels stay unchanged while the existing recovery and re-pairing workflow runs. [PIN recovery procedure](M10_PIN_MANAGEMENT_TEST.md).
7. **Check a second ESP32 if available.** Flash the same test image to the second spare. Verify distinct full IDs and separate scan and recent entries. If the suffixes match, use the Bluetooth device IDs and Development logs to tell the boards apart. For a legacy regression, flash the isolated legacy build on a spare and verify `SmartBell-01` discovery and the same app workflow.
8. **Check Production.** Verify automatic naming, bonded reconnection, app commands and offline ringing on the Production image. Confirm the app can refresh a list across BLE notifications and that the serial output omits the full ID during a normal boot.

Record the observed app label and outcomes for each check. Hardware discovery, bond retention, Android cache refresh and physical ringing are separate from the host results. No hardware was flashed or altered by the M14 software verification.

### Retest after the M15 rollback

Both ESP-IDF v5.5.4 builds passed without warnings. The Development image is 642,944 bytes and the Production image is 627,488 bytes in the existing 1,048,576-byte factory partition. Each host run reported 159 passed, three known failures and one LeakSanitizer skip. The tests covered factory advertising after an hour of simulated idle time, authenticated reconnect at bond capacity, protected GATT and the existing Flutter protocol. [Known M12 failures](M12_RELIABILITY_REPORT.md#findings-and-proposed-corrections).

1. Confirm the recovery button wiring. The saved build uses GPIO25, active low, with a 10-second hold. Select GPIO4 in **SmartBell Configuration → Hardware Configuration** if the board is wired there. On a diagnostic build, clear **Show only app commands and recovery button events after startup** under **Development Configuration** to capture the BLE logs.
2. On a test board already running the SmartBell ESP-IDF partition layout, close the serial terminal and run the following from `firmware/` with ESP-IDF activated. The `app-flash` target writes the application image. If using an original unit, verify its layout and back up NVS first. [NVS backup](NVS_STORAGE_FORMAT.md#back-up-the-original-device-before-flashing).

   ```sh
   idf.py build
   idf.py -p /dev/ttyUSB0 app-flash monitor
   ```

3. Leave the board idle for more than two minutes, then use **Refresh Scan** once in Smart Bell. If Android reports a scan throttle, wait until the retry time in its message. The diagnostic firmware should log `GATT service ready` and `Advertising started`, followed by `Authenticated encrypted BLE link established` after connection. On an already configured unit, check that the saved PIN or existing bond works and the dashboard loads. Power-cycle and repeat.
4. On a spare, test first-time pairing and the PIN-change restart. After the app confirms the change, reconnect using the new PIN if Android prompts. If Android still uses its old pairing record, the existing app instructions cover forgetting that entry and reconnecting. On a spare with a recovery button, verify a short press leaves the PIN unchanged and a continuous hold of about 11 seconds requests recovery. Reconnect and confirm that the app requires a new PIN and the saved timetable is present. [M10 recovery steps](M10_PIN_MANAGEMENT_TEST.md#physical-pin-recovery).

The app's “could not be verified” message means RX or TX characteristic discovery or property verification failed before `GET_SECURITY_STATUS`. If it recurs, capture the GATT-ready, connection, authentication and disconnect logs from that single attempt. [App verification code](https://github.com/ersarojch/SMARTBELLAPP/blob/main/lib/ble/ble_controller.dart).
