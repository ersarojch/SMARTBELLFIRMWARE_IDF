# SmartBell M5 automatic scheduler test

M0–M4 hardware acceptance was confirmed by the owner. M5 is a development build for a controlled bench. M5 hardware acceptance is pending.

## Arduino reference behavior

The main loop drains UART input before calling `schedulerTick()`. With `rtcReady` set, the scheduler reads the DS3231 about every 250 ms and logs the time every 5 seconds. This can run late when the main loop is busy. Arduino also reads the RTC at startup, after clock or timetable changes, and before dispatching a pending ring to check holidays.

Matching is by exact local hour and minute, irrespective of seconds. A weekly schedule uses bit 0 for Sunday through bit 6 for Saturday. A dated schedule matches one of its exact `YYYYMMDD` dates. The record must be enabled, assigned to the enabled active profile and outside any enabled holiday or inclusive vacation range.

Each positive schedule ID is unique across profiles. Enqueue marks that record's RAM-only `lastRingDate` and `pending` together. Pending records run in storage order, one at a time, with at least 500 ms after the previous bell ends. The delay also applies after a manual ring. Manual `TEST_BELL` can start during the gap and returns busy if either kind of ring is already active. Scheduled rings use their stored duration, 1000–60000 ms. A pending record may ring after its due minute or across midnight. A minute missed before enqueue is never scanned later.

Boot with a valid RTC, `SYNC_RTC`, and add/update suppress matches in the current minute. Add/update only clears the affected pending record and lets an active ring finish, even when the update disables that ring's schedule. Delete or clear applies the timetable-rule reset, which stops any automatic ring, preserves a manual ring, drops the entire pending list, and suppresses the current minute. A profile activation or holiday rule change uses the same reset. `STOP_BELL` stops both kinds and drops pending records while retaining their date marks.

Arduino qualifies RTC readiness at startup or after `SYNC_RTC`, so runtime communication failures and clock jumps can go undetected. Explicit clock and timetable resets also reset earlier date marks for other minutes, which can permit a repeat after a backward clock adjustment. Pending entries carry no original minute expiry. Execution history lives only in RAM. [Scheduler source](../reference_arduino/BellScheduler.cpp) · [Command hooks](../reference_arduino/BellCommands.cpp) · [Startup order](../reference_arduino/ESP32_Smart_Bell_V1_8.ino)

## Native M5 behavior

The default build leaves automatic ringing disabled. Enable `SMARTBELL_SCHEDULER_BENCH` explicitly for a spare ESP32 with controlled test schedules. This mode keeps the normal JSON console and is mutually exclusive with the earlier M1/M2 text bench console. Startup requires a valid M4 schedule snapshot and active profile. A read-only NVS lookup blocks the scheduler if `smartbell/holidays` exists, including an empty or wrong-type entry, or if the lookup fails. The check preserves the stored value. Full holiday eligibility belongs to M7.

| Setting | Value |
| --- | --- |
| Scheduler task | One statically allocated FreeRTOS worker, priority 4, 4096-byte stack |
| Task cadence | 50 ms with tick-based periodic timing and rebasing after an overrun |
| Steady-state RTC sampling | Nominally every 250 ms. A completed schedule edit or `SYNC_RTC` can take a separate sample to mark the current minute. |
| Output timing | Existing M1 one-shot timer controls the ring duration. Automatic dispatch waits at least 500 ms after the end is observed and starts on a validated RTC sample. Allow roughly 500–800 ms from outputs going idle in a quiet bench test. |
| Diagnostics | Logs setup, state changes, matches, dispatch, errors and the minimum free task stack at startup and once per minute. The stack figure is measured on the device. |

The worker parks when stopped and is reused when started again. It can run with the serial terminal closed. RTC reads and schedule commits happen outside the scheduler mutex. The mutex protects pending state, snapshot use, and short output start/stop decisions. The command writer marks schedule edits and clock writes in progress, and the worker discards any RTC read that overlaps one of these changes. Records are copied from M4 under its lock. The scheduler holds no pointers to internal schedule records and writes no execution markers to NVS. [ESP-IDF FreeRTOS task timing and stack metrics](https://docs.espressif.com/projects/esp-idf/en/v5.5.4/esp32/api-reference/system/freertos_idf.html) · [ESP Timer](https://docs.espressif.com/projects/esp-idf/en/v5.5.4/esp32/api-reference/system/esp_timer.html)

- **Matching and queueing.** Weekly and dated matching use the same local hour/minute, calendar and weekday rules as Arduino. Only enabled records in the validated, enabled active profile qualify. A matching ID can have one pending ring, dispatched in storage order. Pending entries can run after the due minute while the clock remains valid and continuous. Missed minutes receive no catch-up. `TEST_BELL` bypasses the gap if the output is idle. `STOP_BELL` clears already-queued rings and stops either kind.
- **Duplicate prevention.** M5 remembers the latest queued local minute for each schedule ID in RAM. The same occurrence or an earlier wall minute for that ID is suppressed after a rewind, including after `SYNC_RTC`. An edit to a later eligible minute can still ring, and recurring schedules can ring on the next eligible day. Compared with Arduino resetting date marks on clock and rule changes, the retained marker may also suppress an earlier occurrence that did not run if the clock had previously been set far ahead. Delete or clear discards the removed IDs' history, so reused IDs start fresh.
- **Edits and restart.** Add/update cancels that ID's pending request and skips the current minute for that ID. It leaves an ongoing ring to its timer. Delete or clear drops pending requests and stops an automatic ring while preserving a manual ring. The first valid RTC sample after boot or scheduler start skips the current matching minute. This is a startup rule, with RAM history lost on reset or power loss.
- **RTC faults and clock changes.** An unreadable or invalid clock drops pending requests and lets an active ring finish through the M1 timer. The first valid minute after recovery is skipped, then normal matching resumes. `SYNC_RTC` clears pending requests, suppresses the current minute and lets an active ring finish. An out-of-band jump is detected by a backward sample or an advance that differs from monotonic elapsed time by more than two seconds. It similarly clears pending requests and skips the new current minute. Manual ringing remains available in every RTC state.
- **Hardware scope.** M5 drives the existing GPIO2 LED and GPIO16 relay through M1. GPIO23 buzzer support remains part of full hardware parity. Full profile commands are M6. Holidays and vacations are M7. BLE, PIN and Flutter integration remain deferred.

## Enable and flash the bench image

Use a spare classic ESP32 with the external bell load disconnected and its RTC connected. Use only controlled schedules on that device. The original unit should stay on its deployed firmware. If using a backup-derived image for profile checks, verify the original partition geometry and the backup first. [NVS storage and backup](NVS_STORAGE_FORMAT.md#back-up-the-original-device-before-flashing)

```sh
export IDF_TOOLS_PATH=/media/saroj/soft/espressif
source /media/saroj/soft/espressif/esp-idf-v5.5.4/export.sh
cd /media/saroj/soft/esp/Starting/electronic_bell/firmware
idf.py --version
idf.py -B build-m5-bench -D SDKCONFIG=sdkconfig.m5-bench menuconfig
```

Under **SmartBell**, leave **Enable SmartBell UART bench commands** off and enable **Enable SmartBell automatic scheduler for bench testing**. Save and exit. Using a separate build folder and configuration leaves the default build available. Close other serial apps and substitute the spare board's port below.

```sh
idf.py -B build-m5-bench -D SDKCONFIG=sdkconfig.m5-bench --no-hints build
PORT=/dev/ttyUSB0
idf.py -B build-m5-bench -D SDKCONFIG=sdkconfig.m5-bench -p "$PORT" flash
python -m serial.tools.miniterm --echo --eol LF "$PORT" 115200
```

Press **EN/reset** with the terminal open. Expect the M0–M5 banners, RTC and schedule load diagnostics, and these lines when the bench prerequisites pass. `--echo` shows what you type. Submit each JSON line with **Enter** and exit miniterm with **Ctrl+]**.

```text
I (...) SCHEDULER: Initialized in automatic scheduler bench mode
I (...) SCHEDULER: Started: RTC poll 250 ms, output gap at least 500 ms
I (...) UART_JSON: UART0 ready at 115200 baud. Send one JSON object followed by LF.
```

If you see `Automatic scheduler disabled in this build`, check the bench option and the build folder used for flashing. If you see `Bench scheduler blocked: smartbell/holidays exists`, use a fresh spare. Leave the holiday data intact.

## Hardware acceptance

The examples set the spare's RTC to controlled test times. Restore the spare's correct local time using `SYNC_RTC` after testing. Start with an empty or controlled list and unused IDs. Use `GET_SCHEDULES` to confirm the intended active profile. The two example additions omit `profile_id` so they use that profile. **2026-12-15 is a Tuesday** (weekly bit 2).

1. **Matching and queue order.** Add the records below in that order, then send the clock command. At 09:00 expect `Schedule matched: ID=501` and `ID=502`, followed by automatic ring 501 for three seconds, at least a half second idle, then ring 502 for two seconds. Confirm the LED and relay return to inactive. Wait until 09:01 and check that neither occurrence repeats. Try `TEST_BELL` during an active automatic ring and check for `Bell is already ringing`. Try the same command once the outputs are idle.

   ```json
   {"cmd":"ADD_SCHEDULE","id":501,"name":"Weekly bench","type":"WEEKLY","days":[2],"time":"09:00","duration":3000}
   {"cmd":"ADD_SCHEDULE","id":502,"name":"Dated bench","type":"DATES","dates":["2026-12-15","2026-12-17"],"time":"09:00","duration":2000}
   {"cmd":"SYNC_RTC","datetime":"2026-12-15T08:59:50"}
   ```

2. **Boot and clock changes.** Set the test clock to `2026-12-15T09:00:20` and press **EN/reset** within that minute. Verify the schedules reload and the relay stays idle. After an actual automatic ring in one boot, use `SYNC_RTC` to move to ten seconds before that occurrence. Confirm that crossing its minute a second time leaves the output idle. To test missed events, set the clock beyond a due minute and verify that it passes without replay.
3. **Manual overlap and stop.** Move both records to 09:02 using the first two commands below. Run the next two commands close together. At 09:02 the schedules should queue while the manual 15-second ring continues. Let it finish and verify queued rings run in order after the gap. For the stop case, repeat with a fresh later time, then send `STOP_BELL` after both match logs while the manual ring is still active. The output should stop immediately and stay idle through the rest of that minute.

   ```json
   {"cmd":"UPDATE_SCHEDULE","id":501,"time":"09:02"}
   {"cmd":"UPDATE_SCHEDULE","id":502,"time":"09:02"}
   {"cmd":"SYNC_RTC","datetime":"2026-12-15T09:01:50"}
   {"cmd":"TEST_BELL","duration":15000}
   ```

4. **Edits and persistence.** At a fresh due time with two rings queued, disable the second using `{"cmd":"UPDATE_SCHEDULE","id":502,"enabled":false}`. Its pending ring should disappear. Disabling the first during its active ring lets that ring finish. In a separate run, delete one while an automatic ring is active and verify the Arduino timetable reset stops the automatic output and clears pending rings. Repeat the delete during a manual ring and verify the manual ring continues. Query `{"cmd":"GET_SCHEDULES","all":true}` after reset or power cycle to confirm the changes persisted.
5. **RTC readiness and standalone operation.** With bench power off, disconnect the RTC for a startup test. Verify the scheduler reports RTC unavailable, `GET_TIME` reports `rtc_ready:false` and `datetime:null`, and manual `TEST_BELL` still works. Reconnect with power off and repeat with a valid RTC. To test standalone operation, schedule a fresh time several minutes ahead, close miniterm, and run on a standalone USB supply. Power up before the due minute and watch the outputs at the scheduled time. If you have a switchable RTC bench fixture, also interrupt RTC availability during a ring and verify the M1 timer still turns it off.
6. **Profile and holiday guards.** On a bench image with valid stored profile IDs and no holiday key, add one schedule to the active profile and another to an inactive profile for the same time. Only the active profile should ring. On a separate, verified NVS copy containing `smartbell/holidays`, the bench scheduler must refuse to start and manual JSON commands must remain available. Automatic ringing should also stay disabled in the default build even with valid RTC and schedules.

## M0–M4 regression checks

- Reset and confirm the M0 version and heap banner and the M1–M5 milestone lines.
- Verify an idle startup, a three-second `TEST_BELL`, busy rejection, and immediate `STOP_BELL` on the LED and relay.
- Verify that `GET_TIME` advances between reads and that a valid `SYNC_RTC` is reflected by a subsequent read. Check invalid RTC reporting and recovery.
- Verify the M3 line protocol by splitting one JSON request across a pause, sending several requests quickly, and recovering from a malformed line.
- On the spare, verify that the M4 schedule CRUD commands retain their replies and that a successful edit survives power removal. Remove the M5 test schedules or flash the default image after testing. [M4 command and persistence checklist](M4_STORAGE_SCHEDULE_TEST.md)

From `firmware/`, `bash tests/run_command_tests.sh` runs both the M3/M4 command regression suite and the M5 scheduler simulation. The simulation uses controlled RTC snapshots, a virtual monotonic clock, and stubbed NVS and output hardware. It covers weekday and date matching, leap-day rollover, queue order, start/stop, duplicate suppression, edit and read overlap, an invalid or unavailable RTC, and the holiday startup guard.
