# SmartBell M16 hardware acceptance

All checks below are **NOT VERIFIED** in M16. Use a spare ESP32 with a DS3231, a normally open recovery switch and the existing SmartBell Android app. Disconnect the external bell load and observe the LED, the GPIO or an isolated relay indicator. Use disposable schedules and a known test PIN. Keep PINs and NVS backups private. [Existing hardware checklist](M12_HARDWARE_CHECKLIST.md), [backup procedure](NVS_STORAGE_FORMAT.md#back-up-the-original-device-before-flashing).

## Prepare the bench

1. Confirm the firmware configuration matches the wiring. The saved board uses active-high GPIO2 LED, active-low GPIO16 relay, DS3231 SDA GPIO21 and SCL GPIO22, and a GPIO4 switch to GND with a 10-second hold. On a board wired to GPIO25, select it in **SmartBell Configuration → Hardware Configuration**. Build Development and Production in separate directories. [Build commands and mode settings](M16_PRODUCTION_HARDENING.md#select-and-build-a-mode).
2. Verify the target device already uses the SmartBell ESP-IDF partition layout and back up the unit before its first test. Close any program using the selected serial port. From `firmware/` with ESP-IDF active, use the following commands to load the selected app image from the guide. Change `PORT` to the spare's actual port. Flash one mode at a time and close its monitor before switching.

   ```sh
   PORT=/dev/ttyUSB0
   dev_dir="$PWD/build-m16-development"
   idf.py -B "$dev_dir" -D "SDKCONFIG=$dev_dir/sdkconfig" -p "$PORT" app-flash monitor
   ```

   ```sh
   PORT=/dev/ttyUSB0
   prod_dir="$PWD/build-m16-production"
   idf.py -B "$prod_dir" -D "SDKCONFIG=$prod_dir/sdkconfig" \
       -D "SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.defaults.production" -p "$PORT" app-flash monitor
   ```

   The app-only target leaves the bootloader installed on the unit. Testing the preset's bootloader verbosity requires loading its bootloader on a spare with the verified partition layout. The Android app can remain installed throughout. [ESP-IDF flash and monitor commands](https://docs.espressif.com/projects/esp-idf/en/v5.5.4/esp32/api-guides/tools/idf-py.html).

## Acceptance checks

| Check | Pass condition |
| --- | --- |
| Cold boot, EN reset and power interruption | LED and relay control stay inactive while no event is due. Check traces at power-up, reset and application start on the unloaded bench. A valid plan, PIN, bond and generated name survive an ordinary restart. For reset or brownout testing on a spare, use a controlled supply and observe the actual output level as well as the boot log. |
| Development UART and logs | Send `{"cmd":"GET_TIME"}` followed by LF at 115200 baud and receive the normal JSON reply. A `{"cmd":"TEST_BELL","duration":3000}` request activates the indicator for three seconds. `{"cmd":"STOP_BELL"}` stops an active test. With app-command-only output cleared, capture boot, RTC and BLE diagnostics and check that credential values stay out of the log. |
| Production UART and logs | With the output load disconnected and the bench idle, send the same three frames and try the legacy `RTC_READ` command. The app issues no serial response and the indicator stays idle. Run **Get RTC Time** and **Test Bell** in the installed Flutter app to verify the shared processor is still available through authenticated BLE. Check that Production omits app summaries, verbose transaction logs and periodic task statistics. |
| Timer, stop and interactions | Check a short ring and the 60,000 ms maximum on the isolated indicator. Try a below-minimum or above-maximum duration on Development UART and confirm a validation error with no activation. Try a repeated start and verify the original ring's duration stays fixed. Disconnect the phone during a ring and confirm timeout still stops the output. |
| RTC faults and recovery | Start without the DS3231 and with the phone disconnected. Confirm automatic scheduling stays idle while manual ringing works once a transport is available. With a safely controlled bench setup, observe an I²C loss while a test ring is active and confirm the timer stops it. Reconnect and verify the next eligible minute after valid RTC reads resume. Check the oscillator-stop or invalid-clock case, then explicitly synchronize from the app and record whether recovery required a verified time write. [M2 RTC procedure](M2_RTC_DRIVER_TEST.md), [M5 scheduler procedure](M5_AUTOMATIC_SCHEDULER_TEST.md). |
| Timetable and flash | Create a weekly or dated schedule and a second profile on the spare. Switch profiles and check only the active profile can ring. Enable an exception and check global suppression and manual ringing. Record the stored data, restart and compare it again. With an approved backup and disposable data, check an interruption around a save and reconcile the result from the app after restart. [Holiday and vacation checks](M7_HOLIDAY_VACATION_TEST.md). |
| Pairing, PIN change and identity | Pair with the installed app. On a fresh or recovered spare confirm mandatory PIN change, wait for its acknowledgment and reboot, then reconnect with the new PIN. Verify an ordinary bonded reconnect and stable advertised name across restart. Confirm a short button press leaves credentials intact, then use the continuous recovery hold on the spare and check the documented PIN-change workflow, saved timetable and identity. [M10 PIN recovery](M10_PIN_MANAGEMENT_TEST.md#physical-pin-recovery), [M14 reconnect tests](M14_DEVICE_IDENTIFICATION_TEST.md#installed-app-hardware-acceptance). |
| Multipart and interruption | Refresh a long list in the installed app, disconnect during a transfer and reconnect. Start a fresh list request and compare the data. Confirm automatic rings still work while the app exchanges messages. [Multipart test cases](M9_BLE_MULTIPART_TEST.md). |
| Watchdog and endurance | Observe a short baseline, then 24-hour and 72-hour bench runs with offline rings, app reconnects and plan reads. Use the Development resource logs to record free and minimum free heap and task stack minima at comparable points. On an isolated diagnostic setup with the load disconnected, observe a watchdog or brownout restart if one can be safely induced, then verify idle output and saved data. Production has no deliberate fault-injection command. [M12 endurance checklist](M12_HARDWARE_CHECKLIST.md#endurance-and-memory). |

Record mode, firmware version, wiring, Android model and the outcome for every test performed. Capture the output edge and measured duration on the unloaded bench. If an app connection fails, capture startup through the first disconnect and note whether Android showed a PIN prompt. Keep the relay load isolated until boot, reset and persistent-output behavior have been checked with the actual protection circuit. [M16 risk review](M16_SECURITY_REVIEW.md#findings-deferred-from-m16).
