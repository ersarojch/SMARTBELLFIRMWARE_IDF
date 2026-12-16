# SmartBell M7 holiday and vacation test

The owner confirmed M0–M6 on hardware. M7 builds and host tests have passed. M7 hardware acceptance is pending.

## Rules, storage and failure behavior

Arduino V1.8 and M7 store a combined list of up to 20 records, with unique positive signed 32-bit holiday IDs, names of 1–24 UTF-8 bytes and an `enabled` Boolean that defaults to true. `HOLIDAY` supports 1–10 distinct exact dates. Duplicate dates collapse in first-seen order. `VACATION` has inclusive start and end dates, including a single-day range when the dates are equal. Holidays are global across profiles. Overlap is allowed and any enabled match blocks both weekly and dated schedules. Dates use strict Gregorian `YYYY-MM-DD` from 2000 through 2099, with leap days validated, and are held in RAM as `YYYYMMDD` integers. A type conversion clears the old date fields and requires the new type's dates. Omitted or null update fields retain their prior values except when the type changes.

The Preferences-compatible `smartbell/holidays` NVS string contains a root JSON array and has a 3500-byte limit. A missing key loads as empty. A key that is present but unreadable, a wrong type, malformed records, or duplicate IDs make eligibility unavailable. The holiday model leaves the stored value as found in these cases. ESP-IDF can invalidate damaged entries itself. A definite save failure retains the old timetable, while an uncertain save stops automatic output, blocks further holiday edits, and leaves the last readable snapshot available until reboot. The holiday model writes only its own key after an accepted command. [Arduino implementation](../reference_arduino/BellHolidays.cpp) · [NVS format and backup](NVS_STORAGE_FORMAT.md)

The scheduler checks the date from a valid DS3231 sample both before matching and immediately before dispatch. Invalid RTC time, unavailable holidays, unavailable schedules, or an ineligible profile prevents automatic ringing. The timetable lock guards the model and NVS commit. A scheduler edit gate brackets holiday edits, pauses dispatch during the commit, and invalidates overlapping RTC reads. Periodic checks allocate no heap memory. Suppression logs indicate state transitions instead of logging every poll.

A successful holiday edit stops an active automatic ring and clears the pending queue, even if the edit is a same-value update whose flash write can be skipped. A manual ring continues to its normal end. After a rule change, the current minute stays suppressed and missed bells are never replayed. The M5+ occurrence history remains intact across rule changes. At midnight an active ring can finish naturally, while a newly blocked date prevents pending and new automatic rings. The suppressed date is global, with profile eligibility checked separately. [Arduino scheduler](../reference_arduino/BellScheduler.cpp) · [Arduino command handlers](../reference_arduino/BellManagement.cpp)

## Build, flash and monitor

Use a spare classic ESP32 with the DS3231 connected, a test-only timetable, and the external bell load disconnected. If you use a copy of existing NVS data, back it up and check the partition geometry first. A fresh configuration leaves automatic ringing off. The local project can retain a previously configured M5/M6 bench option. [Partition and backup checks](NVS_STORAGE_FORMAT.md#back-up-the-original-device-before-flashing)

```sh
export IDF_TOOLS_PATH=/media/saroj/soft/espressif
source /media/saroj/soft/espressif/esp-idf-v5.5.4/export.sh
cd /media/saroj/soft/esp/Starting/electronic_bell/firmware
idf.py --version
idf.py -B build-m7-bench -D SDKCONFIG=sdkconfig.m7-bench menuconfig
```

In **SmartBell**, enable **Enable SmartBell automatic scheduler for bench testing** and leave **Enable SmartBell UART bench commands** off. Save and exit. Leave both options off to test holiday commands with automatic ringing disabled.

```sh
idf.py -B build-m7-bench -D SDKCONFIG=sdkconfig.m7-bench --no-hints build
PORT=/dev/ttyUSB0
idf.py -B build-m7-bench -D SDKCONFIG=sdkconfig.m7-bench -p "$PORT" flash
python -m serial.tools.miniterm --echo --eol LF "$PORT" 115200
```

Substitute the spare board's serial port. Open the terminal, press **EN/reset**, and check for `[SMARTBELL] Milestone M7`, the `HOLIDAYS: Loaded ... records` log, and the scheduler startup log in the enabled bench image. A valid previously saved holiday key now loads and allows the scheduler to start with its restrictions. An invalid holiday key produces `Bench scheduler blocked: holiday configuration unavailable`. Paste one JSON line and press **Enter**. **Ctrl+]** exits miniterm.

## Exact holiday commands

The examples assume an empty holiday list and unused IDs. All JSON responses below are complete lines.

| Send | Expected reply |
| --- | --- |
| `{"cmd":"GET_HOLIDAYS"}` | `{"status":"success","cmd":"GET_HOLIDAYS","count":0,"holidays":[]}` |
| `{"cmd":"ADD_HOLIDAY","id":71,"name":"Bench holiday","type":"HOLIDAY","dates":["2026-12-15","2026-12-15"]}` | `{"status":"success","cmd":"ADD_HOLIDAY","message":"Holiday/vacation added and saved to flash","id":71}` |
| `{"cmd":"ADD_HOLIDAY","id":72,"name":"Winter break","type":"VACATION","start_date":"2026-12-20","end_date":"2027-01-05"}` | `{"status":"success","cmd":"ADD_HOLIDAY","message":"Holiday/vacation added and saved to flash","id":72}` |
| `{"cmd":"UPDATE_HOLIDAY","id":71,"enabled":false}` | `{"status":"success","cmd":"UPDATE_HOLIDAY","message":"Holiday/vacation updated and saved to flash","id":71}` |
| `{"cmd":"DELETE_HOLIDAY","id":71}` | `{"status":"success","cmd":"DELETE_HOLIDAY","message":"Holiday/vacation deleted from flash","id":71}` |
| `{"cmd":"CLEAR_HOLIDAYS","confirm":false}` | `{"status":"error","cmd":"CLEAR_HOLIDAYS","message":"Use confirm:true to clear all holidays"}` |
| `{"cmd":"CLEAR_HOLIDAYS","confirm":true}` | `{"status":"success","cmd":"CLEAR_HOLIDAYS","message":"All holidays deleted from flash"}` |

After adding IDs 71 and 72, `GET_HOLIDAYS` should list both and include `2026-12-15` only once for ID 71. Use the confirmed clear only on a disposable bench list. For a preserved bench copy, delete just the added test IDs. To check a rejected update, send `{"cmd":"UPDATE_HOLIDAY","id":72,"start_date":"2027-01-06"}` while its end is January 5. Expect `{"status":"error","cmd":"UPDATE_HOLIDAY","message":"VACATION needs valid start_date <= end_date","id":72}`. The stored start remains December 20. The [command protocol](COMMAND_PROTOCOL.md#holidays-and-vacations) lists all validation errors.

## Hardware acceptance

1. **Block both schedule types.** On the spare, use the intended enabled active profile and choose unused IDs. The add commands below use that profile. December 15, 2026 is Tuesday. Add holiday 71 using the table above, then send:

   ```json
   {"cmd":"ADD_SCHEDULE","id":701,"name":"Weekly test","type":"WEEKLY","days":[2],"time":"09:05","duration":3000}
   {"cmd":"ADD_SCHEDULE","id":702,"name":"Dated test","type":"DATES","dates":["2026-12-15"],"time":"09:05","duration":3000}
   {"cmd":"SYNC_RTC","datetime":"2026-12-15T09:04:40"}
   ```

   At 09:05 (about 20 seconds after sync), both rings should be suppressed. The holiday log may have appeared when the rule was loaded or the clock was set. Verify `{"cmd":"TEST_BELL","duration":3000}` still starts a three-second manual ring.

2. **Resume without replay.** During 09:05 disable holiday 71 with `{"cmd":"UPDATE_HOLIDAY","id":71,"enabled":false}`. The suppressed rings should stay silent for the rest of 09:05. Set schedule 702 to a fresh time and set the clock just before it:

   ```json
   {"cmd":"UPDATE_SCHEDULE","id":702,"time":"09:06","duration":20000}
   {"cmd":"SYNC_RTC","datetime":"2026-12-15T09:05:40"}
   ```

   At 09:06 wait for automatic ID 702, then re-enable the holiday using `{"cmd":"UPDATE_HOLIDAY","id":71,"enabled":true}`. The automatic ring should stop. Repeat a holiday edit during a 20-second manual ring and verify that it finishes its full duration. Restore holiday 71 to enabled for persistence checking.

3. **Verify the inclusive vacation endpoints.** Add vacation 72 from the command table and a dated schedule on five test dates:

   ```json
   {"cmd":"ADD_SCHEDULE","id":703,"name":"Vacation bounds","type":"DATES","dates":["2026-12-19","2026-12-20","2026-12-25","2027-01-05","2027-01-06"],"time":"09:05","duration":3000}
   ```

   For each date, use `SYNC_RTC` to set that date at `09:04:40` and wait 20 seconds. The bell should ring on December 19 and January 6. It should stay silent on December 20, December 25, and January 5. Test in chronological order to keep the M5 clock-rewind guard out of the boundary test. A single-day vacation uses equal start and end. Adding a second overlapping enabled record should keep the day blocked when you disable just one of the two.

4. **Check persistence and boot safety.** Power-cycle the ESP32. Use `GET_HOLIDAYS` and verify the saved dates, ranges, and enabled states. Confirm the bench scheduler still starts with valid records. At a fresh future test minute on a blocked day the outputs should stay idle. Switch to another enabled profile with a controlled schedule for that date and confirm the same restriction applies.
5. **Check invalid or missing inputs.** Verify the invalid range example leaves the saved list unchanged. For an RTC-disconnected bench test, power off before disconnecting the RTC, reboot, and confirm `GET_TIME` reports an untrusted clock, automatic output stays idle, and `TEST_BELL` works. For an unreadable holiday-store test, use a disposable copy containing invalid holiday data. Verify the startup guard blocks automatic output and preserves the key. The host suite covers wrong types and failed or uncertain commits without physical flash.
6. **Clean up.** Delete only your test record and schedule IDs, then restore the spare's correct local time with `SYNC_RTC`.

## Earlier regressions and deployment boundary

- **M0–M2:** Check startup markers through M7, idle outputs at boot, a timed manual ring and `STOP_BELL`, DS3231 time reads and recovery.
- **M3–M4:** Check one serial JSON reply per line, schedule CRUD, profile filtering, and schedule persistence after power removal.
- **M5–M6:** On an allowed date, check simultaneous matches, queue order, the output gap, and active-profile selection. Switch profiles during an automatic ring and during a manual ring. Verify the active ID persists and deletion protection still applies. [M5 scheduler tests](M5_AUTOMATIC_SCHEDULER_TEST.md) · [M6 profile tests](M6_PROFILE_MANAGEMENT_TEST.md)

After building from `firmware/`, run `bash tests/run_command_tests.sh`. It checks the wire protocol, legacy NVS load, type conversion, overlap, date and payload limits, inclusive boundary and midnight scheduling, edits during active and pending rings, and storage failures. Hardware timing and relay acceptance require the spare test.

After M7 hardware acceptance, enabling automatic ringing is an explicit configuration and deployment step. Verify a backup, the device's RTC, active profile and saved holiday rules first. Build with the tested scheduler option enabled and flash only the intended device. M7 keeps the option off in fresh configurations and introduces no automatic deployment or production enablement. Calendar recurrence beyond the stored exact dates and ranges is outside the Arduino protocol. BLE and Flutter integration remain deferred.
