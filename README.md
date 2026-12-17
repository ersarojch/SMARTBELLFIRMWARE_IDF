# SmartBell – ESP32 Electronic Bell Controller

SmartBell runs school and institutional bell timetables on a classic ESP32. Staff use the companion Flutter app over Bluetooth Low Energy (BLE) to set the clock, manage schedules, and ring the bell manually. A DS3231 supplies local time, and the ESP32 stores the timetable in flash. Once configured, automatic ringing works without a phone, Wi-Fi, or internet connection.

## Table of contents

- [Project overview](#project-overview)
- [Key features](#key-features)
- [System architecture](#system-architecture)
- [Hardware requirements](#hardware-requirements)
- [GPIO pin configuration](#gpio-pin-configuration)
- [Software requirements](#software-requirements)
- [Repository structure](#repository-structure)
- [Getting started](#getting-started)
- [Menuconfig configuration](#menuconfig-configuration)
- [BLE communication](#ble-communication)
- [Mobile application integration](#mobile-application-integration)
- [Security](#security)
- [Data persistence](#data-persistence)
- [Testing](#testing)
- [Troubleshooting](#troubleshooting)
- [Documentation index](#documentation-index)
- [Development roadmap](#development-roadmap)
- [Version information](#version-information)
- [License](#license)

## Project overview

The firmware is intended for staff who operate a bell timetable, technicians who install and service the controller, and developers who integrate the mobile app. The ESP32 evaluates the timetable against the DS3231 clock and drives a relay and indicator LED. A phone provides BLE setup and management, while the controller handles ringing locally.

This repository contains the native ESP-IDF project under `firmware/` and the original Arduino V1.8 source under `reference_arduino/`. The Flutter app is maintained separately. [SmartBell Flutter app](https://github.com/ersarojch/SMARTBELLAPP)

## Key features

| Feature | Behavior |
| --- | --- |
| Automatic ringing | Weekly schedules and explicit dates, with up to 20 bell schedules across all profiles. |
| Schedule profiles | Up to eight profiles. The scheduler considers the schedules of the effective profile. |
| Timed profile selection (M24) | Selects an existing profile for a local RTC date/time period and restores the saved default afterward. Up to 32 activation periods by default. |
| Holidays and vacations | Up to 20 shared records. Enabled holidays and inclusive vacation ranges suppress automatic ringing across profiles. |
| RTC synchronization | Reads and validates the DS3231 clock. The app can set local date and time and confirm it by reading back the clock. |
| Manual bell control | Starts or stops a timed relay and LED pulse. Accepted durations are 1,000–60,000 ms. Manual ringing remains available during holidays and vacations. |
| BLE security | Authenticated encrypted pairing and bonding, mandatory initial PIN change, saved pairing PIN, and physical PIN recovery. |
| Persistent storage | Saves profiles, defaults, bell schedules, holidays, vacations, and timed activations in NVS. |
| Device identification | Derives a device ID and an automatic advertising name from the ESP32 factory MAC. Use the BLE peer identifier to distinguish devices with matching name suffixes. |
| Build modes | Development provides a UART JSON console and bench diagnostics. Production uses authenticated BLE for management and includes the automatic scheduler. |

## System architecture

```mermaid
flowchart LR
    app["SmartBell Flutter app"]
    console["Development UART console"]
    button["Physical PIN recovery button"]
    rtc["DS3231 RTC"]
    relay["Relay driver and bell"]
    led["Bell indicator LED"]

    subgraph device["ESP32 SmartBell firmware"]
        ble["Bluedroid BLE GATT"]
        security["Pairing and PIN lifecycle"]
        commands["Shared JSON command processor"]
        timetable["Profiles, schedules, holidays and vacations"]
        periods["M24 profile activation periods"]
        scheduler["Automatic bell scheduler"]
        output["Bell output and one-shot timer"]
        storage["NVS storage"]

        ble <-->|JSON requests and replies| commands
        ble <-->|Link authentication| security
        commands <-->|Timetable reads and edits| timetable
        commands <-->|Activation management| periods
        timetable -->|Schedules and suppression rules| scheduler
        periods -->|Timed profile selection| scheduler
        scheduler -->|Eligible bell event| output
        commands -->|Manual ring or stop| output
        timetable <--> storage
        periods <--> storage
        security <--> storage
    end

    app <-->|Authenticated BLE| ble
    console <-->|UART JSON| commands
    button -->|Held for recovery| security
    commands <-->|Read and synchronize| rtc
    rtc -->|Validated local time| scheduler
    output --> relay
    output --> led
```

The scheduler uses its RTC sample to resolve the effective profile before evaluating eligible schedules. The output timer ends each pulse independently of the app connection.

## Hardware requirements

| Component | Description |
| --- | --- |
| Classic ESP32 development board | The project targets `esp32` and is configured for 4 MB of flash. Use a board with the selected GPIOs available. |
| DS3231 RTC module | Uses the I²C bus at 7-bit address `0x68`. Fit a compatible backup supply if the clock must retain time while the controller is off. |
| Relay driver and bell | The relay input must match the selected logic polarity. Use an interface suited to the actual bell load. |
| Indicator LED circuit | Indicates an output pulse and can be used for initial bench tests. |
| Momentary recovery button | The default input uses an internal pull-up and a normally open switch to ground. |
| USB data cable and USB–UART interface | Used for flashing and the serial console, commonly through the development board's integrated bridge. |
| Android phone with the companion app | Used for BLE onboarding and management. The controller can run the timetable independently once programmed. |

The repository documents the signal assignments and firmware behavior. Verify the peripheral supplies and relay load circuit for the specific hardware. Keep the bell load disconnected during initial startup and polarity tests, and verify that the I²C pull-ups use levels compatible with the ESP32. [DS3231 datasheet](https://www.analog.com/media/en/technical-documentation/data-sheets/DS3231.pdf)

## GPIO pin configuration

These GPIO numbers and polarities match the native Kconfig defaults and the saved board configuration in this checkout.

| Component | GPIO | Direction | Active state | Description |
| --- | --- | --- | --- | --- |
| Bell indicator LED | 2 | Output | HIGH during a ring | Firmware drives the pin LOW when inactive. GPIO2 is an ESP32 strapping pin. |
| Relay control | 16 | Output | LOW during a ring | Firmware drives the pin HIGH when inactive. Confirm GPIO16 is available on the module. |
| DS3231 SDA | 21 | Bidirectional, open drain | Bus idles HIGH through pull-up | I²C data. |
| DS3231 SCL | 22 | Clock output, open drain | Bus idles HIGH through pull-up | I²C clock at 100 kHz by default. |
| PIN recovery button | 4 | Input | LOW while pressed | Internal pull-up in the default polarity. The configured pin is reported by `GET_SECURITY_STATUS`. |
| UART0 TX | 1 | Output | UART, idles HIGH | Default UART0 transmit pin for flashing and serial monitoring. |
| UART0 RX | 3 | Input | UART, idles HIGH | Default UART0 receive pin. Console and Development JSON use 115200 baud. |

Change the application pins under **SmartBell Configuration → Hardware Configuration**. The pin checks reject overlaps, active UART pins, and GPIOs that are unavailable for the configured role. Check the module pinout when moving signals. Some earlier wiring notes refer to GPIO25 for recovery or GPIO23 for an Arduino buzzer. The native output driver uses the configured relay and LED, and the current native recovery pin is GPIO4 by default. [Hardware configuration notes](docs/HARDWARE_CONFIGURATION.md), [ESP32 GPIO reference](https://docs.espressif.com/projects/esp-idf/en/v5.5.4/esp32/api-reference/peripherals/gpio.html)

## Software requirements

| Requirement | Verified setup |
| --- | --- |
| ESP-IDF | v5.5.4 with the Espressif Xtensa toolchain, targeting classic `esp32`. |
| Python | ESP-IDF v5.5.4 requires Python 3.9 or newer. Firmware and host tools were verified with Python 3.10.12. Use the interpreter selected by the SDK environment for SDK commands. |
| Build tools | Git, CMake 3.16 or later, and Ninja, with the toolchain and Python packages installed by ESP-IDF. |
| Firmware libraries | ESP-IDF provides Bluedroid BLE, cJSON, FreeRTOS, NVS, and the native GPIO, I²C and UART drivers. |
| Host testing | A C compiler available as `cc` or selected through `CC`. The test runner uses host sanitizers when available. |
| Serial utilities | ESP-IDF Monitor or pySerial miniterm. The M24 Python tool uses pySerial, available in the verified SDK environment as version 3.5. |

## Repository structure

| Path | Contents |
| --- | --- |
| [firmware/](firmware/) | ESP-IDF CMake project, `sdkconfig.defaults`, Production preset, and the custom partition table. |
| [firmware/main/](firmware/main/) | Startup, component initialization, and the optional legacy UART bench console. |
| [firmware/components/](firmware/components/) | Native BLE and UART transports, shared JSON commands, RTC, timed output, scheduler, profiles, holidays, security, NVS, and optional M24 profile selection. |
| [docs/](docs/) | Protocol and hardware references, milestone records, build notes, and acceptance test procedures. |
| [reference_arduino/](reference_arduino/) | Original Arduino V1.8 firmware and historical command examples. |
| [tests/](tests/) | Host fixtures, unit and integration tests, accelerated scheduler simulations, and regression checks. |
| [tools/](tools/) | Host test runner, test report generator, serial tools, and M24 hardware test client. |

## Getting started

The commands below use Bash or Zsh on Linux. Substitute your SDK path and serial device as needed. The `dev` branch is the firmware development branch. The published snapshot at `abdbcd9` predates the local M24 additions and consolidated API reference. For M24 commands, use a checkout containing `firmware/components/bell_profile_scheduler/` and the corresponding test guide.

### Install or activate ESP-IDF

On Ubuntu or Debian, install the host prerequisites if they are missing. On other systems, use the packages listed in Espressif's setup guide. [ESP-IDF v5.5.4 toolchain setup](https://docs.espressif.com/projects/esp-idf/en/v5.5.4/esp32/get-started/linux-macos-setup.html)

```bash
sudo apt-get update
sudo apt-get install git wget flex bison gperf python3 python3-pip python3-venv \
  cmake ninja-build ccache libffi-dev libssl-dev dfu-util libusb-1.0-0
```

For a new SDK installation, clone the pinned tag and install the tools for classic ESP32.

```bash
mkdir -p "$HOME/esp"
git clone --branch v5.5.4 --recursive https://github.com/espressif/esp-idf.git \
  "$HOME/esp/esp-idf-v5.5.4"
(cd "$HOME/esp/esp-idf-v5.5.4" && ./install.sh esp32)
source "$HOME/esp/esp-idf-v5.5.4/export.sh"
idf.py --version
python --version
```

If you already have v5.5.4 installed, source that installation's `export.sh` in each new build shell. Set `IDF_TOOLS_PATH` first if your Espressif tools live outside the default location.

### Clone and configure SmartBell

```bash
git clone --branch dev https://github.com/ersarojch/SMARTBELLFIRMWARE_IDF.git
cd SMARTBELLFIRMWARE_IDF/firmware

idf.py -B build-dev -D "SDKCONFIG=$PWD/build-dev/sdkconfig" set-target esp32
idf.py -B build-dev -D "SDKCONFIG=$PWD/build-dev/sdkconfig" menuconfig
idf.py -B build-dev -D "SDKCONFIG=$PWD/build-dev/sdkconfig" build size
```

Run `set-target` when setting up a new build directory. It regenerates that build's configuration. The separate `SDKCONFIG` path keeps the repository's saved board settings available. Check the pin assignments and select **Development** for UART JSON testing. [ESP-IDF command reference](https://docs.espressif.com/projects/esp-idf/en/v5.5.4/esp32/api-guides/tools/idf-py.html)

To create a separate Production image using the preset, run this from `firmware/` with a fresh `build-production` directory.

```bash
idf.py -B build-production -D "SDKCONFIG=$PWD/build-production/sdkconfig" \
  -D "SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.defaults.production" build size
```

Use `menuconfig` with the same production build and config paths to carry over any board-specific pin assignments or product settings before rebuilding.

### Flash and monitor

Use the serial port assigned to your board. Back up the existing NVS data before updating an in-service SmartBell, especially when moving from a different partition table. [NVS backup procedure](docs/NVS_STORAGE_FORMAT.md#back-up-the-original-device-before-flashing)

For initial setup of a bench board, run the following from `firmware/`. This writes the bootloader, partition table, and application.

```bash
idf.py -B build-dev -D "SDKCONFIG=$PWD/build-dev/sdkconfig" \
  -p /dev/ttyUSB0 flash monitor
```

On a device already using the compatible SmartBell partition table, use `app-flash` for an application-only update.

```bash
idf.py -B build-dev -D "SDKCONFIG=$PWD/build-dev/sdkconfig" \
  -p /dev/ttyUSB0 app-flash monitor
```

To open the monitor independently, run the following. Exit with **Ctrl+]** before starting another serial client.

```bash
idf.py -B build-dev -D "SDKCONFIG=$PWD/build-dev/sdkconfig" \
  -p /dev/ttyUSB0 monitor
```

## Menuconfig configuration

Open **SmartBell Configuration** in `idf.py menuconfig`. The defaults below come from the firmware Kconfig. Saved settings can override them.

| Submenu | Configurable settings and fresh defaults |
| --- | --- |
| Product Information | Product name `SmartBell`, optional model and hardware revision, and firmware version `M16` unless ESP-IDF supplies the project version. |
| Hardware Configuration | GPIO2 active-HIGH LED, GPIO16 active-LOW relay, GPIO4 active-LOW recovery button, and RTC SDA/SCL on GPIO21/22. The bus defaults to 100 kHz with a 50 ms transaction timeout. 400 kHz is available for a suitable bus. |
| Device Identification | Automatic advertising names enabled, prefix `SmartBell`, device ID prefix `SB`, and fallback literal name `SmartBell-01` when automatic naming is disabled. |
| BLE Configuration | Advertising interval defaults to 20–40 ms. RX multipart idle timeout defaults to 30 seconds, with a 30–120 second selectable range. Preferred MTU 247 and the 120-second TX timeout are fixed. |
| Scheduler Configuration | RTC polling defaults to 250 ms. Select 50–1,000 ms in multiples of 50 ms, with the configured I²C transaction timeout no greater than the poll interval. |
| Profile Scheduling (M24) | Enabled by default when the bell scheduler is enabled. New-record capacity defaults to 32, selectable from 1–32. Transition logs default to on in Development. |
| Security Configuration | Factory pairing PIN is configurable as six digits. The public factory default is `123456`. Continuous recovery hold defaults to 10,000 ms, selectable from 1,000–60,000 ms, plus debounce. |
| Development Configuration | Defaults to Development mode, with UART JSON and automatic bench scheduling enabled. The legacy text console defaults to off. App-command-only serial output and resource diagnostics are on by default when their dependencies are met. |

| Mode | Management interfaces | Scheduler and diagnostics |
| --- | --- | --- |
| Development | Authenticated BLE and optional UART JSON at 115200 baud. The legacy UART text console is a separate, mutually exclusive test mode. | The automatic bench scheduler is enabled by default. Selecting the legacy UART console disables UART JSON and the bench scheduler. Clear **Show only app commands and recovery button events after startup** to see regular diagnostic logs. |
| Production | Authenticated BLE. The ESP-IDF serial monitor and flashing remain available. | Automatic scheduling is included. Application UART receivers and Development-only diagnostics are excluded. The Production preset sets build-time application and bootloader log verbosity to Warning. |

See the [configuration reference](docs/M13_CONFIGURATION_REFERENCE.md) and [Production build notes](docs/M16_PRODUCTION_HARDENING.md) for option dependencies and board-specific settings.

## BLE communication

SmartBell advertises the service UUID and supplies its complete name in the scan response. Automatic naming uses `SmartBell-<last six hexadecimal digits>` by default. The diagnostic device ID uses `SB-<12 hexadecimal digits>` from the factory MAC. Both prefixes are configurable. In legacy naming mode the default advertised name is `SmartBell-01`. Use the platform's BLE device identifier when reconnecting because a shortened name suffix can be shared by more than one board.

| Attribute | UUID | Role |
| --- | --- | --- |
| Service | `28a5d000-7caa-4c1f-9227-7a4e09bd0001` | Service discovery |
| Status characteristic | `28a5d000-7caa-4c1f-9227-7a4e09bd0002` | Public read of the compatibility text `SmartBell V1.8 Secure` |
| RX command characteristic | `28a5d000-7caa-4c1f-9227-7a4e09bd0003` | Protected write with response |
| TX response characteristic | `28a5d000-7caa-4c1f-9227-7a4e09bd0004` | Protected read and notifications |
| TX CCCD | `0x2902` | Enable or disable TX notifications |

The app sends UTF-8 JSON objects with a `cmd` field and reads replies from TX. Larger messages use the existing multipart protocol, and the client can read TX as a fallback. The local preferred MTU is 247. Use the negotiated MTU to size individual frames and wait for each response before sending another request.

```json
{"cmd":"GET_TIME"}
```

See the [SmartBell BLE API Reference](docs/SMARTBELL_BLE_API_REFERENCE.md) for the commands, response fields, fragmentation, authentication, and error handling.

## Mobile application integration

1. Open the SmartBell app and scan. Select the intended peripheral, then let the phone complete its native PIN pairing or authenticated reconnect.
2. On first use, enter the configured factory PIN and complete the app's mandatory change-PIN flow. Wait for the board to restart, then reconnect with the new PIN.
3. Verify the bell clock and synchronize it to the intended local time. Use the app to configure profiles, weekly or date-specific schedules, and holiday or vacation records.
4. Select the desired profile and verify a scheduled occurrence with the phone disconnected. After a reconnect, refresh the active profile and schedule views.

The installed app supports the existing profile and schedule commands. The M24 activation editor is future app integration work. Use Development UART or the M24 serial tool to manage timed periods with the current app. [Companion Flutter repository](https://github.com/ersarojch/SMARTBELLAPP), [M24 app integration guide](docs/M24_APP_INTEGRATION.md)

## Security

SmartBell uses BLE LE Secure Connections with MITM protection, authenticated encryption, and bonding. Management requests and the TX subscription require an authenticated link. While the initial PIN change is required, BLE allows `GET_TIME`, `GET_SECURITY_STATUS`, and `CHANGE_PIN`. PIN changes are staged in NVS and applied on reboot after the firmware revokes previous bonds.

For recovery with the default wiring, release the GPIO4 button first, then hold it to ground continuously for the configured time. With factory settings, hold for slightly over 10 seconds to include debounce. The device restarts, restores the build's factory PIN, revokes old bonds, and requires another PIN change. If the phone retains the old bond, forget SmartBell in Bluetooth settings and pair again. The timetable stays saved. [PIN recovery test](docs/M10_PIN_MANAGEMENT_TEST.md#physical-pin-recovery)

The default factory PIN is shared and provides limited protection during initial setup. Set a new user PIN during provisioning. Use Production mode for deployed controllers and reserve the Development UART console for a controlled bench. The current builds use standard NVS storage, and the reviewed Production preset leaves Secure Boot and flash encryption off. The proposed M15 pairing window and timed lockout are deferred. [M16 security review](docs/M16_SECURITY_REVIEW.md)

## Data persistence

| Data | Reboot and power-loss behavior |
| --- | --- |
| Bell schedules, profiles, saved default, holidays, vacations, and timed periods | Committed changes survive in the `smartbell` NVS namespace. The timed scheduler recomputes the effective profile from the RTC after each boot. |
| Pairing PIN, mandatory-change state, and BLE bonds | Stored in NVS. A completed PIN change or physical recovery intentionally revokes previous bonds. |
| Local time | Stored in the DS3231 and maintained through controller power loss when the RTC backup supply is working. |
| Derived identity | Recomputed from the factory MAC and build-configured prefixes. It stays stable across reboot with the same settings. |
| Pending rings, current output timer, and BLE transfer state | Runtime state is rebuilt at startup. Missed bell events from the outage are not replayed. |

The partition table reserves a `0x5000`-byte NVS partition at `0x9000` and a 1 MiB factory application partition at `0x10000`. Back up existing NVS before changing layouts. Such backups can contain pairing data and should be kept private. [NVS storage and migration notes](docs/NVS_STORAGE_FORMAT.md)

## Testing

### Automated host tests

From the repository root, after building Development and activating ESP-IDF, run the suite against the configuration used for that build. It runs on the host with simulated RTC, GPIO, NVS, and BLE interfaces.

```bash
python tools/run_all_tests.py --sdkconfig firmware/build-dev/sdkconfig \
  --output firmware/build-dev/host-results.json
python tools/generate_test_report.py firmware/build-dev/host-results.json \
  --output firmware/build-dev/host-report.md
python tools/run_all_tests.py --suite profile_scheduler \
  --sdkconfig firmware/build-dev/sdkconfig --output firmware/build-dev/profile-tests.json
```

The full runner also covers UART parsing, BLE sessions, security, RTC validity, migrations, and accelerated scheduler cases. If a local copy of the matching Flutter source is available, set `SMARTBELL_FLUTTER_SOURCE` to its repository root for the source-level protocol comparisons. [Automated test guide](docs/M12_AUTOMATED_TEST_GUIDE.md)

### UART JSON and Python tools

Use a Development build with **Enable UART JSON commands** selected. Close the IDF monitor, then open miniterm with local echo.

```bash
python -m serial.tools.miniterm --echo --eol LF /dev/ttyUSB0 115200
```

Send `{"cmd":"GET_TIME"}` followed by Enter to verify the JSON console and check RTC validity. In a checkout with M24, close miniterm and run these separately from the repository root.

```bash
python tools/m24_profile_scheduler_test.py --port /dev/ttyUSB0 --status
python tools/m24_profile_scheduler_test.py --port /dev/ttyUSB0 --test-switch --profile-id 2
```

Use an enabled test profile different from the saved default. The switch tool checks for bell-output risks, verifies the scheduled selection and restoration, and removes its temporary activation by ID. If interrupted, follow the test guide's cleanup procedure. Use `--interactive` for single-line JSON. If pySerial is missing from the environment chosen for the serial tools, install it into that Python environment with `python -m pip install pyserial`.

Other tools include [uart_stress_test.py](tools/uart_stress_test.py), which can list ports with `--list` and run read-only UART queries, and [reliability_monitor.py](tools/reliability_monitor.py), which can summarize a captured log with `--input`. Their live-port modes require verified isolation of the USB serial reset lines before use. See the [M12 guide](docs/M12_AUTOMATED_TEST_GUIDE.md) and [M24 test guide](docs/M24_PROFILE_SCHEDULER_TESTING.md).

### Hardware and mobile app validation

- On the bench, isolate the bell load. Check that relay and LED start inactive, confirm the configured polarity, and observe a manual pulse and its stop timing.
- Validate RTC reads and synchronization, then check schedule persistence across a power cycle. Verify one scheduled occurrence offline and repeat with an enabled holiday or vacation.
- With the existing Flutter app, test discovery, initial pairing and PIN setup, authenticated reconnect, schedule and profile editing, and recovery. On M24, test both edges of a timed profile period and power-cycle the board within the period.
- Before deployment, verify the Production image with the [hardware acceptance checklist](docs/M16_HARDWARE_ACCEPTANCE.md) and the [M24 hardware tests](docs/M24_PROFILE_SCHEDULER_TESTING.md).

## Troubleshooting

| Issue | Checks |
| --- | --- |
| SmartBell is absent from the BLE scan | Scan in the app by service UUID and check Bluetooth permissions. Close an existing connection from another phone. Look for the MAC-suffixed name when automatic naming is on. Refresh the scan after boot or PIN changes. |
| Pairing or verification fails | Use the current device PIN. After a PIN change, let the board finish rebooting and forget the old phone bond if it is still cached. On a factory PIN, complete the mandatory change before using management commands. |
| PIN recovery does not trigger | Check the configured GPIO and polarity, release the button after startup, and hold it continuously past the configured duration and debounce. For normal diagnostic logs, turn off app-command-only serial output in Development. |
| RTC is missing or invalid | Check SDA/SCL, ground, and appropriate pull-ups. The intended address is `0x68`. Read `GET_TIME`. If the RTC is reachable with an invalid calendar or oscillator-stop flag, synchronize it with a correct local time and read back. |
| Relay does not ring or is active at idle | Isolate the load and check the configured relay GPIO and active level against the driver. For automatic ringing, confirm the RTC is valid, the schedule and owning profile are enabled, the profile is effective, and the date is clear of closures. |
| UART JSON is silent or says `Unknown test command` | Check the actual port and 115200 baud, and close other readers. Use Development with UART JSON enabled. `Unknown test command` indicates the legacy text console. Resend a complete line followed by LF. The M24 tool retries its initial read if startup drops it. |
| Build tool is missing or the target is wrong | Source the v5.5.4 SDK environment, verify `idf.py --version`, and use target `esp32`. Select the target in a fresh build directory to keep an existing configuration. |
| Flashing cannot open or connect to the port | Use a data-capable cable, confirm serial permissions and the detected port, and exit other serial programs. Use the board manufacturer's bootloader entry procedure if auto-reset fails. [ESP-IDF flashing and monitor commands](https://docs.espressif.com/projects/esp-idf/en/v5.5.4/esp32/api-guides/tools/idf-py.html) |

## Documentation index

| Document | Description | Intended audience |
| --- | --- | --- |
| [SMARTBELL_BLE_API_REFERENCE.md](docs/SMARTBELL_BLE_API_REFERENCE.md) | Consolidated BLE, security, JSON commands, error handling, and Flutter workflows | Mobile app and firmware developers |
| [M24_APP_INTEGRATION.md](docs/M24_APP_INTEGRATION.md) | Default and effective profiles, timed activation, and safe schedule editing | Mobile app developers |
| [M24_PROFILE_SCHEDULER_COMMANDS.md](docs/M24_PROFILE_SCHEDULER_COMMANDS.md) | Timed activation JSON examples and response fields | Mobile app and firmware developers |
| [M24_PROFILE_SCHEDULER.md](docs/M24_PROFILE_SCHEDULER.md) | Timed profile selection, scheduler behavior, and NVS format | Firmware developers |
| [M24_PROFILE_SCHEDULER_TESTING.md](docs/M24_PROFILE_SCHEDULER_TESTING.md) | Builds, automatic serial test, and hardware acceptance | Firmware developers and QA |
| [M11_FLUTTER_INTEGRATION_TEST.md](docs/M11_FLUTTER_INTEGRATION_TEST.md) | Companion app compatibility and Android acceptance checklist | Mobile app developers and QA |
| [HARDWARE_CONFIGURATION.md](docs/HARDWARE_CONFIGURATION.md) | Arduino reference wiring and native board settings | Installers and firmware developers |
| [NVS_STORAGE_FORMAT.md](docs/NVS_STORAGE_FORMAT.md) | Existing data formats, migration, and device backup procedure | Firmware developers and installers |
| [COMMAND_PROTOCOL.md](docs/COMMAND_PROTOCOL.md) | Earlier native command behavior and Arduino protocol comparison | Firmware developers and maintainers |
| [ARDUINO_FIRMWARE_ANALYSIS.md](docs/ARDUINO_FIRMWARE_ANALYSIS.md) | Source analysis of the Arduino V1.8 reference | Firmware developers |
| [MIGRATION_ROADMAP.md](docs/MIGRATION_ROADMAP.md) | Migration stages and milestone acceptance tests | Maintainers |
| [M16_PRODUCTION_HARDENING.md](docs/M16_PRODUCTION_HARDENING.md) | Production preset, build results, and runtime behavior | Firmware developers and maintainers |
| [M16_SECURITY_REVIEW.md](docs/M16_SECURITY_REVIEW.md) | BLE security and remaining production considerations | Firmware developers and maintainers |
| [M16_HARDWARE_ACCEPTANCE.md](docs/M16_HARDWARE_ACCEPTANCE.md) | Development and Production board acceptance | Installers and QA |
| [M14_DEVICE_IDENTIFICATION.md](docs/M14_DEVICE_IDENTIFICATION.md) | Factory identity and advertising packet layout | Firmware and mobile app developers |
| [M14_DEVICE_IDENTIFICATION_TEST.md](docs/M14_DEVICE_IDENTIFICATION_TEST.md) | Identity, discovery, and reconnect checks | QA and mobile app developers |
| [M13_CONFIGURATION_REFERENCE.md](docs/M13_CONFIGURATION_REFERENCE.md) | Fixed, runtime, and configurable firmware settings | Firmware developers |
| [M13_MENUCONFIG_GUIDE.md](docs/M13_MENUCONFIG_GUIDE.md) | Menuconfig workflow and board configuration | Firmware developers and installers |
| [M12_AUTOMATED_TEST_GUIDE.md](docs/M12_AUTOMATED_TEST_GUIDE.md) | Host tests, UART inspection, and report tooling | Firmware developers and QA |
| [M12_HARDWARE_CHECKLIST.md](docs/M12_HARDWARE_CHECKLIST.md) | Physical regression and reliability checks | QA and installers |
| [M12_RELIABILITY_REPORT.md](docs/M12_RELIABILITY_REPORT.md) | Regression findings, test methods, and results | Firmware developers and QA |
| [M10_PIN_MANAGEMENT_TEST.md](docs/M10_PIN_MANAGEMENT_TEST.md) | PIN staging, reconnection, interrupted changes, and recovery | Firmware developers and QA |
| [M9_BLE_MULTIPART_TEST.md](docs/M9_BLE_MULTIPART_TEST.md) | BLE multipart framing and transfer tests | Firmware and mobile app developers |
| [M8_BLE_SECURITY_TEST.md](docs/M8_BLE_SECURITY_TEST.md) | BLE pairing and protected access tests | Firmware developers and QA |
| [M7_HOLIDAY_VACATION_TEST.md](docs/M7_HOLIDAY_VACATION_TEST.md) | Holiday and vacation suppression checks | Firmware developers and QA |
| [M6_PROFILE_MANAGEMENT_TEST.md](docs/M6_PROFILE_MANAGEMENT_TEST.md) | Profile CRUD, filtering, and selection tests | Firmware developers and QA |
| [M5_AUTOMATIC_SCHEDULER_TEST.md](docs/M5_AUTOMATIC_SCHEDULER_TEST.md) | Automatic ringing and RTC boundary tests | Firmware developers and QA |
| [M4_STORAGE_SCHEDULE_TEST.md](docs/M4_STORAGE_SCHEDULE_TEST.md) | Schedule persistence and JSON management tests | Firmware developers and QA |
| [M3_JSON_COMMAND_TEST.md](docs/M3_JSON_COMMAND_TEST.md) | UART JSON command processor and framing tests | Firmware developers and QA |
| [M2_RTC_DRIVER_TEST.md](docs/M2_RTC_DRIVER_TEST.md) | DS3231 initialization, synchronization, and validity tests | Firmware developers and QA |
| [M1_BELL_OUTPUT_TEST.md](docs/M1_BELL_OUTPUT_TEST.md) | Relay and indicator polarity and timing tests | Firmware developers and QA |

## Development roadmap

| Status | Work |
| --- | --- |
| Implemented | Native GPIO/RTC control, UART JSON, persistent schedules and profiles, holiday suppression, BLE multipart transfer, PIN change and recovery, identity, and Development/Production modes through M16. The current source tree also includes M24 timed profile selection and its serial test tool. |
| Verified in software | Development and Production builds and the host regression suites. Bench acceptance is tracked separately. |
| Hardware acceptance pending | Production pairing, persistence, and output checks, plus M24 switching, reboot recovery, and the installed app workflow. |
| Future or deferred | Flutter UI support for M24 using the documented BLE commands. M15 pairing-window and lockout changes remain deferred. Production security provisioning beyond the existing BLE controls remains a separate decision. |

See the [migration roadmap](docs/MIGRATION_ROADMAP.md) for historical milestones and the [M24 test guide](docs/M24_PROFILE_SCHEDULER_TESTING.md) for current hardware coverage.

## Version information

| Version field | Value in this checkout |
| --- | --- |
| SDK used for verification | ESP-IDF v5.5.4, target `esp32` |
| Firmware image version | `M16` in the saved configuration and fresh Kconfig defaults. Set it under **Product Information → Firmware version** when labeling another build. |
| Latest implemented feature in the working tree | M24 automatic profile scheduling, available when enabled in the build |
| BLE Status value | Fixed compatibility text `SmartBell V1.8 Secure`. Use feature availability to determine whether M24 commands are supported. |
| Arduino reference | SmartBell V1.8 under [reference_arduino/](reference_arduino/) |

## License

The project license is unspecified in this checkout.
