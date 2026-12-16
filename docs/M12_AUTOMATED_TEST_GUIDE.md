# M12 automated test guide

Run from the SmartBell repository root on Ubuntu. The host runner was verified with Python 3.10, a C17 compiler with POSIX threads, and the installed ESP-IDF v5.5.4 checkout for native headers and cJSON. Use GCC for the `-fanalyzer` pass. The Python tools use the standard library. They need no virtual environment, Flutter SDK, physical ESP32, or running serial monitor.

```sh
python3 tools/run_all_tests.py
```

The runner compiles the production C files against mocked hardware and SDK calls in a temporary directory. It reads the current `firmware/sdkconfig` for the board's GPIO and feature selections. On a fresh checkout, run `idf.py reconfigure` from `firmware/` using the installed SDK to generate that file before running the native suites. The runner discovers ESP-IDF from the current installation or `IDF_PATH`. Pass `--idf-path /path/to/esp-idf-v5.5.4` or set `CC` to select a different local toolchain path. The default runner enables AddressSanitizer and UndefinedBehaviorSanitizer when available and reports unavailable checks as skipped. `--sanitizers required` fails if either of those two sanitizers cannot run. LeakSanitizer has its own runtime check.

The scheduler suite enables the bench execution path in its temporary host build. Host tests capture diagnostic events for assertions. The runner leaves the production SDK configuration intact.

| Directory | Coverage |
| --- | --- |
| `tests/unit/` | DS3231 register and I²C fault tests, GPIO and timer output tests, PIN storage, mocked native security and recovery button handling |
| `tests/integration/` | Shared JSON commands, Arduino-format persistence, simulated NVS failures, UART framing, serial tool tests using Linux pseudo-terminals |
| `tests/simulation/` | Production scheduler under an accelerated calendar, clock changes, profile and holiday state, queued and manual output |
| `tests/regression/` | Actual BLE transfer and GATT code under a mocked link, command and app compatibility, proposed firmware fixes |
| `tests/fixtures/` | Shared mocks, synthetic logs, expected calendar events and the reviewed Flutter contract |

The runner continues independent suites after failures and returns exit code 1 when any case fails. The current firmware reproduces three documented fault cases. The JSON result includes each case, its outcome, any skip reason, run times and recorded metrics. [M12 findings and proposed corrections](M12_RELIABILITY_REPORT.md#findings-and-proposed-corrections).

## Repeat a suite and generate a report

```sh
python3 tools/run_all_tests.py --suite commands
python3 tools/run_all_tests.py --suite output
python3 tools/run_all_tests.py --sanitizers required --output tests/results/m12-host.json
python3 tools/generate_test_report.py tests/results/m12-host.json --output tests/results/m12-host.md
```

Use `--help` to see the other suite selectors. Without `--output`, the runner creates a timestamped file under `tests/results/`. The checked-in app fixture is verified on every full run. To also recheck the Dart source, set `SMARTBELL_FLUTTER_SOURCE` to a local read-only checkout of the reviewed revision before running the suite. That check performs source inspection. Successful Android delivery still requires the installed app and ESP32. [Reviewed Flutter revision](https://github.com/ersarojch/SMARTBELLAPP/tree/fd20eb14e05c73f465ef1f7d0fe61791d9bf8914).

```sh
SMARTBELL_FLUTTER_SOURCE=/tmp/smartbell-m11-app python3 tools/run_all_tests.py --suite protocol
```

## Read-only UART stress test

List serial ports without opening them.

```sh
python3 tools/uart_stress_test.py --list
```

For a live check, use a dedicated 3.3 V UART adapter. Connect its TX and RX to the ESP32 UART0 RX and TX respectively and connect ground. Physically isolate DTR and RTS from EN and GPIO0. Verify the wiring before asserting `--reset-lines-disconnected`. The common on-board USB bridge may drive reset or boot mode through DTR/RTS as soon as Linux opens the port. A software flag cannot prevent that initial transition. Use a captured log or existing log stream if the reset wiring cannot be verified. [Espressif ESP32 automatic bootloader wiring](https://docs.espressif.com/projects/esptool/en/latest/esp32/advanced-topics/boot-mode-selection.html#automatic-bootloader), [Serial port open behavior](https://pyserial.readthedocs.io/en/latest/pyserial_api.html#serial.Serial.open).

Close the current serial monitor, confirm the adapter's device path and substitute it if needed.

```sh
python3 tools/uart_stress_test.py --port /dev/ttyUSB1 --reset-lines-disconnected --iterations 40 --interval 0.25
```

The tool checks visible Linux process file descriptors for an existing owner before opening and requests an exclusive TTY after opening. The precheck depends on local process visibility. On a system that hides another user's processes, confirm ownership separately before the run. At 115200 baud the tool sends only `GET_TIME`, `GET_SCHEDULES`, `GET_PROFILES`, and `GET_HOLIDAYS`. It validates reply shape, records latency and malformed lines, and ends the run at the first timeout or disconnect to avoid associating a late reply with a later request. The timestamped JSON distinguishes application error replies, malformed frames and link loss. [UART command contract](COMMAND_PROTOCOL.md).

## Reliability monitoring

Analyze saved logs without serial access or run against an existing capture stream. Use a capture kept open by its original owner when working with the on-board USB bridge.

```sh
python3 tools/reliability_monitor.py --input path/to/capture.log
tail -n 0 -F capture.log | python3 tools/reliability_monitor.py --stdin --duration 72h
```

For direct passive observation on the verified adapter described above, select the port explicitly.

```sh
python3 tools/reliability_monitor.py --port /dev/ttyUSB1 --reset-lines-disconnected --duration 10m
```

Use `10m`, `1h`, `8h`, `24h`, `48h`, or `72h` for the planned live window. The tool writes a timestamped capture and JSON summary. It records the actual elapsed time and whether the live window completed. Offline input produces event counts and metrics only. Quiet app-command serial mode supplies fewer events, and a silent capture needs independent confirmation that both the device and the monitor stayed active. Review boot markers, unmatched bell starts and overlapping failure categories against the original capture before drawing conclusions. [Hardware observation checklist](M12_HARDWARE_CHECKLIST.md#endurance-and-memory).

The native build and manual flash workflow stays under `firmware/`. It uses the same commands whether the root `tests/` and `tools/` directories are present or absent. [Production build evidence](M12_RELIABILITY_REPORT.md#production-build).
