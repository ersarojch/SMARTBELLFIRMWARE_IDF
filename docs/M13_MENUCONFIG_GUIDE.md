# M13 menuconfig guide

M13 centralizes build settings under **SmartBell Configuration** on ESP-IDF v5.5.4 for classic ESP32. The default image selects Development with the previous working GPIOs, polarity, RTC settings, scheduler, UART JSON and app-command serial trace. The installed app still discovers **SmartBell-01**. [Complete menu and parameter table](M13_CONFIGURATION_REFERENCE.md).

## Open, save and build

From the project root, use the installed SDK and run the project commands.

```sh
export IDF_TOOLS_PATH=/media/saroj/soft/espressif
source /media/saroj/soft/espressif/esp-idf-v5.5.4/export.sh
cd firmware
idf.py menuconfig
idf.py --no-hints build size
```

Open **SmartBell Configuration** and select **Product Information**, **Hardware Configuration**, **BLE Configuration**, **Scheduler Configuration**, **Security Configuration**, or **Development Configuration**. Press `S` to save and accept `sdkconfig`. Quit with `Q` and confirm the save if prompted. The ESP-IDF build generates `build/config/sdkconfig.h` from the saved settings. Clear diagnostics using the corresponding menu options. [ESP-IDF component configuration](https://docs.espressif.com/projects/esp-idf/en/v5.5.4/esp32/api-guides/build-system.html#component-configuration).

| Behavior | Development default | Production |
| --- | --- | --- |
| Serial commands | UART JSON at 115200. The optional legacy UART bench console replaces JSON when selected. | No UART JSON or legacy bench command receiver. |
| App and security | Same Bluedroid BLE service, encrypted/authenticated GATT, existing PIN workflow and physical recovery. | Same BLE service, authentication, PIN lifecycle and recovery. Build rejects missing required BLE stack features. |
| Automatic ringing | Bench scheduler on by default. It can be disabled and is off when the legacy UART bench console is selected. | Scheduler enabled independently of Development settings. Valid RTC, active profile and holiday checks still apply. |
| Serial output | Configuration summary on startup. App commands and recovery button events by default afterward. Clear command-only output to see normal diagnostic logs. | Application logging at Warning or lower after `app_main`. No Development configuration summary, command trace or task/heap samples from the BLE and scheduler diagnostics. ROM and bootloader logs follow SDK settings. |

Production is a configuration choice. M14 adds per-device identity and automatic naming. Both build modes use M10 authenticated pairing and physical PIN recovery. The M12 storage and simulated output findings still apply. [M10 PIN lifecycle](M10_PIN_MANAGEMENT_TEST.md), [M12 reliability report](M12_RELIABILITY_REPORT.md#findings-and-proposed-corrections).

## Set the factory pairing PIN

Open **SmartBell Configuration → Security Configuration → Factory pairing PIN (six digits)**. Enter six digits, press **S** to save, and run `idf.py build`. The setting works in Development and Production. It is shared by every device using that image.

The new value is used on first pairing with uninitialized PIN storage and after a physical recovery. Flashing the image keeps the active PIN already saved on a device. Factory pairing still prompts for a PIN change. The existing app's recovery help continues to show `123456`. Enter the value you configured in Android's pairing dialog after recovery, then set your own PIN in the app.

Keep a customized configuration local. The factory value is saved in `sdkconfig` and built into the firmware, while your device's active PIN is managed through the app.

## Build clean defaults or a separate Production image

Use a new SDK configuration path to start from versioned defaults while keeping your current `firmware/sdkconfig` and build directory. Run from `firmware/` after activating the SDK. To check default menu selections interactively, use the same `-B` and `-D` arguments and replace `build size` with `menuconfig`.

```sh
smartbell_default_dir="$(mktemp -d)"
idf.py -B "$smartbell_default_dir/build" -D "SDKCONFIG=$smartbell_default_dir/sdkconfig" build size
```

For a separate Production build, choose **Development Configuration → Firmware build mode → Production** in the isolated menu, or apply a defaults overlay to a fresh configuration as follows.

```sh
smartbell_production_dir="$(mktemp -d)"
printf '%s\n' 'CONFIG_SMARTBELL_MODE_PRODUCTION=y' > "$smartbell_production_dir/production.defaults"
idf.py -B "$smartbell_production_dir/build" \
    -D "SDKCONFIG=$smartbell_production_dir/sdkconfig" \
    -D "SDKCONFIG_DEFAULTS=sdkconfig.defaults;$smartbell_production_dir/production.defaults" build size
```

These commands build images without interacting with an ESP32. To restore the repository defaults into your working configuration, first back up `firmware/sdkconfig`, then use the saved `sdkconfig` from the clean defaults build. Check GPIO and polarity against the board before flashing any new configuration. Application NVS and the DS3231 are independent of this workflow. [ESP-IDF configuration and defaults](https://docs.espressif.com/projects/esp-idf/en/v5.5.4/esp32/api-guides/build-system.html#component-configuration), [existing backup procedure](NVS_STORAGE_FORMAT.md#back-up-the-original-device-before-flashing).

Version the source, component Kconfig, `sdkconfig.defaults`, the existing tracked `sdkconfig` for the agreed bench configuration, the partition table, tests and docs. Keep generated headers, build directories and local variant configs out of Git. For a board model with the same wiring and policy, one built image can be reused across devices. The product labels and prefix in that image are shared values.

## Original M13 build and test evidence

| Image | `smartbell.bin` | Build result |
| --- | ---: | --- |
| M12 working baseline at commit `47b76a7` (app version M11) | 639,536 B | Pass |
| M13 working configuration, Development | 640,000 B | Pass |
| Fresh project using the shipped defaults and opened in menuconfig | 640,000 B | Pass |
| Production on the default hardware | 624,720 B | Pass |
| Alternate valid pins, polarities, 400 kHz I²C and BLE settings | 640,016 B | Pass |
| Development with the legacy UART bench console selected | 623,216 B | Pass |

All six builds used the existing toolchain and completed without compiler warnings. The development image grew by 464 B and leaves 408,576 B (39%) free in the 1,048,576 B app partition. Production leaves 423,856 B free. The generated partition table was byte-identical across the builds. The existing and fresh Development configurations matched. Alternate configurations and the interactive menu test ran in temporary project copies. A clean copy containing only ESP-IDF project inputs built independently.

The actual menu showed the top-level menu, Development defaults and both build modes. Xtensa builds rejected duplicate SDA/SCL, GPIO20 as a relay output and a 75 ms scheduler evaluation interval. Host compile checks also covered incompatible ring bounds using an isolated test header, unsupported I²C rates, output and pull-resistor capabilities, reserved pins, BLE name length and advertising interval order, and Production bonding requirements.

The full native host suite recorded **137 passed, 3 failed and 1 skipped**. All 17 configuration checks passed. The failures reproduce the three existing M12 cases involving unreadable profile and schedule records and a simulated relay-off fault. The corresponding firmware fixes are outside this milestone. LeakSanitizer was skipped under ptrace. AddressSanitizer and UndefinedBehaviorSanitizer ran. On the alternate settings, the normal output, RTC, recovery and BLE mock tests passed, with the existing injected relay-off fault reproduced again. The Production configuration passed the scheduler suite and static analysis. Link inspection confirmed that its scheduler and authenticated BLE entry points are present and neither application UART receiver is linked. [Per-case host report](../tests/results/m13-host.md), [M12 finding details](M12_RELIABILITY_REPORT.md#findings-and-proposed-corrections).

The 32-day scheduler simulation again recorded 42 of 42 expected events with zero missing, duplicate, unexpected or out-of-order events. Command inventory, app discovery source, UUIDs and multipart controls matched the reviewed Arduino/Flutter contracts. Native storage modules retained their schemas and bounds. The isolated fixture tests exercised Arduino-compatible records and the existing write-failure checks. M13 contains no migration that rewrites a saved plan. Physical BLE interoperability and NVS retention remain separate tests. [Reviewed app source](https://github.com/ersarojch/SMARTBELLAPP/tree/fd20eb14e05c73f465ef1f7d0fe61791d9bf8914), [storage configuration](NVS_STORAGE_FORMAT.md).

The factory-PIN follow-up built the default Development image (640,432 B) and a Production image with a custom leading-zero factory value (625,072 B), both without compiler warnings. The full host suite had **141 passes**, the same three M12 failures and one LeakSanitizer skip. The focused security suite passed with a custom leading-zero value and with six zeros. It covered first use, interrupted setup, physical recovery and existing PIN retention. [Factory-PIN regression results](../tests/results/m13-factory-pin.md).

Repeat host tests from the repository root.

```sh
python3 tools/run_all_tests.py --suite configuration
python3 tools/run_all_tests.py --sanitizers required --output tests/results/m13-host.json
python3 tools/generate_test_report.py tests/results/m13-host.json --output tests/results/m13-host.md
```

To repeat the source-level Flutter comparison, supply `SMARTBELL_FLUTTER_SOURCE` pointing at the reviewed checkout. To exercise mocked peripherals with a separate saved configuration, pass `--sdkconfig /path/to/variant/sdkconfig` and choose the relevant suite, such as `--suite output` or `--suite security_runtime`. [Test runner and tools](M12_AUTOMATED_TEST_GUIDE.md).

## Remaining physical acceptance

All physical M13 checks are pending. Use the installed SmartBell app and a spare ESP32 with the external bell load disconnected and the actual controls wired to the configured pins.

To flash the working Development build manually from `firmware/`, run `idf.py -p /dev/ttyUSB0 flash monitor` with the spare's actual port. For an isolated Production image, use the same build-directory and configuration arguments from its build command and replace `build size` with `-p /dev/ttyUSB0 flash monitor`.

1. In Development, check the startup summary, idle relay and LED at reset, and a manual three-second test. Send `{"cmd":"GET_TIME"}` over UART and tap **Get RTC Time** in the app. Verify the DS3231 advances and the configured recovery button reports a short press and release without recovery.
2. On the spare, test a configured hold using bench credentials. Confirm one recovery action and pair using the configured factory PIN. Verify existing schedules, the active profile, holiday records and RTC time survive. Keep credential values out of captures.
3. In both modes, pair or reconnect in the existing app, refresh a large schedule list and check an offline automatic bell due at a known RTC minute. Check that an enabled closure suppresses automatic ringing while manual **Test Bell** remains available. Power-cycle and verify persisted data.
4. In Production, confirm normal app controls, RTC operation and offline ringing while UART JSON commands receive no application reply. Confirm that replacing Development with Production on the spare retains the plan and does not introduce an unexpected relay pulse. Measure relay timing and complete the remaining endurance tests before deployment.
5. For a custom hardware or BLE-name build, validate the corresponding wiring, active levels, bus speed and phone discovery on its matching spare. Alternate configurations were checked in software only.

[M11 app workflow](M11_FLUTTER_INTEGRATION_TEST.md#redmi-note-10-pro-hardware-acceptance), [M12 hardware and endurance checklist](M12_HARDWARE_CHECKLIST.md).
