# SmartBell V1.8 Arduino firmware analysis

M0 baseline for the supplied, hardware-tested Arduino firmware. The executable statements, constants and serializers in `reference_arduino/` define the migration behavior. The supplied instructions and comments provide context. The Flutter project and the original device's flash image were outside this source snapshot.

## Reference inventory and responsibilities

| Reference files | Responsibility |
| --- | --- |
| `ESP32_Smart_Bell_V1_8.ino` | Owns DS3231 instance, readiness flag and live schedule array. Initializes devices and dispatches the loop. |
| `BellConfig.h` | Pin assignments, shared globals, limits, schedule type and record layout. |
| `BellScheduler.cpp`, `BellScheduler.h` | Matches the wall clock, queues and times rings, drives LED/relay/buzzer, and handles rule changes. |
| `BellCommands.cpp`, `BellCommands.h` | UART line reader and shared JSON dispatch for the RTC, manual bell and schedules. |
| `BellStorage.cpp`, `BellStorage.h` | Shared date/time conversion, schedule validation/serialization and schedule persistence. |
| `BellProfiles.cpp`, `BellProfiles.h` | Profile model, validation, active-profile predicate, serialization and persistence. |
| `BellHolidays.cpp`, `BellHolidays.h` | Holiday/vacation model, global date suppression, validation, serialization and persistence. |
| `BellManagement.cpp`, `BellManagement.h` | Profile and holiday command dispatch, staged mutations and scheduler notifications. |
| `BellBLE.cpp`, `BellBLE.h` | Bluedroid GATT server, advertising, authenticated write queue, multipart transport and bond removal. |
| `BellSecurity.cpp`, `BellSecurity.h` | PIN validation, boot and recovery state, NVS staging and commit, BLE-only security replies and deferred restart. |
| `README.md`, `JSON_COMMANDS.txt`, `SECURITY_TEST_COMMANDS.txt` | Arduino setup and test procedures, example JSON and BLE pairing/recovery walkthroughs. |

All 21 files were reviewed (one sketch, nine headers, eight C++ sources and three reference documents).

## Dependencies and board

| Dependency | Use |
| --- | --- |
| Arduino-ESP32 core 3.3.4 per reference README | Classic ESP32 Dev Module / ESP32-WROOM-32. Arduino `String`, `Serial`, `millis()`, `delay()`, GPIO and `ESP.restart()`. |
| Core `Wire` | DS3231 I²C bus on GPIO21/22. |
| Adafruit RTClib | `RTC_DS3231` probe, power-loss check, read/adjust and `DateTime` validity/calendar calculations. The snapshot pins no RTClib version. |
| ArduinoJson v7 per README | JSON parsing, type validation and responses in both transports, plus serialized NVS records. The snapshot pins no v7 patch release. |
| Core `Preferences` | Standard ESP32 NVS for timetables and PIN state. |
| Core `BLEDevice`, `BLEServer`, `BLEUtils`, `BLE2902`, `BLESecurity` | Bluedroid-backed GATT, peer ATT MTU, pairing, scan response and notification subscription. App compilation requires `CONFIG_BLUEDROID_ENABLED`. |
| ESP-IDF GAP APIs, FreeRTOS queue, standard C/C++ headers | Query/remove bonds, move RX callbacks onto the main loop, and handle bounded buffers and formatting. |

See [hardware configuration](HARDWARE_CONFIGURATION.md) for the wiring, logic levels and setup defaults. The app configures GPIO2 (LED), GPIO16 (relay), GPIO23 (buzzer), GPIO21/22 (I²C) and GPIO4 (PIN recovery). UART0 uses the board/core defaults at 115200 baud.

## Setup and loop order

1. Start Serial at 115200, wait 500 ms, configure LED/relay/buzzer outputs and drive them LOW/HIGH/LOW. Call `Wire.begin(21, 22)`.
2. Probe the DS3231. On probe failure, print the error and remain in a `delay(1000)` loop. This stops setup before storage, button, scheduler, BLE and UART command dispatch.
3. Set `rtcReady = !rtc.lostPower() && rtc.now().isValid()`. If false after a successful probe, log the synchronization warning and continue boot.
4. Load profiles first, then holidays, then schedules. Log status/counts and selected profile. Initialize security and the physical input, initialize scheduler state, start BLE, and print Serial usage hints.
5. Each `loop()` drains UART commands, ticks the scheduler, ticks BLE, and finally ticks security (including deferred restart and recovery input polling).

## RTC and ringing behavior

- The DS3231 holds local wall time. There is no network time source, time zone offset, UTC conversion or daylight saving policy in the sketch. Dates use a numeric `YYYYMMDD` key in RAM and `YYYY-MM-DD` in JSON. The validator accepts Gregorian dates in 2000–2099, including leap days. Weekly days use `dayOfTheWeek()`, Sunday 0 through Saturday 6.
- `GET_TIME` reads the RTC even when `rtcReady` is false. It replies with a formatted timestamp and the flag. A valid `SYNC_RTC` writes the supplied local timestamp, sets `rtcReady=true` without a readback, clears pending schedules and recalculates same-minute suppression. Readiness is checked during startup and set on sync, with no continuous check of the oscillator-stop flag or `DateTime::isValid()`.
- With a ready RTC, the scheduler checks roughly every 250 ms. A schedule qualifies when enabled, assigned to the enabled active profile, allowed by holiday rules, matching hour/minute and matching its weekday mask or dates. Matching is minute-wide. There is no missed-minute replay.
- When queued, `pending=true` and `lastRingDate=today` are set together, so repeat polls ordinarily queue a schedule once per date. The runtime flags are kept in RAM. Pending records are scanned in array order, and the first eligible entry rings even if its original minute has passed. At dequeue, the scheduler rechecks schedule/profile enablement, RTC readiness and holidays using the then-current date. It has no pending expiry or clock-hour/date matcher at dequeue, so pending events can carry into a later minute or day.
- A ring is timed with `millis()` without a blocking delay. Start drives LED HIGH, relay LOW and buzzer HIGH. Stop drives LOW/HIGH/LOW. Durations are 1000–60000 ms inclusive, subject to loop service latency. Scheduled rings run one at a time with at least 500 ms since the previous stop. `TEST_BELL` uses the same outputs and bypasses the gap, clock, profile and holiday tests, provided no bell is active. `STOP_BELL` stops either kind and clears pending flags while leaving `lastRingDate` as it was.
- Startup with a ready RTC and `SYNC_RTC` clear all pending flags, set `lastRingDate` to today for currently matching entries, and reset it to zero for other entries. Adding or updating a schedule performs the equivalent marking for that schedule only. These operations leave an existing ring active. Same-minute marking prevents an immediate surprise ring at startup or after these changes.
- A real active-profile switch, any successful holiday mutation, schedule deletion or clearing schedules stops any active **scheduled** ring, clears all pending flags and updates same-minute suppression. The extra suppression pass marks all date/weekday matches at the current hour/minute, even disabled or otherwise suppressed entries. A manual ring continues. These recalculations can reset prior marks for other minutes, so `lastRingDate` is a runtime guard rather than a permanent ring history.

## Profiles, holidays and persistence

- Up to 20 schedules total across up to eight profiles (including Default ID 1). Only the selected enabled profile rings. A new schedule with no `profile_id` uses the active profile, while stored legacy schedules use Default ID 1. Listing defaults to the active profile and can show another profile or all profiles. Stored schedule references are accepted without checking profile existence during load. An orphan record can appear in the all-schedules view and cannot qualify for ringing.
- Default cannot be deleted. An enabled profile is required for selection. An active profile cannot be disabled or deleted, and a profile with any attached schedule cannot be deleted. An inactive profile, including Default when inactive, may be disabled. `SET_ACTIVE_PROFILE` persists even when selecting the current profile again, but calls the scheduler only on an actual switch.
- Up to 20 combined `HOLIDAY`/`VACATION` entries apply globally across profiles. A holiday matches any of its 1–10 unique exact dates. A vacation matches an inclusive start/end interval. Disabled records are skipped, any enabled match suffices, and an overlapping match never permits a scheduled ring. Each `DATES` schedule supports up to ten unique dates. Save budgets are 3500 bytes each for schedules and holidays, and 3000 for profiles. These budgets can be reached before the record ceilings.
- Command handlers copy candidate data, validate it and save the complete affected collection before changing RAM. See [NVS storage format](NVS_STORAGE_FORMAT.md) for exact keys, types, failure and legacy-loading behavior. See [command protocol](COMMAND_PROTOCOL.md) for all 21 commands, validation precedence, GATT permissions and the multipart contract.

## BLE security and PIN lifecycle

`SmartBell-01` advertises the service with scan response enabled and local ATT MTU 247. Its sketch uses numeric static passkey pairing with display-only capability, bonding, MITM, LE Secure Connections and a 16-byte key. Protected GATT writes/reads require encrypted MITM access. The app additionally gates command consumption and notification on connection plus successful authentication with the MITM bit. A connect or disconnect callback clears the auth flag, and the security-request callback accepts requests. Bonded reconnect, phone pairing prompts, app subscription and cached GATT behavior require hardware testing.

- `bellSecurityBegin()` configures the active-low input even if security storage fails. Missing or invalid active PIN initializes `123456`. The legacy default PIN with no change flag requires a change. Stored `needchg` otherwise controls the gate. While gated, authenticated BLE allows `GET_TIME`, `GET_SECURITY_STATUS` and `CHANGE_PIN`. UART continues to accept the ordinary JSON commands. Security commands are routed only by BLE. There is no PIN attempt counter in the command handler.
- `CHANGE_PIN` verifies both PIN strings and the current active PIN, stages the new PIN and clears `needchg`, then queues a restart for 6000 ms from staging. During the countdown only `@NEXT` is processed, allowing the acknowledgment to finish if it was multipart. The sketch omits credentials from its responses and hides the request body in the Serial log. The installed Arduino core's `BLESecurity::setPassKey()` can print the PIN at Debug level and the default passkey at Warn level when those logs are enabled.
- A press sampled continuously LOW for at least **10050 ms** attempts to stage `123456` with `needchg=true` and queues a restart after 400 ms. Any sampled release resets the measurement. The 50 ms allowance is included in the threshold, with no independent debounce state machine. A failed storage attempt is logged once per hold. A pending restart prevents polling another press. With the button held across a reboot, the new boot starts a new hold measurement.
- When the deadline is reached the loop logs the restart, flushes UART, delays another 100 ms and calls `ESP.restart()`. Scheduler logic runs through the countdown. There is no explicit `stopAllBells()` before restart.
- On restart, BLE initializes its stack, enumerates and requests deletion of all bonds, then polls every 50 ms for up to 5000 ms for the table to become empty. Only a successful purge allows the staged PIN to be committed and advertising to start. If security storage is unavailable, a nonzero pending PIN is invalid, bond clearing fails, or the commit fails, BLE stays unavailable for that boot. Security recovery changes the PIN/bond state, with no schedule/profile/holiday write or RTC adjustment.

## Timing, concurrency and watchdog

- The sketch uses a cooperative loop for RTC I/O, scheduling, UART dispatch, BLE JSON dispatch and PIN logic. BLE writes arrive on stack callbacks and use a nonblocking send into a four-entry FreeRTOS queue. The loop processes at most one queued write per tick. The GATT write path keeps JSON parsing, I²C and app NVS writes out of the callback. Connection and authentication state are single shared `volatile` flags. Transfer and queue cleanup occurs after the loop observes a disconnect, then advertising restarts after at least 300 ms. State is global, with no separate per-peer transport buffers.
- Scheduler time checks are 250 ms and diagnostic RTC logging is normally every 5000 ms while ready. The BLE input/output idle limits are 30000/120000 ms and are checked with `>` against elapsed milliseconds. Timing comparisons use unsigned elapsed times, except the signed `millis() - rebootAtMs` deadline comparison. A busy UART, I²C, NVS save or Serial logging can delay loop service and lengthen a ring or restart delay. The loop drains UART before serving the other ticks.
- The sketch contains no explicit task watchdog setup or feed. For context, the installed Arduino 3.3.4 classic ESP32 DIO SDK configuration shows an 8192-byte Arduino loop stack on core 1 and a 5 s panic-enabled task watchdog with the CPU0 idle task checked. The core starts with its optional loop-task watchdog disabled, and the sketch never opts in. These are installed core defaults and may depend on the original board/build options. Recheck task stack requirements and watchdog behavior as modules migrate.

## Documentation and source differences

| Reference statement | Source behavior |
| --- | --- |
| README, security test instructions, comments, and startup log name GPIO25 for PIN recovery. | `PAIR_RESET_PIN` is **4**. Both GPIO reads and `GET_SECURITY_STATUS.reset_gpio` use the constant. The GPIO25 log is stale. |
| Recovery documentation says 10 seconds. | The poll threshold is **10050 ms** before staging, then a 400 ms restart deadline and Serial flush plus 100 ms delay. |
| README and tests describe manual/LED ringing. | `TEST_BELL` and scheduled rings also drive the active-low relay and active-high buzzer. The actual success message is still `Manual LED test started`. |
| README suggests MTU 247 for short replies and describes the PIN reply as usually fitting. | Output has its own 100-byte ceiling at MTU 247. A 73-byte `CHANGE_PIN` success fits at ATT MTU 76 or higher and uses multipart below that. |
| README describes a required change while on the initial/recovered default PIN. | The application gate uses persisted `needchg`, initialized on default first use and set by recovery. It is not recomputed from the active PIN on every request. |
| README says the PIN is never printed in Serial Monitor. | The sketch hides PIN contents in its own logs. The core debug-level setting also matters because the dependency has passkey logging. |
| `JSON_COMMANDS.txt` is labeled V1.7 and gives a curated command walkthrough. | The V1.8 source includes additional schedule CRUD examples to account for, BLE security commands and transport error frames. |
| The command header calls BLE a future consumer. | `BellBLE.cpp` dispatches regular BLE commands to the shared handler now. |
| The README verification paragraph reports no then-completed compile/physical test. | The project owner identifies this supplied copy as working and hardware-tested. M0 analyzes the files and builds the new IDF image. Runtime checks of M0 and the client are pending. |
