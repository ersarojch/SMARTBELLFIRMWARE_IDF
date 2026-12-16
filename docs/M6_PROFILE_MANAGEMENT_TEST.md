# SmartBell M6 profile management test

The owner confirmed M0–M5 hardware testing. M6 has been built and host-tested. Its hardware acceptance is pending.

## Profile model and storage

The Arduino model uses a positive signed 32-bit `id`, a 25-byte `name` array, a 65-byte `description` array, and a Boolean `enabled`. The array sizes include the terminating zero, so names use 1–24 UTF-8 bytes and descriptions use 0–64 bytes. Up to eight profiles share one active ID. On first use M6 saves enabled profile 1 as `Default` with an empty description. ID 1 is permanent. Its metadata can be edited and it can be disabled while inactive.

`smartbell/profiles` is an NVS string containing `{"active_profile_id":1,"profiles":[{"id":1,"name":"Default","description":"","enabled":true}]}`. Its JSON budget is 3000 bytes excluding the terminator. M6 uses the Arduino key, value type and record fields. Valid saved profiles and their active ID load first. An absent key is the only case that seeds Default. Corrupt data, a missing Default ID, or a missing or disabled active profile keeps automatic scheduling unavailable and preserves the original record. A definite save failure retains the previous RAM state. An uncertain save outcome blocks profile and schedule edits and automatic ringing until reboot.

Schedule associations remain in `smartbell/list`. They use positive IDs and allow disabled or inactive profiles. The schedule ID is unique across all profiles. An omitted profile when adding a schedule uses the current active ID. On legacy load, an omitted profile uses ID 1. Records that already reference an absent profile keep that ID and appear in `GET_SCHEDULES` with `all:true`. Move one to an existing profile with `UPDATE_SCHEDULE` if needed. Profile changes never cascade to schedules.

The schedule model and profile model share one timetable mutex. A delete checks associated records while schedule assignments and commits are excluded. `GET_PROFILES` takes both its profiles and counts from that same protected state. If M4 schedule state cannot be determined, profile counts and deletions that need those counts return an error. A profile mutation opens the scheduler edit gate before taking the timetable lock, then signals completion after releasing it. The scheduler checks the current active profile immediately before arming the output. RTC reads, UART transmission and the duration of an active ring run outside the timetable lock.

The scheduler remains a controlled bench option. It checks the DS3231 and schedule enablement, and rings only schedules assigned to the enabled active profile. A committed change of active ID stops an automatic ring, drops pending rings and suppresses the current matching minute. It lets an active manual ring finish. Re-selecting the same active ID leaves the ring and queue alone. The M5 occurrence history stays in RAM. M6 preserves the `smartbell/holidays` startup guard, including for existing empty or wrong-type values. Holiday and vacation suppression is M7. [Arduino profile rules](../reference_arduino/BellProfiles.cpp) · [Arduino management commands](../reference_arduino/BellManagement.cpp) · [NVS compatibility and backup](NVS_STORAGE_FORMAT.md)

## Build, flash and monitor

Use a spare classic ESP32 with a connected DS3231, a controlled schedule list, and the external bell load disconnected. The default configuration supports profile commands with automatic ringing disabled. A project that already has the M5 scheduler option enabled retains that local setting. The separate configuration below isolates this test.

```sh
export IDF_TOOLS_PATH=/media/saroj/soft/espressif
source /media/saroj/soft/espressif/esp-idf-v5.5.4/export.sh
cd /media/saroj/soft/esp/Starting/electronic_bell/firmware
idf.py --version
idf.py -B build-m6-bench -D SDKCONFIG=sdkconfig.m6-bench menuconfig
```

Under **SmartBell**, enable **Enable SmartBell automatic scheduler for bench testing** and leave **Enable SmartBell UART bench commands** off. Save and exit. For a profile-only test, leave both options off. Substitute the spare board's actual port.

```sh
idf.py -B build-m6-bench -D SDKCONFIG=sdkconfig.m6-bench --no-hints build
PORT=/dev/ttyUSB0
idf.py -B build-m6-bench -D SDKCONFIG=sdkconfig.m6-bench -p "$PORT" flash
python -m serial.tools.miniterm --echo --eol LF "$PORT" 115200
```

Paste one JSON line at a time and press **Enter**. Use **Ctrl+]** to close the terminal. On a fresh spare the logs should include `[SMARTBELL] Milestone M6` and `PROFILES: Loaded 1 profiles, active profile 1`. The automatic bench image also reports `SCHEDULER: Started` if its prerequisites are satisfied.

## Profile commands and restrictions

These examples assume a fresh spare with profile 1 active. Use unused IDs for the test.

| Send | Expected reply |
| --- | --- |
| `{"cmd":"GET_PROFILES"}` | `{"status":"success","cmd":"GET_PROFILES","active_profile_id":1,"count":1,"profiles":[{"id":1,"name":"Default","description":"","enabled":true,"schedule_count":0}]}` |
| `{"cmd":"ADD_PROFILE","id":2,"name":"Exam","description":"Bench timetable"}` | `{"status":"success","cmd":"ADD_PROFILE","message":"Profile created and saved to flash","id":2}` |
| `{"cmd":"UPDATE_PROFILE","id":2,"enabled":false}` | `{"status":"success","cmd":"UPDATE_PROFILE","message":"Profile updated and saved to flash","id":2}` |
| `{"cmd":"SET_ACTIVE_PROFILE","id":2}` while disabled | `{"status":"error","cmd":"SET_ACTIVE_PROFILE","message":"Disabled profile cannot be activated","id":2}` |
| `{"cmd":"UPDATE_PROFILE","id":2,"enabled":true}` | `{"status":"success","cmd":"UPDATE_PROFILE","message":"Profile updated and saved to flash","id":2}` |
| `{"cmd":"SET_ACTIVE_PROFILE","id":2}` once enabled | `{"status":"success","cmd":"SET_ACTIVE_PROFILE","message":"Active profile changed and saved to flash","id":2}` |
| `{"cmd":"UPDATE_PROFILE","id":2,"enabled":false}` while active | `{"status":"error","cmd":"UPDATE_PROFILE","message":"Cannot disable the active profile","id":2}` |
| `{"cmd":"DELETE_PROFILE","id":2}` while active | `{"status":"error","cmd":"DELETE_PROFILE","message":"Switch to another profile first","id":2}` |
| `{"cmd":"DELETE_PROFILE","id":1}` | `{"status":"error","cmd":"DELETE_PROFILE","message":"Default profile cannot be deleted","id":1}` |
| `{"cmd":"SET_ACTIVE_PROFILE","id":1}` | `{"status":"success","cmd":"SET_ACTIVE_PROFILE","message":"Active profile changed and saved to flash","id":1}` |
| `{"cmd":"DELETE_PROFILE","id":2}` while inactive and empty | `{"status":"success","cmd":"DELETE_PROFILE","message":"Profile deleted from flash","id":2}` |

Leave profile 2 available for the scheduler test below. If it was deleted during the command test, recreate it with the add command in the table. Duplicate IDs, non-integer IDs, invalid names or descriptions, and a ninth profile yield errors without changing the profile list. The full reply catalog is in the [command protocol](COMMAND_PROTOCOL.md#schedule-profiles).

## Scheduler acceptance

1. **Set up two profiles.** Start with profile 1 active and enabled profiles 1 and 2. Add a schedule to each profile at the same time. Tuesday is day 2 in the weekly bitmask. The clock command sets the spare RTC to 20 seconds before the first ring.

   ```json
   {"cmd":"ADD_SCHEDULE","id":601,"name":"Default bench","profile_id":1,"type":"WEEKLY","days":[2],"time":"09:05","duration":20000}
   {"cmd":"ADD_SCHEDULE","id":602,"name":"Exam bench","profile_id":2,"type":"WEEKLY","days":[2],"time":"09:05","duration":3000}
   {"cmd":"GET_PROFILES"}
   {"cmd":"GET_SCHEDULES","profile_id":2}
   {"cmd":"GET_SCHEDULES","all":true}
   {"cmd":"SYNC_RTC","datetime":"2026-12-15T09:04:40"}
   ```

   Expect one schedule per profile and IDs 601 and 602 in the all-schedules reply. At 09:05, wait for `Automatic bell triggered: ID=601`. Verify that profile 2's schedule remains idle.

2. **Switch during the ring.** While ID 601 is active, send `{"cmd":"SET_ACTIVE_PROFILE","id":2}`. The output should stop immediately after the change is committed. ID 602 must stay idle for the rest of 09:05. A bare `{"cmd":"GET_SCHEDULES"}` should now show only profile 2 and ID 602. The all-schedules reply should still show both original IDs.
3. **Verify the next occurrence.** Set ID 602 to a later minute and advance the bench clock before it.

   ```json
   {"cmd":"UPDATE_SCHEDULE","id":602,"time":"09:07"}
   {"cmd":"SYNC_RTC","datetime":"2026-12-15T09:06:50"}
   ```

   At 09:07 expect ID 602 for three seconds. For offline testing leave the bench powered and close the terminal before the due minute.

4. **Verify persistence and manual ringing.** Power-cycle the spare and run `{"cmd":"GET_PROFILES"}`. Expect `active_profile_id:2` and both counts still at one. With the automatic output idle, run `{"cmd":"TEST_BELL","duration":10000}`, then `{"cmd":"SET_ACTIVE_PROFILE","id":1}` during the manual ring. Confirm that the manual ring lasts ten seconds from when it started.
5. **Verify association protection and clean up.** With profile 1 active, send `{"cmd":"DELETE_PROFILE","id":2}`. Expect `Profile has schedules; move/delete them before deleting profile`. Send `{"cmd":"UPDATE_SCHEDULE","id":602,"profile_id":1}` and repeat the delete. Confirm with `GET_SCHEDULES` and `all:true` that IDs 601 and 602 still exist, under profile 1. Delete the two test IDs individually if done. Restore the spare's time with a valid `SYNC_RTC` request.

## M0–M5 regression and known limits

- **M0–M2:** Verify the M0–M6 markers, idle outputs on startup, `GET_TIME`, and a manual ring with an immediate `STOP_BELL`. Verify RTC failure leaves manual ringing available.
- **M3–M4:** Check one JSON response per input line, the three schedule filters, update and delete, and persistence after power removal.
- **M5:** Repeat a simultaneous weekly and dated match within the active profile. Check storage order, the 500 ms minimum gap, busy rejection, and automatic suppression in the minute the board boots. [M5 scheduler checklist](M5_AUTOMATIC_SCHEDULER_TEST.md)
- **Guards:** A regular build with both bench options off accepts all five profile commands and keeps the automatic output disabled. A bench with a saved holiday key refuses automatic startup. BLE, Flutter integration and holiday/vacation management await later milestones.

Run `bash tests/run_command_tests.sh` after building from `firmware/`. The host suite checks replies, legacy profile load, persistence, corrupt data, capacity, the schedule-add/profile-delete race, switching during a ring and during an RTC read, and uncertain NVS commits.
