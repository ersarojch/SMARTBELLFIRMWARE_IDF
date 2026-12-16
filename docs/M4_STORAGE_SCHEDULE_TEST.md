# SmartBell M4 storage and schedule test

M4 uses native ESP-IDF v5.5.4 on classic ESP32. M0–M3 were confirmed by the owner before M4. This image's hardware acceptance is pending.

## Build and host verification

The normal UART image and the optional M1/M2 bench image built without warnings. The host command suite exercises the M3 commands, exact schedule replies, reload from legacy strings, limits, invalid data, allocation and storage failures, and commit-before-publish behavior using an NVS mock. The M1/M2 driver harness and the M3 UART framing simulation also passed. After building, rerun the command and storage suite from `firmware/` with `bash tests/run_command_tests.sh`.

## Implementation

UART0 runs at **115200 baud, 8N1**. Send one JSON object per line. LF submits the line and CR is discarded. The request limit is 1200 bytes excluding framing, the hardware RX ring is 2048 bytes, and the response limit is 4608 bytes before the newline. An idle interval keeps the current partial line. The JSON terminal and the M1/M2 bench interface are mutually exclusive. The ordinary M4 build uses JSON.

`bell_commands` accepts transport context and caller-owned request/response buffers. `bell_json` shares strict parsing with `bell_schedule`. `bell_schedule_load()` reads the profile context and schedule list. `bell_schedule_add()`, `bell_schedule_update()`, `bell_schedule_delete()` and `bell_schedule_clear()` stage and persist changes. Update also handles enable/disable. `bell_schedule_get()`, `bell_schedule_get_all()` and `bell_schedule_count()` provide copied values, a consistent snapshot and the current total. `bell_storage` serializes native NVS operations.

| Field | Representation and limits |
| --- | --- |
| ID and profile | Positive signed 32-bit integers. Schedule IDs are unique across profiles. The list contains up to 20 schedules total. |
| Name and enabled | Name occupies up to 24 UTF-8 bytes plus the terminator. Defaults are `"Bell"` and `true`. |
| Weekly | A 7-bit mask in RAM. JSON `days` uses 0 for Sunday through 6 for Saturday. The stored and returned array is sorted with duplicates removed. |
| Dated | Up to 10 distinct Gregorian dates (2000–2099). RAM stores `YYYYMMDD` integers. JSON `dates` uses `YYYY-MM-DD` strings in first-input order. |
| Time and duration | Hour and minute in RAM, `HH:MM` local time in JSON. Explicit duration from 1000 through 60000 ms for add. |
| NVS | `smartbell/list` is a string of up to 3500 JSON bytes. `smartbell/profiles` is a read-only string of up to 3000 JSON bytes with up to eight profiles. Neither value stores a binary C or C++ structure. |

Startup validates both keys before making the schedule list available. A fresh device uses active profile 1 in RAM. A legacy record without a profile belongs to profile 1, while a new record without a profile uses the stored active ID. Any successful change is already committed when its JSON reply is sent. A no-change update can reuse the existing stored value. An invalid collection blocks mutations and reports `Unable to load schedules from flash`. A failed write retains the published RAM snapshot. An uncertain write or failed commit blocks further mutations until restart. See [NVS format, backup and rollback](NVS_STORAGE_FORMAT.md).

## Build, flash and open the terminal

Use a spare classic ESP32 with 4 MB flash and disconnect the external bell load. The built table reserves NVS at **`0x9000` for `0x5000` bytes**. When using the original SmartBell, first verify a full backup and the original NVS geometry. Use the backup-derived spare test if the geometry is uncertain. [Backup and partition checks](NVS_STORAGE_FORMAT.md#back-up-the-original-device-before-flashing).

```sh
export IDF_TOOLS_PATH=/media/saroj/soft/espressif
source /media/saroj/soft/espressif/esp-idf-v5.5.4/export.sh
cd /media/saroj/soft/esp/Starting/electronic_bell/firmware
idf.py --version
idf.py --no-hints build
PORT=/dev/ttyUSB0
idf.py -p "$PORT" flash
python -m serial.tools.miniterm --echo --eol LF "$PORT" 115200
```

Use the test board's actual serial port and close any other app using it before you flash or monitor. `--echo` shows what you type. Paste one JSON line, then press **Enter**. Use **Ctrl+]** to exit. Press EN/reset once with the terminal open to capture startup.

Check that the M0 banner shows v5.5.4 and a positive heap count, followed by the M1 through M4 markers. Check the existing RTC diagnostics and these logs on a fresh spare, ignoring timestamps.

```text
I (...) STORAGE: NVS initialized
I (...) SCHEDULE: Loaded 0 schedules, active profile 1
I (...) UART_JSON: UART0 ready at 115200 baud. Send one JSON object followed by LF.
```

## Weekly and dated schedules

Run the first section on a fresh or empty spare. IDs 11 and 12 are example IDs. A board with test data already present may return a duplicate. On the original device, choose unused IDs and leave the clear test to the spare.

| Send | Expect |
| --- | --- |
| `{"cmd":"GET_SCHEDULES"}` | `{"status":"success","cmd":"GET_SCHEDULES","message":"Schedules loaded from ESP32 memory","active_profile_id":1,"profile_id":1,"count":0,"schedules":[]}` |
| `{"cmd":"ADD_SCHEDULE","id":11,"name":"First bell","type":"WEEKLY","days":[5,1,3,1],"time":"09:00","duration":3000}` | `{"status":"success","cmd":"ADD_SCHEDULE","message":"Schedule 11 added and saved to flash","id":11}` |
| `{"cmd":"GET_SCHEDULES","all":true}` | `{"status":"success","cmd":"GET_SCHEDULES","message":"Schedules loaded from ESP32 memory","active_profile_id":1,"count":1,"schedules":[{"id":11,"profile_id":1,"name":"First bell","type":"WEEKLY","days":[1,3,5],"time":"09:00","duration":3000,"enabled":true}]}` |
| `{"cmd":"ADD_SCHEDULE","id":12,"type":"DATES","dates":["2028-02-29","2026-12-15","2028-02-29"],"time":"13:30","duration":1000}` | `{"status":"success","cmd":"ADD_SCHEDULE","message":"Schedule 12 added and saved to flash","id":12}` |
| `{"cmd":"UPDATE_SCHEDULE","id":11,"time":"09:05","enabled":false}` | `{"status":"success","cmd":"UPDATE_SCHEDULE","message":"Schedule 11 updated and saved to flash","id":11}` |
| `{"cmd":"GET_SCHEDULES","profile_id":1}` | `{"status":"success","cmd":"GET_SCHEDULES","message":"Schedules loaded from ESP32 memory","active_profile_id":1,"profile_id":1,"count":2,"schedules":[{"id":11,"profile_id":1,"name":"First bell","type":"WEEKLY","days":[1,3,5],"time":"09:05","duration":3000,"enabled":false},{"id":12,"profile_id":1,"name":"Bell","type":"DATES","dates":["2028-02-29","2026-12-15"],"time":"13:30","duration":1000,"enabled":true}]}` |

1. Press EN/reset. Check `Loaded 2 schedules, active profile 1`, then repeat the last request and compare the full reply.
2. Exit the terminal, remove USB power and any other ESP32 supply, then reconnect power. Reopen the same terminal and repeat the last request. Check that ID 11 remains disabled. Leave the RTC backup battery installed.
3. Send `{"cmd":"UPDATE_SCHEDULE","id":11,"enabled":true}`. Expect `{"status":"success","cmd":"UPDATE_SCHEDULE","message":"Schedule 11 updated and saved to flash","id":11}`. Query and confirm the field is `true`.
4. Send `{"cmd":"DELETE_SCHEDULE","id":11}`. Expect `{"status":"success","cmd":"DELETE_SCHEDULE","message":"Schedule 11 deleted from flash","id":11}`. Reset again and verify only ID 12 remains.
5. On the spare, send `{"cmd":"CLEAR_SCHEDULES","confirm":true}`. Expect `{"status":"success","cmd":"CLEAR_SCHEDULES","message":"All schedules deleted from flash"}`. Reset and check for an empty list. Clear applies to every profile.

Storage should log a commit for each changed list. Repeating the same valid update should return the same reply without a new commit log. If a power cut interrupts an acknowledgment, reconnect and query the list before sending the command again.

## Error and profile checks

Run duplicate and invalid-update checks while ID 11 still exists. Confirm that the list is identical before and after errors and the relay stays idle.

| Send | Expect |
| --- | --- |
| `{"cmd":"ADD_SCHEDULE","id":11,"type":"WEEKLY","days":[1],"time":"09:00","duration":3000}` | `{"status":"error","cmd":"ADD_SCHEDULE","message":"Schedule ID already exists","id":11}` |
| `{"cmd":"UPDATE_SCHEDULE","id":11,"time":"24:00"}` | `{"status":"error","cmd":"UPDATE_SCHEDULE","message":"time must be HH:MM (24-hour format)","id":11}` |
| `{"cmd":"UPDATE_SCHEDULE","id":11,"type":"DATES","dates":["2027-02-29"]}` | `{"status":"error","cmd":"UPDATE_SCHEDULE","message":"dates must be valid YYYY-MM-DD values (2000..2099)","id":11}` |
| `{"cmd":"UPDATE_SCHEDULE","id":11,"enabled":1}` | `{"status":"error","cmd":"UPDATE_SCHEDULE","message":"enabled must be true or false","id":11}` |
| `{"cmd":"UPDATE_SCHEDULE","id":11,"profile_id":99}` | `{"status":"error","cmd":"UPDATE_SCHEDULE","message":"Target profile does not exist","id":11}` on a spare without profile 99. |
| `{"cmd":"GET_SCHEDULES","profile_id":99}` | `{"status":"error","cmd":"GET_SCHEDULES","message":"Profile not found","id":99}` on that spare. |
| `{"cmd":"CLEAR_SCHEDULES","confirm":false}` | `{"status":"error","cmd":"CLEAR_SCHEDULES","message":"Use confirm:true to erase all schedules"}` |

On a spare holding a compatible Arduino NVS copy, compare `GET_SCHEDULES` with `all:true` against the backed-up Arduino export. If the copy's active ID is 2, an unfiltered request must report `active_profile_id:2` and `profile_id:2`. A request with `profile_id:1` should still return Default's original schedules. Test a new schedule with an unused ID and an omitted `profile_id` and check that it belongs to the stored active profile.

## M0–M3 regression checks

1. **M0** — Reset twice. Check the startup banner, environment version and positive heap. Check for unexpected resets.
2. **M1** — Check that the LED and relay remain idle on startup. Send `{"cmd":"TEST_BELL","duration":3000}` and expect `{"status":"success","cmd":"TEST_BELL","message":"Manual LED test started"}`. Verify that both outputs return to idle in about three seconds. During a second test ring, send `{"cmd":"STOP_BELL"}` and expect `{"status":"success","cmd":"STOP_BELL","message":"Bell stopped and pending rings cleared"}`. Verify that the outputs stop promptly.
3. **M2** — Send `{"cmd":"GET_TIME"}` twice, a few seconds apart. With a valid RTC expect a response like `{"status":"success","cmd":"GET_TIME","rtc_ready":true,"datetime":"2026-12-15T11:27:02"}` with advancing local time. If a time set is needed, send `{"cmd":"SYNC_RTC","datetime":"2026-12-15T11:27:02"}` with the actual current local time in that same format, then verify with `GET_TIME`. The sync success message is `DS3231 RTC synchronized to supplied local date/time`. A missing or untrusted RTC returns `{"status":"error","cmd":"GET_TIME","rtc_ready":false,"datetime":null}`. Schedule commands can run with the RTC unavailable.
4. **M3** — Type `{"cmd":` and pause without pressing Enter. Complete it with `"GET_TIME"}` and press Enter. Expect one reply. Send several lines quickly and check one complete JSON response per line. Send `{` and then a valid command to confirm malformed input recovery.
5. **M4 guard** — On the spare, add an enabled dated schedule for a few minutes ahead of the current RTC time. Verify that the exact due minute passes with the outputs idle. Automatic ringing begins in M5.

## Deferred functionality

M4 stores schedules and their profile associations. Automatic ringing is M5. Profile creation, updates, deletion and activation are M6. Holiday/vacation handling, BLE, pairing security and Flutter integration are deferred. The M4 build does not establish compatibility with the original device's particular partition map or BLE bonds. Physical restart, power-cycle and relay checks still require the test board.
