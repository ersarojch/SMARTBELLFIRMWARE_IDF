# SmartBell M12 reliability report

**16 December 2026 · M11 firmware baseline.** M12 ran 122 of 123 automated checks. **119 PASS, 3 FAIL, 1 SKIPPED.** Nine thousand simulated record changes, 1,000 multipart exchanges and the 32-day scheduler run completed successfully. The three failures concern two NVS load paths and a simulated output shutdown fault. Temporary fixes passed the affected suites. The deployment decision remains **on hold** pending review of the production corrections and physical acceptance.

## Environment

- Ubuntu host with Python 3.10.12, GCC 11.4.0 for host checks, CMake 3.22.1 and Ninja 1.10.1. Production builds used the installed ESP-IDF v5.5.4, Xtensa GCC 14.2.0 and the classic `esp32` target.
- The ESP-IDF app descriptor reports version `M11`. Git history was unavailable in the workspace. File checksums were used to verify the baseline and preserve existing edits.
- The active configuration uses Bluedroid in BLE-only mode, UART0 at 115200, the bench scheduler, and app-command serial output. The LED uses GPIO2 active high, the relay uses GPIO16 active low, the DS3231 uses SDA21 and SCL22, and the active-low recovery switch uses GPIO4 with a 10,000 ms hold setting. [Recorded configuration](../firmware/sdkconfig).
- Arduino V1.8 in `reference_arduino/` supplied the firmware behavior and storage reference. The app contract was also checked against the pinned Flutter source checkout. The source was inspected without rebuilding or changing the installed app. [Arduino analysis](ARDUINO_FIRMWARE_ANALYSIS.md), [reviewed Flutter revision](https://github.com/ersarojch/SMARTBELLAPP/tree/fd20eb14e05c73f465ef1f7d0fe61791d9bf8914).

## Production build

| Build | Outcome | Compiler warnings | `smartbell.bin` |
| --- | --- | ---: | ---: |
| Baseline before test changes | PASS | 0 | 639,536 B |
| Normal production rebuild | PASS | 0 | 639,536 B |
| Clean production-only copy under `/tmp` | PASS | 0 | 639,536 B |

The factory app partition is 1,048,576 B, with 409,040 B free (39%). Its offset is `0x10000`. NVS remains at `0x9000` with size `0x5000`. The baseline and normal post-test binary have SHA-256 `dee31428b9d294b3ec2c76a39c70f49e743931362b898d46b3b5aa1441743ab0`. The clean build's differing bytes were confined to the build timestamp, ELF fingerprint and image-integrity fields. Production source, CMake, SDK settings, partition table, the 21 Arduino reference files and the Flutter checkout all passed their before-and-after checksum checks.

The clean copy contained the production project and generated build files. Its CMake setup and link map showed only production and SDK inputs. Tests and tools are at the repository root. The original `cd firmware`, `idf.py build` and manual `idf.py flash monitor` workflow remains available. This run performed no physical flash, NVS operation, RTC update, pairing change or relay action. [Partition table](../firmware/partitions.csv), [test and build guide](M12_AUTOMATED_TEST_GUIDE.md).

## Automated results

| Coverage | PASS | FAIL | SKIPPED |
| --- | ---: | ---: | ---: |
| Native RTC and I²C with DS3231 mocks | 7 | 0 | 0 |
| Native bell output with GPIO and timer mocks | 5 | 1 | 0 |
| JSON commands, schedules, profiles, holidays and simulated NVS | 18 | 2 | 0 |
| Native UART receive and framing | 4 | 0 | 0 |
| Native scheduler under simulated time | 19 | 0 | 0 |
| BLE multipart and mocked GATT sessions | 8 | 0 | 0 |
| PIN, NVS and mocked recovery runtime | 27 | 0 | 0 |
| GCC static analyzer on production C | 21 | 0 | 0 |
| Test tools with files, pipes and pseudo-terminals | 8 | 0 | 0 |
| Arduino, ESP-IDF and Flutter contract comparisons | 2 | 0 | 0 |
| LeakSanitizer runtime | 0 | 0 | 1 |
| **Total** | **119** | **3** | **1** |

The full host run took 56.0 seconds including compilation. **SIMULATED** applies to 91 production behavior checks using host stubs and virtual inputs. The software tools ran against local fixtures. **NOT VERIFIED** applies to every physical test, including Android radio and bonding behavior, electrical timing, real NVS persistence and endurance. Hardware-verified tests in this run total zero. The generated report lists every executed or skipped case. [Per-case results](../tests/results/m12-host.md), [machine-readable results](../tests/results/m12-host.json), [hardware checklist](M12_HARDWARE_CHECKLIST.md).

### Stress and scheduler timing

| Workload | Result | Host execution |
| --- | --- | ---: |
| Calendar conversions for every date in 2000–2099 | 36,525 checked, with additional BCD, oscillator-stop, I²C faults and verified RTC writes | 0.028 s for the RTC suite |
| Deterministic JSON, seed `123456789` | 10,000 parsed, 7,465 accepted and 2,535 correctly rejected | 0.537 s combined with storage stress |
| Simulated NVS mutations | 3,000 schedule, 3,000 profile and 3,000 holiday operations, plus 10 stored-plan reloads | Included above |
| Calendar scheduler | 11,059,200 RTC samples in 32 virtual days. All 42 expected rings occurred in order | 13.519 s |
| Multipart RX and TX | 1,000 exchanges up to 3,500 request bytes and 12,000 response bytes | 0.581 s |
| Mocked BLE reconnects | 100 connections and 200 expected rejections of unauthenticated operations | 0.009 s |

The calendar run produced zero missing, duplicate, unexpected or out-of-order events. Its maximum first-ring delay was 125 ms after the simulated minute boundary with the polling phase deliberately offset. This checks minute matching and dispatch under virtual time. Physical DS3231 accuracy, task jitter and electrical edge timing still need measurement.

The scheduler cases also exercised weekday and date matching, leap-day and year rollover, simultaneous rings and the 500 ms gap, manual and automatic interactions, RTC loss and recovery, clock changes, plan changes during evaluation, and restart in a matching minute. Missed events follow the current no-catch-up behavior. Periodic automatic dispatch is eligible only with a valid RTC, a loaded plan, an enabled schedule in the active profile and no enabled closure for the date. The host verifies minute suppression and deduplication within the tested process and restart scenarios. [Native scheduler tests](../tests/simulation/bell_scheduler_host_test.c), [existing scheduler rules](M5_AUTOMATIC_SCHEDULER_TEST.md).

## Code and resource review

| Area | Verified in source or simulation |
| --- | --- |
| Startup and GPIO | Application initialization validates pin assignments and initializes output to inactive levels before service startup. Initialization failure stops dependent startup. RTC failure leaves the manual command path available. A single independent one-shot times the relay. Mocked start errors, concurrent starts and stale callbacks were exercised. [Application startup](../firmware/main/main.c), [output source](../firmware/components/bell_output/bell_output.c). |
| I²C and RTC | The bus serializes transactions and limits the DS3231 transaction to 50 ms. The driver validates BCD and oscillator state, derives weekdays from the calendar and validates readback before accepting a write. The app and both firmware versions use `SYNC_RTC`. `SET_TIME` is rejected as unknown. [RTC test cases](../tests/unit/rtc_i2c_test.c), [command protocol](COMMAND_PROTOCOL.md). |
| UART and JSON | The single RX owner uses bounded LF framing, a 2,048-byte UART RX buffer, a 1,200-byte JSON request limit and a 4,608-byte reply limit. The parser validates format, finite numeric ranges, duplicate fields and nesting. Tests cover partial and consecutive frames, CRLF, overflow, UART idle timeout, malformed input and recovery. [UART tests](../tests/integration/uart_transport_test.c), [command and storage tests](../tests/integration/bell_commands_host_test.c). |
| Shared timetable and NVS | Profiles, schedules and holidays share the timetable mutex and acquire the NVS lock under it. Plan-change observers run after timetable unlock. Mutations stage bounded copies and publish successful commits. Simulated type, read, write and commit failures include ambiguous storage state. Two loaders misclassify a key that disappears during a read. [NVS format](NVS_STORAGE_FORMAT.md), [findings below](#findings-and-proposed-corrections). |
| BLE and security | GATT callbacks validate the current session and copy bounded work items into a static queue. A worker handles JSON, BLE assembly and TX. Authentication gates the RX, protected TX reads and notification subscription. Mock tests cover disconnect and subscription changes, GATT/worker races and PIN/recovery restart states. [GATT session tests](../tests/regression/bell_ble_session_host_test.c), [security runtime tests](../tests/unit/security_runtime_test.c). |

### Memory

- The link map uses 93,708 B of DRAM and 102,075 B of IRAM. BLE transfer state occupies 15,648 B, with an additional 1,040 B of static RX queue slots (four). Schedule and holiday serialization buffers are 3,506 B each. The profile buffer is 3,006 B. UART also has static bounded request and reply buffers. These figures describe reserved or linked memory.
- The ACK and JSON stress exercised 317,061 tracked cJSON allocations, with 45 simultaneous blocks at peak and zero outstanding at each completed request and at the end. AddressSanitizer and UndefinedBehaviorSanitizer ran without a sanitizer-reported defect. LeakSanitizer was skipped because its runtime failed under ptrace in this environment. Allocation accounting covers the instrumented cJSON paths.
- A separate Xtensa `-fstack-usage` pass compiled all 21 production translation units. Measured individual frames include 592 B for `print_reply`, 560 B for BLE `read_attribute`, 480 B for `bell_json_parse`, and 320 B each for the BLE worker and writer. Individual frames exclude call-chain totals and interrupts.
- Device free heap, minimum free heap, largest free block, per-task high-water marks and fragmentation are **NOT VERIFIED**. Record current free heap at comparable workload points and any low-water/high-water samples emitted by a hardware diagnostic run. Quiet serial output can limit those samples. [Hardware memory checklist](M12_HARDWARE_CHECKLIST.md#endurance-and-memory).

### FreeRTOS and watchdogs

| Execution context | Allocation and behavior |
| --- | --- |
| App main / UART | 3,584 B configured stack. The main context owns UART reception after startup. UART processing blocks on driver events and has a 32-event driver queue. |
| Scheduler | One static 4,096 B task at priority 4. A 50 ms loop checks deadlines with RTC polling every 250 ms. Time sampling is outside the timetable lock. A due event is rechecked before dispatch, with the ring itself timed by the independent output driver. |
| BLE worker | One static 5,120 B task at priority 4. Idle receives block on the four-slot queue. Session events invalidate stale work. Waiting for local notification completion is bounded to one second. A missing completion can delay further notifications until a late completion or a new connection. |
| PIN monitor and Bluedroid | The static PIN monitor uses 3,584 B at priority 3 and samples at 20 ms. Deferred restart and bounded bond-removal handling preserve the BLE callback path. Bluedroid BTC and BTU are configured for 4,096 B and 4,352 B. |

Scheduler I²C reads occur before lock-protected eligibility checks. Shared table mutations retain their lock while persisting a change. That serialization can delay evaluation during a slow NVS operation. The host scheduler tests exercise concurrent plan changes with mock storage. Worst-case flash latency and timing on the target remain unmeasured. The ESP-IDF task watchdog is configured for both idle tasks with a five-second timeout and task watchdog panic disabled. The interrupt watchdog checks both cores at 300 ms. Target watchdog behavior and recovery from unexpected reboots still require observation. [Watchdog and stack settings](../firmware/sdkconfig), [scheduler source](../firmware/components/bell_scheduler/bell_scheduler.c).

### BLE and Arduino compatibility

Native firmware and Arduino expose the same 21 command names. The reviewed app uses 18 of them. Source checks compared `SmartBell-01`, all four UUIDs in wire order, and multipart controls. Mocked transactions checked short reads and replies, `@BEGIN`, `@END`, `@CANCEL`, `@START`, `@NEXT`, `@DATA` and `@DONE`, limits, sequencing, repeated ACKs, timeouts, blocked incomplete requests and UTF-8 chunk boundaries. With the preferred MTU of 247, the protocol caps ordinary TX data frames at 100 bytes. The suite also verifies the 20-byte frame boundary. [BLE framing and limits](COMMAND_PROTOCOL.md#ble-multipart-framing-and-bounds), [protocol source comparison](../tests/regression/check_protocol.py).

The current app requires notifications for multipart delivery. Short read fallback can reject a repeated byte-identical cached response. An interrupted mutation may have committed before its acknowledgment reached the app. At the minimum MTU two defined error controls are one byte larger than the 20-byte notification cap. The native port supports leading-zero pairing PINs. The original Arduino buzzer GPIO23 remains outside the native LED and relay output driver. [M11 compatibility matrix and limits](M11_FLUTTER_INTEGRATION_TEST.md).

## Findings and proposed corrections

No **CRITICAL** defect was identified by this run. The following failures occurred on the baseline. The proposed changes were applied only to a temporary copy. The candidate passed all 20 command and storage checks and all six output checks in the affected suites. [Minimal proposed patch](../tests/regression/m12-proposed-fixes.patch).

### HIGH · Unreadable profiles can select Default

In `bell_profiles_load()`, a read that returns `ESP_ERR_NVS_NOT_FOUND` can seed and commit Default ID 1. ESP-IDF v5.5.4 can return that value after detecting a CRC mismatch and removing an indexed variable-length NVS entry. In the test, the key was initially indexed and active profile 2 was stored. The failing read caused the loader to publish active ID 1 and commit once. This can change which timetable is eligible when other stored configuration still loads.

Reproduce with `python3 tools/run_all_tests.py --suite commands` and check `test_profile_key_disappears_during_read`. The proposed change distinguishes an initially absent key from an indexed key that disappears during the payload read. The regression expects an unavailable profile state and zero profile commits. This guard covers disappearance after a successful presence check. Recovery of a record already removed by the SDK before the presence check or on a subsequent boot remains outside the proposed fix. [Profile loader](../firmware/components/bell_profiles/bell_profiles.c#L248), [ESP-IDF NVS CRC handling](https://github.com/espressif/esp-idf/blob/v5.5.4/components/nvs_flash/src/nvs_page.cpp#L259), [fault regression](../tests/integration/bell_commands_host_test.c#L1087).

### MEDIUM · Unreadable schedule list can appear empty

In `load_list()`, the same SDK return value during a schedule payload read can publish a valid empty plan. The test started with an indexed legacy schedule list and observed a reported schedule count of zero. Bells can be missed, and a later schedule edit can commit a replacement list derived from an empty plan.

Reproduce with `python3 tools/run_all_tests.py --suite commands` and check `test_schedule_key_disappears_during_read`. Apply the same presence check and fail the load when an indexed key disappears. The regression expects a storage error, no published empty plan and zero schedule writes. The SDK limitation on previously discarded records applies here as well. [Schedule loader](../firmware/components/bell_schedule/bell_schedule.c#L85), [fault regression](../tests/integration/bell_commands_host_test.c#L1105).

### MEDIUM · A simulated relay-off error can leave an active output

In `ring_expired()`, a one-shot expiry calls `stop_locked()` once. If the inactive GPIO write fails, the mock relay remains energized with no timer armed. This test injects a transient API failure. The installed IDF GPIO driver normally reports an error only for an invalid output pin, which the firmware validates at build time. The test supplies no evidence of a transient failure on a correctly configured board.

Reproduce with `python3 tools/run_all_tests.py --suite output` and check `test_relay_inactive_after_transient_expiry_fault`. The tested patch retries the inactive write once if the output is still marked ringing. The regression confirms the mocked relay returns idle after the first write fails. A persistent GPIO or electrical failure remains outside this correction. [Output expiry handler](../firmware/components/bell_output/bell_output.c#L52), [fault regression](../tests/unit/bell_output_test.c#L209), [ESP-IDF GPIO implementation](https://github.com/espressif/esp-idf/blob/v5.5.4/components/esp_driver_gpio/src/gpio.c#L245).

## Readiness

The build and test isolation are verified. The unchanged firmware is suitable for controlled bench acceptance with the external bell load disconnected. Production acceptance requires the disposition of the profile and schedule corruption findings, and physical confirmation of app pairing and transfer recovery, RTC and relay timing, NVS persistence, PIN recovery and a sustained observation window. No 10-minute, 24-hour or 72-hour hardware window was observed during this run. [Hardware checklist](M12_HARDWARE_CHECKLIST.md), [commands to repeat software tests](M12_AUTOMATED_TEST_GUIDE.md).
