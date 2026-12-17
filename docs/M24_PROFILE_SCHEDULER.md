# M24 automatic profile scheduling

M24 lets the ESP32 use an existing profile during a local DS3231 date and time interval. A period contains its own generated ID, a profile ID, a start and end, and an enabled flag. Bell schedules keep their existing IDs, profile associations, and storage.

## Profile selection

The profile selected before upgrading becomes the saved default. With no eligible period, manual selection through the existing `SET_ACTIVE_PROFILE` command works as before and saves the selected profile as the default. During an eligible period, the timed profile takes priority. The same manual command returns a compatible error. Use `SET_DEFAULT_PROFILE` to change the fallback while the period runs.

- A period applies when `start <= RTC time < end`. Both endpoints are local dates and times with one-second precision. Dates cover 2000–2099, including leap days.
- Adjacent intervals and multiple intervals for the same profile are allowed. Enabled intervals must be disjoint, including during an update or when re-enabling a period. Disabled periods may overlap.
- A disabled profile is skipped. A period referencing it remains stored, and an enabled period still reserves its interval for overlap validation.
- The saved default and the effective profile must remain enabled. A profile referenced by any stored period is protected against deletion, including when the period is disabled or expired. Remove its period references first, then apply the existing profile deletion rules.
- Selection is evaluated on startup, during RTC polling, after `SYNC_RTC`, and when periods or the default change. `GET_PROFILES` and `GET_SCHEDULES` report the effective profile in `active_profile_id`.

## Execution and synchronization

The [profile scheduler](../firmware/components/bell_profile_scheduler/bell_profile_scheduler.c) resolves the profile using the same RTC sample that the [bell scheduler](../firmware/components/bell_scheduler/bell_scheduler.c) uses to match bell schedules. With the saved bench configuration, the existing task runs every 50 ms and polls the RTC every 250 ms. Selection and status normally reflect a boundary within one successful poll interval. I²C errors, flash operations, and task scheduling can delay that sample.

Bell matching still requires a valid clock, usable timetable, enabled schedule, effective profile, and a date clear of global holidays and vacations. Profile selection alone leaves the relay idle. A natural transition at second zero can execute a due bell in the newly selected profile. A switch observed later in the minute suppresses new automatic work for that minute. Old-profile queued bells are dropped and an old-profile automatic output is stopped. Manual `TEST_BELL` uses the existing output path and timer. If adjacent periods select the same profile, the profile and its duplicate tracking stay in place.

The existing no-replay rules still apply after boot, clock corrections, missed minutes, and recovery from an invalid RTC. While the RTC is invalid, status reports the saved default with a null timestamp and the scheduler withholds automatic bells. An already-running bell can finish on the output timer after an RTC failure. Profile activation storage failure suppresses automatic bells and prevents edits to the uncertain period table until restart. The manual bell remains available through an enabled transport.

The timetable mutex serializes period, profile, schedule, and holiday changes. The scheduler can take the timetable lock, and mutation callbacks run outside that lock. The existing revision and edit gates reject an in-flight RTC sample if a command changed the timetable while it was being read. RTC transactions happen outside the scheduler mutex. Candidate data stays private until a write succeeds. M24 uses fixed table and storage buffers and adds zero FreeRTOS tasks.

## NVS format and capacity

| Namespace / key | NVS type | Contents |
| --- | --- | --- |
| `smartbell/profiles` | String | Existing profile JSON. The stored `active_profile_id` now represents the saved default. |
| `smartbell/profile_sched` | String | M24 versioned activation table. |

The M24 string is compact JSON with schema `[version,last_id,records]`. Each record is `[id,profile_id,start_YYYYMMDD,start_seconds,end_YYYYMMDD,end_seconds,enabled]`. Seconds count from local midnight. This is the first activation for profile 2 from 08:00 on December 20 to 17:00 on December 30.

```json
[1,1,[[1,2,20261220,28800,20261230,61200,true]]]
```

Rows are sorted by increasing ID. IDs start at 1 and increase to `2147483647`. The `last_id` high-water mark is saved with the rows so deleting the highest ID or all records cannot reuse it. The loader checks version, row shape, sorted unique IDs, date ranges, bounds, references, and enabled overlaps. Genuine absence starts with an empty table in RAM. An indexed key whose value is unreadable, invalid, or inconsistent is preserved and reported as unavailable. A load can distinguish missing data from corruption while evidence of the key survives in NVS.

The storage buffer is 2,081 bytes including the terminator for up to 32 records. It fits the NVS string limit. Writes preflight available 32-byte entries and then depend on the SDK write and commit result. A string still needs enough contiguous free entries on one NVS page. Usable space varies with the existing timetable, other keys, and fragmentation. A definite out-of-space error retains the prior configuration. An uncertain write or commit blocks further period changes and automatic output for that boot. Boot revalidates the last recoverable NVS record. Period expiry and ordinary polling perform zero flash writes. [ESP-IDF NVS storage and recovery](https://docs.espressif.com/projects/esp-idf/en/release-v5.5/esp32/api-reference/storage/nvs_flash.html).

The partition table has a 20 KiB `nvs` partition at `0x9000` and a 1 MiB factory application at `0x10000`. The activation table uses that existing NVS partition. With the feature off, firmware ignores and preserves the activation key and uses manual profile selection. Before deleting a referenced profile in a build with the feature off, remove its activation records from a build with M24 enabled. Otherwise, M24 will reject the orphaned reference when it reloads the table.

## Menuconfig

Open **SmartBell Configuration → Profile Scheduling** in a build with the automatic bell scheduler enabled.

| Setting | Default | Effect |
| --- | --- | --- |
| Enable automatic profile scheduling | On | Adds timed selection and the M24 commands. |
| Maximum profile activation records | 32 | Range 1–32 for new records. Reducing the limit retains and evaluates existing records. |
| Log profile scheduler transitions | On in Development | Reports loads, profile transitions, and rejected overlaps. Clear the app-command-only serial option to see these logs. |

Use the [command reference](M24_PROFILE_SCHEDULER_COMMANDS.md) for wire formats, the [hardware test guide](M24_PROFILE_SCHEDULER_TESTING.md) for the bench procedure, and the [app integration notes](M24_APP_INTEGRATION.md) for compatibility details.

## Changed files

| Area | Created | Modified |
| --- | --- | --- |
| Profile scheduling | `bell_profile_scheduler/CMakeLists.txt`, `bell_profile_scheduler/bell_profile_scheduler.c`, `bell_profile_scheduler/include/bell_profile_scheduler.h` | `bell_profiles/bell_profiles.c`, `bell_profiles/include/bell_profiles.h`, `bell_profiles/include/bell_profiles_integration.h`, `bell_schedule/bell_schedule.c` |
| Commands and runtime | `bell_commands/profile_scheduler_commands.c`, `bell_commands/profile_scheduler_commands.h` | `bell_commands/bell_commands.c`, `bell_commands/CMakeLists.txt`, `bell_config/Kconfig.projbuild`, `bell_scheduler/bell_scheduler.c`, `bell_scheduler/include/bell_scheduler.h`, `bell_scheduler/CMakeLists.txt`, `bell_storage/bell_storage.c`, `bell_storage/include/bell_storage.h`, `firmware/main/main.c`, `firmware/main/CMakeLists.txt` |
| Tests and tools | `tests/simulation/m24_profile_scheduler_cases.h`, `tests/integration/test_m24_profile_scheduler_tool.py`, `tools/m24_profile_scheduler_test.py` | `tests/simulation/bell_scheduler_host_test.c`, `tests/fixtures/bell_nvs_host_mock.c`, `tests/fixtures/bell_nvs_host_mock.h`, `tests/regression/check_protocol.py`, `tools/run_all_tests.py` |
| Documentation | `docs/M24_PROFILE_SCHEDULER.md`, `docs/M24_PROFILE_SCHEDULER_COMMANDS.md`, `docs/M24_PROFILE_SCHEDULER_TESTING.md`, `docs/M24_APP_INTEGRATION.md` | |

Short component paths in the table are relative to `firmware/components/`.
