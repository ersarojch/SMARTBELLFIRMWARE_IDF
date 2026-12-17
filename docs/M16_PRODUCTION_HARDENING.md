# SmartBell M16 production firmware hardening

M16 uses the working M14 firmware at `77261f7` on branch `dev` as its baseline. Both modes build with ESP-IDF v5.5.4 for classic `esp32`. M15 is deferred. Hardware acceptance of M16 is pending. [Security review](M16_SECURITY_REVIEW.md), [hardware acceptance](M16_HARDWARE_ACCEPTANCE.md).

## Select and build a mode

Activate the installed SDK from the repository root.

```sh
export IDF_TOOLS_PATH=/media/saroj/soft/espressif
source /media/saroj/soft/espressif/esp-idf-v5.5.4/export.sh
cd firmware
```

Use **SmartBell Configuration → Development Configuration → Firmware build mode** in menuconfig. Development is the default. Use separate SDK configurations to keep the current bench settings available.

| Behavior | Development | Production |
| --- | --- | --- |
| Application UART | JSON at 115200 baud or the mutually exclusive legacy bench console | UART JSON and the legacy bench console are excluded from compilation and linking. The ESP-IDF console and ROM flashing remain available. |
| Logging | Startup report, optional app command names and recovery-button events, and optional resource diagnostics | Warning and error diagnostics. The Production preset sets both SDK application log limits and bootloader verbosity to Warning. |
| Scheduler | Enabled with the saved bench selection. The legacy UART bench console disables it. | Included through the existing mode choice. It still requires a valid RTC, a usable timetable, an eligible profile and holiday data. |
| App and board | Authenticated BLE, DS3231, timed output, physical recovery and MAC-derived identity | The same services and security workflow |

Build Development using a copy of the saved settings.

```sh
dev_dir="$PWD/build-m16-development"
mkdir -p "$dev_dir"
test -f "$dev_dir/sdkconfig" || cp sdkconfig "$dev_dir/sdkconfig"
idf.py -B "$dev_dir" -D "SDKCONFIG=$dev_dir/sdkconfig" build size
```

Build a fresh Production image from the versioned defaults and the Production preset. This starts with the menu defaults for hardware and labels. The current board uses GPIO2 for the active-high LED, GPIO16 for the active-low relay, GPIO21/22 for the RTC and GPIO4 for the active-low recovery button with a 10-second hold.

```sh
prod_dir="$PWD/build-m16-production"
mkdir -p "$prod_dir"
idf.py -B "$prod_dir" -D "SDKCONFIG=$prod_dir/sdkconfig" \
    -D "SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.defaults.production" build size
```

To carry over a board's existing labels, pin assignments or factory provisioning setting, use a separate copy of its saved configuration. In the menu select **Production**, set **Component config → Log → Log Level → Default log verbosity** to **Warning** and **Maximum log verbosity** to **Same as default**, then set **Bootloader config → Log → Bootloader log verbosity** to **Warning**.

```sh
board_prod_dir="$PWD/build-m16-production-board"
mkdir -p "$board_prod_dir"
test -f "$board_prod_dir/sdkconfig" || cp sdkconfig "$board_prod_dir/sdkconfig"
idf.py -B "$board_prod_dir" -D "SDKCONFIG=$board_prod_dir/sdkconfig" menuconfig
idf.py -B "$board_prod_dir" -D "SDKCONFIG=$board_prod_dir/sdkconfig" build size
```

Selecting Production alone caps ordinary app logs when `app_main` starts. The SDK and bootloader selections also remove Info messages during earlier initialization. A board receiving an app-only update keeps the bootloader already on flash. [Mode settings](M13_CONFIGURATION_REFERENCE.md), [ESP-IDF logging levels](https://docs.espressif.com/projects/esp-idf/en/v5.5.4/esp32/api-reference/system/log.html).

## Verified corrections

| Problem observed on M14 | M16 correction and result |
| --- | --- |
| An injected transient GPIO-off failure after timer expiry left the mocked relay energized with no timer armed. A transient failure also caused an immediate manual stop to fail. | `stop_locked()` retries inactive output writes once. Simulated expiry and manual stop now return both outputs to idle after the injected fault. Start ordering, duration bounds and busy rejection retain their behavior. |
| ESP-IDF can report `NVS_NOT_FOUND` when an indexed profile string becomes unreadable during its payload check. The baseline then committed a new Default. | Check the index first. A disappearance during read blocks the profile store for that boot. No replacement profile is written and no active profile is published. |
| A disappearing schedule string was published as a valid empty plan. A subsequent edit could replace the underlying plan. | Require a successful read of an indexed schedule string. An indexed key that disappears leaves schedules unavailable and blocks writes for that boot. The holiday loader already had this guard. |
| Injecting BLE worker creation failure after successful stack initialization left Bluedroid and its controller enabled. | Reuse the synchronous stack cleanup on worker creation failure. The regression verified both layers were released before the error returned and that advertising stayed down. The successful BLE connection and pairing paths retain their behavior. |
| A custom SDK configuration could enable Bluetooth traces or UART core dumps containing private data. | Both modes reject those options at compile time. The application continues to log sanitized command names and error information. |

The load guards protect keys the firmware can still see indexed. A record already discarded by NVS before the application looks it up can appear absent. Storage that has no surviving evidence of a prior record still needs backup-based recovery if data was lost. Schedule, profile and holiday edits retain their no-change checks, and NVS compares stored values before writing identical data. M16 uses the existing formats and introduces no storage migration. [M12 fault findings](M12_RELIABILITY_REPORT.md#findings-and-proposed-corrections), [ESP-IDF NVS behavior](https://docs.espressif.com/projects/esp-idf/en/release-v5.5/esp32/api-reference/storage/nvs_flash.html).

| Firmware file | Change |
| --- | --- |
| [Firmware version setting](../firmware/components/bell_config/project_include.cmake) | Uses the Product Information version in the application image descriptor. The default is `M16`. |
| [main.c](../firmware/main/main.c) | Restricts date/time startup details and BLE heap output to Development. Both modes still probe the RTC and log initialization failures. |
| [Kconfig.projbuild](../firmware/components/bell_config/Kconfig.projbuild) | Explains Production's UART boundary and the SDK logging preset in the existing mode choice. |
| [bell_gpio_config.c](../firmware/components/bell_config/bell_gpio_config.c) | Rejects combinations of Production with Development facilities and sensitive SDK diagnostic outputs. |
| [sdkconfig.defaults.production](../firmware/sdkconfig.defaults.production) | Adds a separate Production build preset. |
| [bell_output.c](../firmware/components/bell_output/bell_output.c) | Retries a failed inactive GPIO write once within the stop operation. |
| [bell_profiles.c](../firmware/components/bell_profiles/bell_profiles.c), [bell_schedule.c](../firmware/components/bell_schedule/bell_schedule.c) | Keep indexed but unreadable data from being treated as an empty plan or a missing profile store. |
| [bell_ble.c](../firmware/components/bell_ble/bell_ble.c) | Releases the stack and controller on worker creation failure by using the existing initialization cleanup. |

## Startup, relay and RTC

The output driver preloads inactive GPIO levels before enabling output, arms its independent one-shot before energizing either signal, and accepts ring durations from 1,000 to 60,000 ms. A timer creation failure leaves the pins inactive. A timer start failure leaves an inactive bell idle. Invalid durations and requests during an active ring are rejected. The one-shot completes an active ring even if RTC reads fail or a phone disconnects. A failed output initialization prevents dependent startup.

The DS3231 uses address `0x68`, 100 kHz and a 50 ms timeout per transaction with the saved configuration. The driver checks calendar fields and oscillator-stop status, retains the I²C device handle across communication failures, and resumes when it can read valid time. An unverified RTC write keeps time unusable until a verified synchronization. Missing or invalid time clears automatic work while manual ringing stays available through an enabled transport. The scheduler logs failure-state transitions. A hard bus timeout can still produce repeated SDK driver errors at the bounded poll rate.

Failed NVS or unusable schedule, profile or holiday storage blocks automatic scheduling. Ordinary BLE startup remains gated on valid security storage and successful initialization. The app neither writes RTC time automatically during startup nor reboots the board to recover a failed RTC read. Reset, brownout and flash power-loss behavior still need physical acceptance. Firmware-controlled GPIO levels start in application initialization. Persistent output faults and boot or hang behavior require hardware that keeps the bell load de-energized. [ESP32 GPIO guidance](https://docs.espressif.com/projects/esp-idf/en/v5.5.4/esp32/api-reference/peripherals/gpio.html), [ESP timer dispatch](https://docs.espressif.com/projects/esp-idf/en/v5.5.4/esp32/api-reference/system/esp_timer.html).

## Resources and watchdogs

| Context | Stack | Priority and work |
| --- | ---: | --- |
| Main and Development UART | 3,584 B | ESP-IDF main task. Development UART waits on a 32-event queue, uses a 2,048-byte driver RX buffer and owns the bounded request and reply buffers. Production returns from `app_main` after initialization. |
| Scheduler | 4,096 B | Priority 4. 50 ms task period and 250 ms healthy RTC sample interval. Late cycles yield and rebase. The RTC call stays outside the scheduler mutex. |
| BLE worker | 5,120 B | Priority 4. Four RX slots, 25 ms worker wait and a one-second notification completion deadline. GATT callbacks copy bounded bytes and leave JSON and flash work to the worker. |
| PIN monitor | 3,584 B | Priority 3. 20 ms button sampling. The deferred restart and boot bond-removal waits retain their existing bounds. |
| ESP timer and Bluedroid | 3,584 B timer task, 4,096 B BTC and 4,352 B BTU | SDK tasks retain their configured priorities and dispatch. Bell-off uses the timer task. |

The scheduler can acquire the timetable and output locks during evaluation. Mutation hooks run outside the timetable lock. The timetable owns live and candidate collections and serializes their NVS operations. Slow flash writes can delay evaluation. BLE critical sections cover session bookkeeping and queue operations. RTC work takes the RTC mutex before the I²C mutex. Full NVS and shared timetable latency remain hardware measurements.

Native `-fstack-usage` covered 22 Development and 21 Production translation units. The largest individual frames in both modes included `print_reply` at 592 B, the BLE TX read handler at 560 B, JSON parsing at 480 B and the BLE worker at 320 B. These are compiler frame estimates. Total call chains, task minimum free stack and heap fragmentation need target measurement. Static queues, the fixed transfer arrays and storage scratch buffers are reused. Requests are bounded at 1,200 UART bytes or 3,500 BLE bytes, with JSON nesting capped at ten. Timetables still cap at 20 schedules, 8 profiles and 20 holiday or vacation records. The three list commands allocate one bounded snapshot each and release it after constructing JSON. The host measured zero outstanding cJSON allocations at the end of stress testing.

The ESP-IDF interrupt watchdog checks both cores at 300 ms. The SDK starts the task watchdog with a five-second timeout and both idle tasks subscribed. Task watchdog panic is disabled in the saved configuration, so its normal timeout diagnostic is not a guaranteed restart. The bootloader watchdog is enabled at 9,000 ms. Stack-overflow canaries and brownout detection are enabled. M16 leaves watchdog initialization and feeds to the SDK and does not change task stack allocations. [ESP-IDF v5.5.4 watchdog configuration](https://docs.espressif.com/projects/esp-idf/en/v5.5.4/esp32/api-reference/system/wdts.html).

## Build and test evidence

| Build | App bytes | Static DRAM | Static IRAM | Compiler warnings |
| --- | ---: | ---: | ---: | ---: |
| M14 Development baseline | 642,944 | 93,668 B | 102,075 B | 0 |
| M14 Production baseline with its SDK Info defaults | 627,488 | 87,852 B | 98,331 B | 0 |
| M16 Development | 643,040 | 93,668 B | 102,075 B | 0 |
| M16 Production with Warning defaults | 619,664 | 87,852 B | 98,191 B | 0 |

All builds fit the 1,048,576-byte app partition. M16 leaves 405,536 bytes free in Development and 428,912 bytes in Production. The generated partition table is byte-identical to M14. Production built from a firmware-only source copy with the existing board settings and from the versioned defaults. ESP-IDF registered the same 66 components in both modes. Production registers the UART component as a source-free dependency and still provides the SDK console. Build inputs and linked symbols confirm that the application UART receiver and legacy test console are excluded. The shared command processor, RTC, scheduler, output, BLE security and identity symbols are linked. The Arduino reference and reviewed Flutter source matched their original checksums.

| Test set | Result |
| --- | --- |
| M14 baseline host suite, before firmware edits | 159 PASSED, 3 FAILED, 1 SKIPPED. The relay-off and two NVS failures reproduced. The new BLE worker fault also reproduced separately against the baseline source. |
| M16 Development host suite | 170 PASSED, 0 FAILED, 1 SKIPPED |
| M16 Production host suite | 170 PASSED, 0 FAILED, 1 SKIPPED |
| Alternate LED and relay polarity on host output tests | 7 PASSED, 0 FAILED, 1 SKIPPED |
| Native build mode, linked symbols and partition checks | PASSED |
| Isolated Development build with the legacy bench console | PASSED, 626,320 bytes and zero compiler warnings. The bench entry point linked with UART JSON and automatic scheduling excluded. |
| Physical relay, Android pairing on M16, real NVS power loss and watchdog tests | NOT VERIFIED |

AddressSanitizer, UndefinedBehaviorSanitizer and GCC's static analyzer ran. LeakSanitizer was skipped because it could not run under ptrace. The simulated workloads covered 36,525 RTC dates, 10,000 JSON parses, 9,000 timetable mutations, 1,000 multipart exchanges and 100 BLE reconnects with 200 expected rejections of unauthenticated ATT operations. The 32-day accelerated scheduler produced 42 expected rings in order, with no missing or duplicate rings. These measurements use simulated time and peripherals. Device throughput, relay edges and Android radio behavior remain unverified for M16.

From the repository root, `tools/run_all_tests.py --sdkconfig` selects the isolated configuration and `tests/regression/check_build_modes.py` checks the two actual builds. The host runner exercises development UART logic in isolation even when the supplied SDK configuration is Production. The native build check verifies its exclusion from the Production image.

```sh
python3 tools/run_all_tests.py --sdkconfig firmware/build-m16-development/sdkconfig --sanitizers required
python3 tools/run_all_tests.py --sdkconfig firmware/build-m16-production/sdkconfig --sanitizers required
python3 tests/regression/check_build_modes.py firmware/build-m16-development firmware/build-m16-production
```

The Flutter source comparison runs when `SMARTBELL_FLUTTER_SOURCE` points to the reviewed checkout. The run used the existing checkout in `/tmp/smartbell-m11-app`. Neither the test runner nor this build requires flashing. [M12 test architecture](M12_AUTOMATED_TEST_GUIDE.md), [physical acceptance](M16_HARDWARE_ACCEPTANCE.md).
