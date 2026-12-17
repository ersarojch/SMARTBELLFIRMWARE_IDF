# M24 build and hardware acceptance

Hardware acceptance is pending. Use a bench ESP32 with its original device configuration. Isolate the physical bell load for the first tests and observe the indicator LED or relay signal. Check for existing eligible schedules before running automatic tests.

## Development build and flash

From the repository root, activate the installed ESP-IDF SDK and make a separate copy of your saved board configuration.

```sh
export IDF_TOOLS_PATH=/media/saroj/soft/espressif
source /media/saroj/soft/espressif/esp-idf-v5.5.4/export.sh
cd firmware
dev_dir="$PWD/build-m24-bench"
mkdir -p "$dev_dir"
test -f "$dev_dir/sdkconfig" || cp sdkconfig "$dev_dir/sdkconfig"
idf.py -B "$dev_dir" -D "SDKCONFIG=$dev_dir/sdkconfig" menuconfig
```

In **SmartBell Configuration → Development Configuration**, select **Development**, turn on **Enable UART JSON commands** and **Enable automatic scheduler on the development bench**, and leave **Enable SmartBell UART bench commands** off. In **Profile Scheduling**, turn on **Enable automatic profile scheduling**. Turn off **Show only app commands and recovery button events after startup** to see diagnostic logs. If you want the image to report `M24` at boot, set **Product Information → Firmware version** in this saved configuration.

```sh
idf.py -B "$dev_dir" -D "SDKCONFIG=$dev_dir/sdkconfig" build size
idf.py -B "$dev_dir" -D "SDKCONFIG=$dev_dir/sdkconfig" -p /dev/ttyUSB0 app-flash monitor
```

`app-flash` writes only the application on an already compatible device. The existing NVS partition is at `0x9000` with length `0x5000`. If you need a pre-test backup, close any serial monitor and manually read that range first. The backup can contain credentials and bonds, so keep it private.

```sh
umask 077
python -m esptool --chip esp32 --port /dev/ttyUSB0 read_flash 0x9000 0x5000 smartbell-nvs-before-m24.bin
```

Leave `idf.py monitor` with Ctrl+]. For locally echoed JSON input use miniterm from the same SDK environment, or run the Python tool from the repository root. Open one client on the port at a time.

```sh
python -m serial.tools.miniterm --echo --eol LF /dev/ttyUSB0 115200
```

For a Production build from the versioned defaults, use the separate preset from `firmware/`. Menuconfig can carry over custom hardware selections and the firmware version when required. Production provides management through authenticated BLE and keeps the Development UART receiver excluded.

```sh
prod_dir="$PWD/build-m24-production"
mkdir -p "$prod_dir"
idf.py -B "$prod_dir" -D "SDKCONFIG=$prod_dir/sdkconfig" \
    -D "SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.defaults.production" build size
```

## Python tool

The tool uses pyserial. In the activated SDK environment it is available as `python`. For a separate Python environment, install it there with `python3 -m pip install pyserial` if required. From the repository root, run the following commands individually.

```sh
python3 tools/m24_profile_scheduler_test.py --port /dev/ttyUSB0 --status
python3 tools/m24_profile_scheduler_test.py --port /dev/ttyUSB0 --interactive
python3 tools/m24_profile_scheduler_test.py --port /dev/ttyUSB0 --test-switch --profile-id 2
```

Use an enabled profile ID different from the saved default. The test starts with the default effective, checks for conflicting periods, creates a temporary period starting about 60 seconds ahead and lasting 120 seconds, verifies both switches, and removes its own acknowledged period. It uses the device RTC without setting it. `--baud` defaults to 115200 and `--timeout` to five seconds. If the tool lists bell schedules that could operate the relay, verify the bench is ready for physical output and explicitly rerun with `--allow-relay`. Avoid changing device settings or reconnecting the app during the test. Some USB serial drivers briefly toggle DTR or RTS when opening a port, so a board can restart at open. [pyserial port behavior](https://pyserial.readthedocs.io/en/latest/pyserial_api.html#serial.Serial.open).

`--status` and `--test-switch` retry the initial read-only `GET_PROFILES` query once after a timeout. If both attempts time out, close IDF Monitor or miniterm and confirm that the port belongs to the M24 Development build with UART JSON enabled. Run `fuser -v /dev/ttyUSB0` to check whether another process holds the port. Once `--status` responds, use its `default_profile_id` and profile list to choose a different enabled profile.

## Manual profile switching

1. In the terminal, send these queries. Find an existing enabled alternate profile and check the RTC and stored periods.

   ```json
   {"cmd":"GET_TIME"}
   {"cmd":"GET_PROFILES"}
   {"cmd":"GET_PROFILE_SCHEDULER_STATUS"}
   {"cmd":"GET_PROFILE_SCHEDULES"}
   ```

2. Adapt both endpoints to the actual RTC date and a start time at least one minute ahead. Use a non-overlapping interval and substitute your alternate profile ID. This example uses December 20 and profile 2.

   ```json
   {"cmd":"ADD_PROFILE_SCHEDULE","profile_id":2,"start_date":"2026-12-20","start_time":"09:00:00","end_date":"2026-12-20","end_time":"09:04:00"}
   ```

3. Record the `id` returned by the add. Query `GET_PROFILE_SCHEDULER_STATUS` again before the start, after 09:00:00, and at or after 09:04:00. Expect `DEFAULT`, then `SCHEDULED` with your ID, then `DEFAULT` again. The diagnostics can show `Scheduled profile activated = …` and `Default profile restored = …`. Selection alone should leave the relay idle.
4. During an active period, power-cycle the bench. Once a valid RTC sample is available, status should again show the scheduled profile. Observe an idle relay on boot, even if a bell matches the minute used for the restart. Power-cycle again after expiry and confirm the default is active. The period should still be listed.
5. To conduct the fixed-date example on a spare bench with the physical load isolated, create the period first and keep the app disconnected. Use `{"cmd":"SYNC_RTC","datetime":"2026-12-20T08:59:40"}` to approach the boundary. Restore the correct local time when finished. When changing the RTC forward or backward, verify status follows the period and automatic bells are skipped in the minute being set.

## Relay output and existing functions

- With the physical load isolated, use a new future activation or repeat the controlled RTC bench setup. Place a date-specific bell at the period start in the target profile. Place a bell with a different duration at the same minute in the default profile. Check that those test IDs are free before adding them, and use your test date and profile IDs. The following example expects a single two-second ring from profile 2.

  ```json
  {"cmd":"ADD_SCHEDULE","id":2401,"profile_id":2,"name":"M24 target","type":"DATES","dates":["2026-12-20"],"time":"09:00","duration":2000}
  {"cmd":"ADD_SCHEDULE","id":2402,"profile_id":1,"name":"M24 fallback","type":"DATES","dates":["2026-12-20"],"time":"09:00","duration":3000}
  ```

- Repeat on a fresh test minute using a matching holiday or vacation. Profile selection should still switch, and the relay should stay idle. An explicit `{"cmd":"TEST_BELL","duration":1000}` with the load isolated should still pulse for one second. Check that the relay releases if the RTC becomes unavailable while it is ringing and that automatic scheduling resumes after a valid time returns, without replay.
- With Development task diagnostics visible, look for the scheduler and BLE free-stack messages during polling and a full list exchange. Check actual RTC-to-output timing and physical relay and LED levels. Actual heap, stack headroom, and flash behavior on a populated board are target measurements.

### Installed app regression

Connect with the existing app. Check the existing device name, authenticated reconnect, normal RTC display and sync, manual bell, profile and schedule lists, and holiday/vacation lists. Check that profile and schedule edits stay on their selected profile when an automatic switch occurs. During a timed period, the legacy manual profile action should display the rejection and the current selection should remain scheduled. Refresh the app after expiry and confirm it uses the restored effective profile. The installed app has no screen for managing M24 periods. Use the Development UART tool for those records. On a spare board, the [existing security checklist](M16_HARDWARE_ACCEPTANCE.md) also covers pairing, PIN-change reconnect, and physical recovery.

## Clean up test records

The automatic tool attempts cleanup in a finally block and confirms deletion by ID. If it stops after a lost reply, use `GET_PROFILE_SCHEDULES` to identify the exact profile and endpoints printed in the terminal. Confirm its identity with `GET_PROFILE_SCHEDULE` before deleting. Substitute your actual activation ID in both commands.

```json
{"cmd":"GET_PROFILE_SCHEDULE","id":1}
{"cmd":"DELETE_PROFILE_SCHEDULE","id":1}
```

Delete only the bell schedule and holiday IDs you created on the bench. For the bell examples use `{"cmd":"DELETE_SCHEDULE","id":2401}` and `{"cmd":"DELETE_SCHEDULE","id":2402}` if those are the IDs your add commands successfully created. Restore any test-only default selection or RTC setting you explicitly changed.

## Automated coverage

The M12 host runner exercises the production command dispatch, activation storage, profile selection, and bell service logic with simulated RTC timestamps, NVS, and output. It also checks the Flutter contract and the terminal tool with simulated serial responses.

Development and Production each recorded **218 passed, 0 failed, and 1 skipped**. AddressSanitizer and UndefinedBehaviorSanitizer were active. LeakSanitizer was skipped because its runtime cannot operate under ptrace. The installed SDK's pyserial also passed a read-only CLI smoke test against a local pseudo-terminal. These checks use no physical device.

| Scenarios | Executed checks |
| --- | --- |
| 1–10 | Empty and future periods, exact adjacent boundaries, default restoration, same-profile periods, enabled overlap validation, disabled periods |
| 11–16 | Re-enable conflicts, delete and update during a live period, profile references, invalid date and time |
| 17–25 | Leap day, month/year rollover and midnight, persisted reload inside and after a period, RTC adjustment and invalid time |
| 26–31 | NVS reload, corrupt rows and indexed read failure, out-of-space and commit failures, 32 records and pagination, ID high-water and profile deletion protection |
| 32–37 | Holiday/vacation suppression, duplicate control, legacy manual and JSON compatibility, overlapping RTC read/edit, bell behavior at a profile boundary |
| 38–40 | Feature disabled simulation and build, malformed JSON, legacy profile and schedule data |

From the repository root, run the host verification against your saved configuration. The optional `SMARTBELL_FLUTTER_SOURCE` environment variable points to the reviewed Flutter checkout for source-level compatibility comparison.

```sh
python3 tools/run_all_tests.py
python3 tools/run_all_tests.py --suite profile_scheduler
```

## Native build results

ESP-IDF v5.5.4 targeting classic ESP32 built all three configurations with zero compiler warnings. The Development and Production binaries are 10,288 B and 9,824 B larger than the corresponding M16 builds. All three partition tables match the verified M16 partition table byte for byte.

| Configuration | Application binary | Static DRAM | Static IRAM |
| --- | ---: | ---: | ---: |
| Development | 653,328 B | 97,588 B | 102,075 B |
| Production | 629,488 B | 91,772 B | 98,191 B |
| Development with profile scheduling off | 643,168 B | 93,668 B | 102,075 B |

The 1,048,576-byte application partition has 395,248 B free in Development and 419,088 B in Production. The feature adds 3,920 B of static DRAM compared with Development with profile scheduling off. The existing scheduler, BLE worker, and Development UART stacks are 4,096 B, 5,120 B, and 3,584 B. Compiler estimates for individual frames include 512 B for the paginated list, 592 B for JSON response serialization, and 48 B for the profile sample. Whole call chains and minimum free stack still need the target measurements described above.
