# ESP32 Smart Bell V1.8 — Secure BLE PIN + Physical Recovery

**Arduino IDE project for classic ESP32 DevKit / ESP32-WROOM-32, Espressif Arduino core 3.3.4.** The Flutter app is a **separate project** and is not included in this ZIP.

This release builds on V1.7 and preserves: DS3231 RTC, LED bell output, multiple weekly and date-based schedules, 8 profiles, holidays/vacations, NVS storage, Serial JSON testing, BLE command processing, and existing multipart input/output.

## New security features

- **Authenticated BLE pairing and bonding** with a six-digit PIN. Initially `123456` (as requested).
- **Authenticated access** to RX command characteristic (`...0003`) and TX read/notification characteristic (`...0004`). Simple Bluetooth connection alone **does not grant command access**.
- **Change pairing PIN over BLE** using `CHANGE_PIN` after authenticating with the current PIN. Both PINs are **six-digit strings**, not integers. The PIN is never included in BLE status responses or printed in Serial Monitor.
- **Default PIN must be changed:** while a device uses the initial/recovered default PIN, only `GET_TIME`, `GET_SECURITY_STATUS` and `CHANGE_PIN` are accepted over BLE. All existing Serial Monitor commands remain available to a person with physical USB access.
- **Persistent PIN** in ESP32 NVS (`bellsec` namespace). A staged change is completed on restart after **old bonds are cleared**, so old paired phones must pair again using the updated PIN.
- **Physical recovery:** a button between **GPIO25 and GND** held continuously for **10 seconds** stages default PIN `123456`, reboots, clears all previous bonds, and requires a new nondefault PIN. No schedules, profiles, holidays or RTC time are erased.
- The BLE service and characteristic UUIDs and chunk transfer protocols remain the same as V1.7.

## Step 1: Install and upload

1. Back up your existing working V1.7 folder and export existing schedule/profile/holiday data via Serial Monitor (`GET_SCHEDULES` with `all:true`, `GET_PROFILES`, `GET_HOLIDAYS`).
2. Extract ZIP, keeping ALL `.ino`, `.h`, and `.cpp` files together in **`ESP32_Smart_Bell_V1_8`**.
3. Open `ESP32_Smart_Bell_V1_8.ino` in Arduino IDE.
4. Board: **ESP32 Dev Module**, Espressif **Arduino ESP32 core 3.3.4** (built-in BLE, not old third-party `ESP32_BLE_Arduino-master`).
5. Install **RTClib by Adafruit** and **ArduinoJson v7** (as with V1.7). `Preferences`, BLE and Wire are in the board core.
6. Use the same DS3231 wiring (SDA GPIO21, SCL GPIO22), GPIO2 test LED. Add GPIO25 push button to GND; the internal pull-up is enabled in firmware. **Check your board's pin availability before connecting.**
7. Keep **Erase All Flash: Disabled**. Click **Verify**, then **Upload**, then open Serial Monitor at `115200` baud and **Newline**. Ordinary uploads preserve NVS, but backups are still important.

### All Arduino tabs

| Tab | Role |
| --- | --- |
| `ESP32_Smart_Bell_V1_8.ino` | Initializes hardware, loads all NVS data, runs BLE/scheduler/security ticks |
| `BellSecurity.h/.cpp` | PIN storage, first-use requirement, staging new PIN, 10s GPIO25 reset and deferred reboot |
| `BellBLE.h/.cpp` | Authenticated pairing/bonding, authorized RX/TX, staged PIN bond cleanup, large BLE transfers |
| `BellCommands.h/.cpp` | Existing Serial JSON, RTC, schedules |
| `BellStorage.h/.cpp` | Schedules in ESP32 flash |
| `BellProfiles.h/.cpp` | Profiles in flash |
| `BellHolidays.h/.cpp` | Holidays/vacations in flash |
| `BellManagement.h/.cpp` | Profile/holiday JSON commands |
| `BellScheduler.h/.cpp` | Automatic ringing, active profile/holiday rules, manual LED |
| `BellConfig.h` | GPIO, schedule limits and shared structures |

## Step 2: First-time pairing and changing PIN (nRF Connect)

Use **nRF Connect for Mobile** while the Flutter app remains disconnected.

1. Scan and connect to `SmartBell-01`. Access protected RX `...0003` or TX `...0004`. Enter **`123456`** in the **Android Bluetooth pairing dialog** when prompted; bond the phone.
2. Enable TX notifications (`...0004`). Request MTU **247** if necessary.
3. Write to RX (`...0003`) as **Text / UTF-8**:

   `{"cmd":"GET_SECURITY_STATUS"}`

   Expect `"pin_change_required":true`.
4. Send (replace the example new PIN with one you choose):

   `{"cmd":"CHANGE_PIN","current_pin":"123456","new_pin":"654321"}`

   The JSON acknowledgment contains `"status":"success"` and `"cmd":"CHANGE_PIN"`. The ESP32 stages the PIN in flash and reboots in around six seconds.
5. On restart the ESP32 **clears old bonds before advertising**, commits the new PIN, and keeps its schedules/profiles/holidays. In Android Bluetooth settings, **Forget** the old SmartBell bond if Android still remembers it.
6. Scan and pair again. Enter **`654321`**, then request `GET_SECURITY_STATUS`. The response should say `"pin_change_required":false`.
7. Verify `GET_SCHEDULES`, `GET_PROFILES` and `GET_HOLIDAYS` still work and the LED schedule runs normally.

**For longer JSON:** The existing BLE input protocol is `@BEGIN` → UTF-8 JSON chunks → `@END`. Outgoing responses are either short JSON or `@START:<total>` → repeated `@NEXT`/`@DATA:<seq>:<payload>` → `@DONE`. The CHANGE_PIN response is compact and normally fits when MTU 247 is negotiated.

**Note:** `CHANGE_PIN` and `GET_SECURITY_STATUS` are **BLE-only**, not Serial Monitor commands. The command handler intentionally avoids logging their PIN contents.

## Step 3: Forgotten-PIN recovery button

- Button wiring: **GPIO25 → normally-open push button → GND**. `INPUT_PULLUP` keeps pin HIGH when released. No 12V or 5V should be applied to GPIO25.
- Hold the button continuously for **10 seconds** while the ESP32 is running.
- Expect Serial Monitor messages: `10-second hold: restoring default pairing PIN on restart`, then `Restarting ...`. The software records a pending reset and reboots.
- During BLE initialization after reboot, **all old BLE bonding keys are removed**; PIN is restored to `123456` and new PIN change is required.
- On Android, Forget the old bond, pair with `123456`, then issue `CHANGE_PIN` to select a new PIN.
- **Preserved:** NVS namespace `smartbell` (`list`, `profiles`, `holidays`) and DS3231 RTC time. Only BLE bonds and the pairing PIN state change.

## Security and flash-storage notes

| Namespace | Key | Purpose |
| --- | --- | --- |
| `bellsec` | `pairpin` | Active BLE pairing PIN |
| `bellsec` | `pending` | Staged new/recovered PIN until bond cleanup finishes |
| `bellsec` | `needchg` | Require change from default PIN |
| `smartbell` | `list` | Bell schedules — preserved |
| `smartbell` | `profiles` | Profiles and selected active profile — preserved |
| `smartbell` | `holidays` | Holiday/vacation entries — preserved |

Existing Android Bluetooth bonds may need to be manually forgotten after the PIN changes. A connected/paired phone that does not know the current PIN cannot use `CHANGE_PIN`, but a person who has your default PIN and access to the reset button can restore pairing. This is a **prototype**; universal `123456` and a reset button accessible to anyone are **not suitable as-is for a public deployment**. Consider unique device credentials, a recessed/protected recovery button, dedicated admin authorization, secure boot and flash encryption for a product.

The new app screen must support the native Android BLE pairing prompt, `GET_SECURITY_STATUS`, `CHANGE_PIN`, and a reconnect after ESP32 restarts. An older Flutter app may connect but cannot manage schedules while the default PIN is awaiting change. **Do not change the Flutter app until this firmware is tested using nRF Connect.**

## Test matrix

- [ ] Arduino IDE Verify (compile) for `ESP32 Dev Module`, core 3.3.4
- [ ] RTC and existing flash data loaded after upload (`GET_SCHEDULES` / `GET_PROFILES` / `GET_HOLIDAYS` on Serial)
- [ ] Unpaired phone cannot access protected RX commands or TX responses
- [ ] First BLE pairing prompts for `123456`
- [ ] GET_SECURITY_STATUS shows `pin_change_required:true`
- [ ] Default PIN restricts schedule management until PIN is changed
- [ ] CHANGE_PIN stages new PIN, acknowledges and restarts
- [ ] Old phone bond is invalidated; newly entered PIN is required
- [ ] GET_SECURITY_STATUS shows `pin_change_required:false` after new pairing
- [ ] Holding GPIO25 LOW for 10 seconds restores default and clears bonds
- [ ] All schedules/profiles/holidays and DS3231 time remain unchanged through changes/recovery
- [ ] All BLE commands and incoming/outgoing JSON chunking still work after PIN change

## Verification status

**Source was assembled from the exact V1.7 ZIP in this conversation and reviewed against Arduino ESP32 core 3.3.4's public BLE API. It was not compiled or tested on a physical ESP32 here.** Verify locally and report the full compile error if any. In particular, BLE security behavior and Android bonding must be checked on the target phone before use.
