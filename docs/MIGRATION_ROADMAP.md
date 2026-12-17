# SmartBell ESP-IDF migration roadmap

The owner confirmed M0–M8 on physical hardware. M9 provides Arduino V1.8 multipart BLE communication and M10 adds the PIN lifecycle. M11 checks the installed Flutter app workflow against both firmware versions and fixes recovery after an interrupted reply. The M12 software run identified three baseline failures and verified proposed fixes in a temporary copy. M13 centralizes the saved bench defaults. M14 adds factory MAC identity and automatic advertising names. M15 is deferred after rollback to the M14 pairing workflow. M16 applies the reliability corrections and verifies Development and Production builds. Hardware acceptance of M16 is pending. The source in `reference_arduino/` remains the behavior baseline. [M12 reliability report](M12_RELIABILITY_REPORT.md), [M13 configuration](M13_CONFIGURATION_REFERENCE.md), [M16 verification](M16_PRODUCTION_HARDENING.md).

## Proposed component boundaries

Keep `main` responsible for startup wiring. UART and the BLE worker call `bell_commands` with their own transport contexts. `bell_security` validates Arduino-compatible PIN storage, configures Bluedroid pairing and owns setup and recovery. `bell_ble` enforces those policies on the GATT session and owns subscriptions, the bounded command queue, RX assembly, TX framing and transport timeouts. `bell_json` shares input validation between requests and stored data. `bell_profiles`, `bell_schedule`, and `bell_holidays` share the timetable lock and own their respective models. `bell_storage` owns NVS operations. `bell_scheduler` evaluates the DS3231 date and time, rechecks the active profile and holiday eligibility, and starts the output through `bell_output`.

## Milestones and acceptance tests

| Milestone | Deliverable and acceptance criteria | Hardware test before advance |
| --- | --- | --- |
| **M0 · Source analysis and native boot** | Complete the five reference documents. Build a classic `esp32` project with native ESP-IDF and a USB console startup banner showing M0, IDF version and free heap. | Flash a spare, monitor first boot and reset, and capture the five `[SMARTBELL]` lines. Confirm a stable console and no unexpected resets. |
| **M1 · LED and relay output driver** | Native GPIO2 and GPIO16 outputs, inactive levels loaded before direction enable, one-shot timed ringing, busy rejection and manual stop. Retains the M0 banner and adds a development UART test mode that defaults to disabled. | With the bell load disconnected, check GPIO2/16 during startup and reset. Exercise timed rings, stop, repeated requests, invalid duration rejection and status. See [M1 bell output test](M1_BELL_OUTPUT_TEST.md). |
| **M2 · I²C and DS3231 RTC driver** | Native I²C master and DS3231 driver. Keep the RTC as the local clock, detect oscillator-stop and corrupt values, verify writes before clearing OSF, and continue startup with a missing RTC. Extend the opt-in UART bench reader. | Check probe, ticks, date validation, manual set, OSF recovery, ESP32 reset, battery-backed retention and missing-RTC startup. Repeat M1 output tests. See [M2 RTC driver test](M2_RTC_DRIVER_TEST.md). |
| **M3 · Production JSON commands** | Transport-independent cJSON processor for `GET_TIME`, `SYNC_RTC`, `TEST_BELL` and `STOP_BELL`. The native UART receiver handles partial and oversized frames. A mutually exclusive bench build retains the M1/M2 tests. | Verify exact JSON replies and UART framing, trusted and untrusted RTC time, timed rings, repeat rejection and stopping. See [M3 UART hardware tests](M3_JSON_COMMAND_TEST.md). |
| **M4 · NVS storage and schedule management** | Use the Arduino Preferences-compatible `smartbell/list` format for schedule CRUD and enable/disable. Read the existing profile context and acknowledge changes after a successful NVS write and commit. Protect an unreadable collection from replacement. | Verify weekly and dated records through reset and USB power removal, confirm profile filtering on a backup-derived image, check M0–M3 behavior, and verify that stored schedules alone leave the bell idle. See [M4 storage and schedule test](M4_STORAGE_SCHEDULE_TEST.md). |
| **M5 · Automatic schedule execution** | Use DS3231 local time and the schedule snapshot for minute matching, occurrence tracking, queued rings and the 500 ms gap. Build-time bench opt-in and a stored-holiday check gate automatic output pending M7. | Exercise weekly and dated matches, multiple schedules due together, RTC loss/recovery, restart, and manual stop. Confirm disabled schedules and inactive profiles remain idle. See [M5 scheduler test](M5_AUTOMATIC_SCHEDULER_TEST.md). |
| **M6 · Full schedule profiles** | Port Arduino-compatible profile CRUD and activation to native NVS, with one active-profile source and synchronized schedule associations. | Test profile filtering and counts, active and disabled profile restrictions, persistence, switching during automatic and manual ringing, and the UART reply contract. See [M6 profile test](M6_PROFILE_MANAGEMENT_TEST.md). |
| **M7 · Holidays and vacations** | Port the original holiday/vacation storage, five commands, and date eligibility. Keep automatic ringing bench-only until hardware acceptance. | Check enabled and disabled exceptions, inclusive vacations, overlaps, date rollover, mutation during queued or active rings, and legacy `smartbell/holidays` data. See [M7 holiday test](M7_HOLIDAY_VACATION_TEST.md). |
| **M8 · BLE and security** | Provide native Bluedroid GATT using the V1.8 identity, authenticated pairing, bonding, Arduino-compatible PIN loading and short read-only JSON transport. Keep default-PIN restrictions enforced. | Validate Android pairing, protected RX/TX and subscription, MTU, reconnect, UART and automatic ringing during BLE activity. See [M8 BLE security test](M8_BLE_SECURITY_TEST.md). |
| **M9 · BLE multipart** | Port V1.8's 3500-byte RX and 12000-byte TX protocol and 30-second RX and 120-second TX idle limits. Reuse the shared dispatcher for short and multipart requests. Keep default-PIN restrictions active. | Check the installed Flutter app, authenticated list and edit operations on an unrestricted spare if available, interruption and reconnect, heap headroom, and automatic ringing under BLE traffic. See [M9 BLE multipart test](M9_BLE_MULTIPART_TEST.md). |
| **M10 · PIN lifecycle and recovery** | Commit authenticated PIN changes through the original `bellsec` keys and revoke old bonds before advertising. Use GPIO25 by default and select GPIO4 for units wired to the Arduino source. | Verify onboarding, a leading-zero PIN, PIN persistence, interrupted transition recovery, invalidated bonds, the 10050 ms physical hold and unchanged schedules, profiles, holidays and RTC. See [M10 app and recovery test](M10_PIN_MANAGEMENT_TEST.md). |
| **M11 · Flutter app integration** | Compare the installed app source with Arduino V1.8 and native firmware. All 18 app commands are implemented. Close interrupted multipart transfers when the app ends its notification subscription, retain protected TX baseline reads and verify large list framing in host tests. | On the Redmi Note 10 Pro and the bench ESP32, confirm discovery, pairing, PIN change and recovery, RTC sync, Test Bell, timetable editing, profile copy, offline ringing, holiday suppression, large transfers and reconnect. See [M11 compatibility matrix and acceptance checklist](M11_FLUTTER_INTEGRATION_TEST.md). |
| **M12 · Automated reliability and regression** | Run native driver, storage, security and BLE code against isolated fixtures, accelerate at least 30 virtual scheduler days, stress shared command and transfer paths, and confirm a standalone production build. Record failures and verify proposed corrections in a temporary copy. From the repository root, use `python3 tools/run_all_tests.py` in place of the historical `firmware/tests` runner. [M12 automated test guide](M12_AUTOMATED_TEST_GUIDE.md). | Measure relay and RTC timing, verify physical persistence and Android sessions on the bench, and complete live stability and memory observations. [M12 hardware checklist](M12_HARDWARE_CHECKLIST.md). |
| **M13 · Centralized build configuration** | Place board settings, build labels, BLE timing, scheduler polling, recovery hold and Development controls in the SmartBell menu. Preserve the installed app contract and saved data. Produce an independent Production variant with authenticated BLE and automatic scheduling. [Configuration reference](M13_CONFIGURATION_REFERENCE.md). | Verify baseline and Production images on the spare with the existing app. Confirm the startup output and relay idle state, RTC, recovery, saved plans, holiday suppression and normal offline ringing. [M13 hardware steps](M13_MENUCONFIG_GUIDE.md#remaining-physical-acceptance). |
| **M14 · Factory identity and dynamic advertising** | Derive the public device ID and automatic BLE name from the factory base MAC. Advertise the existing 128-bit service UUID and complete name in separate bounded packets. Verify common Development and Production builds, legacy mode and a 10,000-device simulation. [Identity and packet layout](M14_DEVICE_IDENTIFICATION.md). | In the installed app, verify dynamic discovery, bonded pairing and reconnect, existing bell controls and schedule data, recent-device behavior, label stability after restart, and two devices if available. [M14 hardware steps](M14_DEVICE_IDENTIFICATION_TEST.md#installed-app-hardware-acceptance). |
| **M15 · Deferred** | Keep the M14 PIN, pairing and recovery workflow after rollback. | [Current security behavior](M16_SECURITY_REVIEW.md). |
| **M16 · Production firmware hardening** | Verify Development and Production separately. Exclude application UART commands from Production, protect sensitive diagnostics, fix relay-off and NVS load faults and release BLE resources on worker startup failure. Keep the current app, storage and partition contracts. [M16 build and software results](M16_PRODUCTION_HARDENING.md). | Verify Android pairing and persistence, startup and timed output, RTC loss and recovery, offline scheduling, Production UART isolation and watchdog behavior on a spare. [M16 hardware acceptance](M16_HARDWARE_ACCEPTANCE.md). |

M0 through M3 used the standard single-app IDF table with a 4 MB flash setting. M4 uses a custom table that matches the NVS offset and size of the installed Arduino core's standard 4 MB layout. Check the original device's actual table before flashing it. See [NVS storage and backup](NVS_STORAGE_FORMAT.md).

## M0 build and toolchain

Verified on Linux using the installed ESP-IDF **v5.5.4**, target **`esp32`**, Python **3.10.12** from the IDF virtual environment, CMake **3.22.1**, Ninja **1.10.1**, GNU Make **4.3**, Xtensa GCC **14.2.0** (`esp-14.2.0_20260121`), and esptool **4.12.dev2**. The M0 build completed with no warnings and produced a 136,144-byte app image.

Activate the installed toolkit and build in the same terminal.

```sh
export IDF_TOOLS_PATH=/media/saroj/soft/espressif
source /media/saroj/soft/espressif/esp-idf-v5.5.4/export.sh
cd /media/saroj/soft/esp/Starting/electronic_bell/firmware
idf.py --version
idf.py build
```

`firmware/sdkconfig.defaults` selects `esp32`. The build generates `sdkconfig` and `build/` locally. [ESP-IDF v5.5.4 `idf.py` reference](https://docs.espressif.com/projects/esp-idf/en/v5.5.4/esp32/api-guides/tools/idf-py.html).

## M0 hardware test

1. Use a spare classic ESP32 DevKit with 4 MB flash on USB power and disconnect external bell drivers/loads. If using the original unit, first complete the [backup and partition checks](NVS_STORAGE_FORMAT.md#back-up-the-original-device-before-flashing). A full M0 flash replaces the bootloader, partition table and app at their generated offsets.
2. Run the build commands above and set `PORT` to the connected test device. Close other terminal programs using that port. Flash and then open the monitor with the following commands.

   ```sh
   PORT=/dev/ttyUSB0
   idf.py -p "$PORT" flash
   idf.py -p "$PORT" monitor
   ```

3. Confirm the five lines below at 115200 baud, alongside normal ESP-IDF boot logs. `<free bytes>` stands for the positive integer reported on your board. The project returns from `app_main` after printing. Press EN/reset to see the banner again and confirm the board stays up afterward. Exit the monitor with `Ctrl+]`.

   ```text
   [SMARTBELL] ESP-IDF firmware
   [SMARTBELL] Milestone M0
   [SMARTBELL] System initialized
   [SMARTBELL] ESP-IDF version: v5.5.4
   [SMARTBELL] Available heap: <free bytes> bytes
   ```

4. Report the five lines and whether the banner reappears on a manual reset. RTC, BLE, bell outputs, scheduler and persistent application configuration are tested in later milestones.

Use the [M16 hardware procedure](M16_HARDWARE_ACCEPTANCE.md) for the current firmware. [ESP-IDF flash and monitor commands](https://docs.espressif.com/projects/esp-idf/en/v5.5.4/esp32/api-guides/tools/idf-py.html).
