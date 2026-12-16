# M12 hardware acceptance checklist

Every item below is **NOT VERIFIED** in the M12 run. The automated suite used mocked interfaces, isolated storage, synthetic serial logs and an accelerated calendar. Use the already installed SmartBell app for the phone checks. [M12 software results](M12_RELIABILITY_REPORT.md).

## Bench setup

1. Use a spare classic ESP32 with the DS3231 and an LED or isolated relay indicator. Disconnect the external bell load. Use disposable test records and bench credentials. Before using configuration copied from an original unit, verify the original partition table, save and verify a backup, and keep the copy private. [Hardware configuration](HARDWARE_CONFIGURATION.md), [NVS backup procedure](NVS_STORAGE_FORMAT.md#back-up-the-original-device-before-flashing).
2. Confirm the board wiring against the active configuration. The tested checkout uses GPIO2 for the active-high LED, GPIO16 for the active-low relay, GPIO21 for SDA, GPIO22 for SCL and GPIO4 for the active-low recovery switch. A fresh configuration defaults recovery to GPIO25. Set the pin under **SmartBell → Pin assignments** and the duration under **SmartBell → PIN recovery button hold time (ms)**. The tested hold is 10,000 ms with 50 ms debounce. The checkout enables **Enable SmartBell automatic scheduler for bench testing**. [M11 bench configuration](M11_FLUTTER_INTEGRATION_TEST.md#build-and-bench-setup).
3. Build the baseline from the firmware directory. Verify the selected serial port belongs to the spare. Flash and monitor manually if the spare needs this image. The flash command intentionally restarts the spare. A separate diagnostic build with **Show only app commands and recovery button events on serial** disabled can provide more detail for the endurance checks. Record the selected build and settings.

   ```sh
   export IDF_TOOLS_PATH=/media/saroj/soft/espressif
   source /media/saroj/soft/espressif/esp-idf-v5.5.4/export.sh
   cd /media/saroj/soft/esp/Starting/electronic_bell/firmware
   idf.py --no-hints build size
   idf.py -p /dev/ttyUSB0 flash monitor
   ```

   Substitute the actual spare port. Serial runs at 115200 baud. Use `Ctrl+]` to exit IDF Monitor before a different program takes ownership of the port.

## Electrical output and RTC

- [ ] Observe the LED and relay input through power-up, reset and BLE pairing. Verify the outputs stay inactive until a bell is requested or an eligible schedule is due. Record the measured idle and active logic levels.
- [ ] Tap **Test Bell** in the app. Measure the start and stop on the relay input or indicator at about three seconds. Repeat on the spare with disposable schedules at the allowed 1,000 ms and 60,000 ms bounds. Confirm clean deactivation on expiration and on the existing `STOP_BELL` command. [Output test procedure](M1_BELL_OUTPUT_TEST.md), [JSON output commands](COMMAND_PROTOCOL.md).
- [ ] Sync the DS3231 from the app and compare with an independent local clock. Schedule a single near-future bell and record the DS3231's minute boundary, the relay edge and the app's displayed countdown. Use a common measurement reference for the clock and relay edge. With a phone disconnected, repeat to separate firmware timing from app display or BLE latency. The accelerated host run measured a simulated polling phase and cannot establish this physical offset.
- [ ] Use the app's **Sync RTC Time**, then disconnect its BLE link before the retention check so a reconnect sync does not hide a stopped RTC. Reset or briefly remove ESP32 power from the spare, restore power, then send `{"cmd":"GET_TIME"}` over UART. Verify calendar time advanced while the ESP32 was off. Test RTC loss and restoration on the spare. Automatic output should pause while RTC is unavailable, and the output timer should still stop a manual test. [RTC verification and oscillator-stop cases](M2_RTC_DRIVER_TEST.md).

## Installed Android app and persisted settings

- [ ] Discover **SmartBell-01** in the app and pair through Android. Verify an incorrect PIN does not unlock the app on a fresh pairing attempt. Verify the factory-PIN prompt on the spare, set a bench PIN with a leading zero, reconnect and confirm the old bond no longer grants access. Pair again using the new PIN and test bonded reconnect. Watch the app command trace and verify PIN values are absent. [M11 app and pairing steps](M11_FLUTTER_INTEGRATION_TEST.md#redmi-note-10-pro-hardware-acceptance).
- [ ] On a board with recovery GPIO matching its wiring, press and release briefly. Verify the serial press and release events and continued use of the bench PIN. Then hold the switch past the configured duration plus the debounce allowance, about 11 seconds for the tested configuration. Verify one recovery action, a restart and the factory-PIN change prompt. Check that schedules, profiles, holidays and RTC survive. [Recovery procedure and expected logs](M10_PIN_MANAGEMENT_TEST.md).
- [ ] On the spare, create weekly and dated schedules across two profiles and designate one active. Schedule both types for a future minute on the active profile. Verify each runs once and that two simultaneously eligible records run in storage order with a gap of at least 500 ms. The inactive profile and disabled schedules should leave the indicator idle. Switch profiles before the next due minute and verify the change without a restart. Repeat once with the phone disconnected. [Scheduler behavior and acceptance cases](M5_AUTOMATIC_SCHEDULER_TEST.md).
- [ ] Create a holiday covering the RTC date and an inclusive vacation with future endpoints. Verify automatic ringing is suppressed during the holiday and at both endpoints, then verify ordinary scheduling on the day after the vacation. Verify **Test Bell** remains available during the closure. Watch for replay after the due minute has passed. Use controlled dates on the spare and restore it to local time afterward. [Holiday and vacation tests](M7_HOLIDAY_VACATION_TEST.md).
- [ ] Compare schedules, active-profile selection, holidays and PIN behavior before and after a controlled power cycle. Test Arduino-format restoration on a spare with a verified backup. For a migration on the original hardware, bond reuse depends on the original device and Android's saved state. Record it separately from flash and JSON compatibility. [NVS compatibility and backup](NVS_STORAGE_FORMAT.md).
- [ ] Populate a multi-frame list and refresh it in the app. Include a profile or holiday with a UTF-8 name. Compare all returned records against the saved plan. Interrupt a refresh by turning Android Bluetooth off, reconnect and repeat the refresh. Confirm the next request completes and verify UART stays responsive while the app is refreshing. Host mocks cover transfer state and framing. This check records actual Android and radio behavior. [App multipart test](M11_FLUTTER_INTEGRATION_TEST.md#redmi-note-10-pro-hardware-acceptance).

## Endurance and memory

- [ ] Capture a 10-minute diagnostic window on the spare. Keep the normal workload representative and confirm at least one successful operation near the beginning and end so both device and capture are known to be alive. Record planned and actual duration, build, RTC state, reconnects, due bell count and any intentional resets. [Monitor commands and adapter requirements](M12_AUTOMATED_TEST_GUIDE.md#reliability-monitoring).
- [ ] Repeat for the desired 1, 8, 24, 48 and 72-hour windows. Save each capture and summary. Mark a duration complete only when the intended observation period elapsed and the capture was active. Compare relay events with the expected plan and review any unexpected reboot, watchdog event, panic, missed stop or recurrent communication failure.
- [ ] Record the current free heap after boot and at comparable points before and after repeated app transfers. Record minimum free heap and scheduler and BLE worker stack high-water marks when present. Record the largest free heap block if an available diagnostic reports it. Mark missing metrics as unmeasured. Quiet serial mode and link-time memory numbers cannot establish on-device heap stability or fragmentation.

Record each physical check as **PASS**, **FAIL** or **NOT VERIFIED**, with observed values or a log excerpt. Keep credentials and raw NVS dumps outside shared results.
