# SmartBell BLE API reference

## 1. Project overview

This reference covers the SmartBell firmware for the classic ESP32, built with ESP-IDF v5.5.4 and native Bluedroid BLE. It includes M24 automatic profile scheduling when that feature is enabled. The repository's current saved board configuration embeds version `M16` and enables M24. The build version can be set under **SmartBell Configuration → Product Information → Firmware version**, or by the ESP-IDF project version setting if selected. Infer feature availability from a successful command or its defined error, since the firmware label and build features can vary independently.

SmartBell uses a DS3231 local clock, a relay and indicator LED, weekly and date-specific bell schedules, profiles, holidays, vacation ranges, and optional timed profile activations. It stores timetable changes in NVS and can run automatic schedules with the phone disconnected. The Flutter app uses the phone's BLE pairing flow and the firmware's JSON command interface. A separate Development build option exposes the same application commands over UART. The BLE worker and UART receiver share the dispatcher.

- [BLE connection details](#2-ble-connection-details)
- [Security and authentication](#3-security-and-authentication)
- [Communication protocol](#4-communication-protocol)
- [Complete command index](#5-complete-command-index)
- [Detailed command reference](#6-detailed-command-reference)
- [Data formats and validation](#7-data-formats-and-validation)
- [Application workflows](#8-application-workflows)
- [Error handling](#9-error-handling-reference)
- [Flutter integration](#10-flutter-integration-notes)
- [Quick test commands](#11-quick-test-commands)
- [Documentation validation](#12-documentation-validation)

## 2. BLE connection details

### Discovery and identity

Scan for the 128-bit SmartBell service UUID. With automatic naming enabled, the advertised name is `SmartBell-<6 uppercase hex digits>` by default. The suffix is the last three bytes of the ESP32 factory MAC. The prefix is configurable. Disabling automatic naming uses a configurable literal name, with `SmartBell-01` as its default. The service UUID stays the same. Use the name as a display label and the BLE platform's peripheral identifier to reconnect. The suffix is a shortened label, so two devices can share it.

The firmware also derives a device ID from a configurable prefix followed by a hyphen and all 12 uppercase hexadecimal digits of the factory MAC, for example `SB-001122A1B2C3`. Development logs show this ID. BLE exposes the advertising name and the platform device identifier to the app. The custom service has no command or characteristic that returns the full factory-derived device ID, configured firmware version, product model, or board revision. The BLE address used by the client can differ from the factory MAC used to name the device.

The peripheral uses legacy connectable undirected advertising with a public address, all advertising channels, and open scanning and connection admission at the advertising layer. The primary packet contains General Discoverable and BR/EDR Not Supported flags and the complete SmartBell service UUID. The scan response carries the complete device name and, if it fits, a preferred connection interval of 40–80 ms. The default advertising interval is 20–40 ms, configured as 32–64 units of 0.625 ms. An active scan can collect the name from the scan response. [ESP-IDF GAP API](https://docs.espressif.com/projects/esp-idf/en/v5.5.4/esp32/api-reference/bluetooth/esp_gap_ble.html).

### GATT attributes

| Attribute | UUID | Properties and access | Value |
| --- | --- | --- | --- |
| Primary service | `28a5d000-7caa-4c1f-9227-7a4e09bd0001` | Discoverable primary service | Discover its characteristics by UUID. |
| Status | `28a5d000-7caa-4c1f-9227-7a4e09bd0002` | Read, public | UTF-8 text `SmartBell V1.8 Secure`. This is the fixed compatibility value. |
| RX command | `28a5d000-7caa-4c1f-9227-7a4e09bd0003` | Write with response, authenticated encrypted link | One JSON request, multipart control, or request fragment. |
| TX response | `28a5d000-7caa-4c1f-9227-7a4e09bd0004` | Read and Notify, authenticated encrypted link | One JSON reply or transfer frame. Initial authorized read yields `{"status":"ready"}`. |
| TX Client Characteristic Configuration Descriptor (CCCD) | `0x2902` under TX | Read and write with response, authenticated encrypted link | Little-endian `01 00` enables notifications. `00 00` disables them. |

Protected values and the CCCD require authenticated encryption with a 16-byte key. Use **write with response**, with offset zero, for RX and the CCCD. The firmware rejects prepared and execute writes. Write without response is ignored and indications are unsupported by the TX subscription. Use the BLE library's characteristic subscription to manage the CCCD. Discover by UUID on each connection because attribute handles are assigned by the stack. [ESP-IDF GATT server API](https://docs.espressif.com/projects/esp-idf/en/v5.5.4/esp32/api-reference/bluetooth/esp_gatts.html).

### Connection lifecycle and MTU

1. Scan and connect to the selected peripheral. Only one phone can hold the SmartBell application connection at a time.
2. Discover the service and attributes and optionally read the public Status value. The ESP32 requests authenticated encryption for the peer. Allow the system pairing prompt or existing bond to complete.
3. Use the negotiated ATT MTU. Firmware sets its local preference to 247 and starts each session at 23 until an MTU exchange completes. A client can request 247 where its platform supports it. The protocol works at 23 using the multipart exchange. Compute each payload budget from the negotiated value.
4. Once pairing succeeds, subscribe to TX and send `GET_SECURITY_STATUS`. A successful reply establishes that protected commands can reach the dispatcher. Complete required PIN setup before using normal commands.
5. When the session ends, discard in-flight requests and cached replies on the client. Firmware clears its queue, transfer state, TX cache, and subscription. When the service and security configuration are ready, advertising resumes after a 300 ms target delay plus worker scheduling. Reconnect, rediscover, resubscribe, and refresh state.

## 3. Security and authentication

The native BLE security configuration requires LE Secure Connections, MITM protection, bonding, and authenticated encryption with a 16-byte key. The peripheral uses Display Only I/O and a static six-digit passkey so the phone can present its native PIN entry UI. The firmware rejects the alternative passkey-entry and numeric-comparison callbacks on the peripheral. It accepts the authenticated security mode for the active peer before allowing protected reads or writes. The current build allows up to 15 retained bonds. At capacity the firmware admits peers found in the existing bond list and refuses new peers. [ESP-IDF security mode definitions](https://docs.espressif.com/projects/esp-idf/en/v5.5.4/esp32/api-reference/bluetooth/esp_gap_ble.html#c.ESP_LE_AUTH_REQ_SC_MITM_BOND).

| Situation | Accessible operations |
| --- | --- |
| Connected before successful authentication | Service discovery and the public Status read. Protected GATT operations fail, so no application JSON command executes. |
| Authenticated BLE with `pin_change_required:true` | `GET_TIME`, `GET_SECURITY_STATUS`, and `CHANGE_PIN`. All other JSON, including malformed input, uses the `SECURITY` error envelope. |
| Authenticated BLE with `pin_change_required:false` | All enabled JSON commands in the [index](#5-complete-command-index). |
| Development UART JSON enabled | The 28 non-security JSON commands, subject to enabled features. The UART dispatcher uses physical bench access and has no BLE PIN gate. |

For example, a fully paired phone still using the factory PIN receives this response to `GET_PROFILES`.

```json
{"status":"error","cmd":"SECURITY","message":"Change default pairing PIN first"}
```

### Pairing, PIN change, and physical recovery

- A new device uses the factory PIN configured in the firmware. The public Kconfig default is `123456`. Use the provisioned value for a customized device. A saved PIN persists across ordinary restarts and reflashing that preserves NVS. The configured factory value and the legacy factory value require a PIN change. The app gets the boolean requirement and the recovery GPIO through `GET_SECURITY_STATUS`. Treat the passkey as user input and keep PIN values out of client logs and analytics.
- `CHANGE_PIN` requires both PINs as six ASCII digit strings, with leading zeros preserved. On success the new PIN is durably staged. The firmware then allows about 6 seconds for the response before restarting. If the response is multipart, complete the `@NEXT` sequence promptly. On the next boot it revokes old bonds, commits the new PIN, and advertises when security is ready. Reconnect with the new PIN. If the phone keeps its prior bond, use the phone's Bluetooth settings to forget that device and pair again.
- For physical recovery, use the configured button at the device. Its default is GPIO4, active low with an internal pull-up. A continuous 10-second hold plus 50 ms of debounce triggers recovery by default, sampled every 20 ms. The hold is configurable from 1,000 to 60,000 ms. A release must be detected before rearming, including after boot. The firmware stages recovery, schedules a restart after about 400 ms, restores the configured factory PIN, revokes bonds, and requires another PIN change. The timetable and device identity are preserved. There is no remote PIN recovery command.
- Current firmware advertises while ready and disconnected. The M15 setup window, failed-attempt limit, and timed lockout policies are absent from this implementation. Invalid security storage or a pending change that fails to apply can keep BLE unavailable. Handle that as a connection, pairing, or provisioning problem.
- A lost acknowledgment can still leave a PIN change staged. Wait for reboot and check pairing and `GET_SECURITY_STATUS` before deciding whether to retry. The firmware never returns the PIN or bonding material in its JSON API.

## 4. Communication protocol

### JSON envelope and encoding

Send one UTF-8 JSON object with a case-sensitive string `cmd`. Use compact JSON, especially over BLE. Integers in this reference mean signed 32-bit JSON integers in ordinary decimal notation. Values such as `1.0`, `1e0`, `"1"`, and `true` fail integer-only validation. Booleans are the JSON literals `true` and `false`. Dates and times are strings. Respect the field-specific `null` rules. The parser accepts a maximum nesting depth of 10 and rejects invalid UTF-8, embedded NUL including `\u0000`, and trailing non-whitespace after the JSON value. Avoid duplicate keys. The handler rejects repeated keys that it looks up. Unrecognized fields are generally ignored.

Responses include `status` as `"success"` or `"error"` and `cmd` as a string. Some replies carry a human-readable `message`, a numeric `id`, or typed data. Parse the schema by command. Error replies can use `cmd:"UNKNOWN"` or `cmd:"SECURITY"`. `GET_TIME` uses `rtc_ready` and `datetime` to report clock failure. The protocol has no request ID, idempotency key, or unsolicited broadcasts of application changes. [Error envelopes and actions](#9-error-handling-reference).

| Transport or buffer | Limit or setting |
| --- | --- |
| Direct BLE write | 1–`min(negotiated MTU − 3, 244)` bytes per RX write, including a fragment or control token |
| BLE JSON request | 3,500 total bytes including all fragments, before JSON parsing |
| BLE notification and TX frame | `min(negotiated MTU − 3, 100)` bytes including a frame prefix |
| BLE JSON response | 12,000 total bytes, before framing |
| BLE RX queue | Four accepted writes waiting for the worker. Pace the client. |
| UART JSON | 115200 baud, 8N1. Send a JSON object followed by LF. CR bytes are dropped, so CRLF works. |
| UART JSON lengths | 1,200 request bytes and a 4,608-byte response buffer limit, excluding the LF delimiter |
| UART availability | Development mode with **Enable UART JSON commands**. It is mutually exclusive with **Enable SmartBell UART bench commands**. Production excludes the UART receivers. |

At MTU 23 the per-write and frame budgets are 20 bytes each. At MTU 247 they are 244 bytes for RX and 100 bytes for TX. Always count encoded UTF-8 bytes. Include the ASCII transfer prefix in the TX frame limit. UART may also print diagnostic log lines, so read complete lines and parse JSON replies separately.

### Multipart BLE requests

For a request that fits in one RX write, send the UTF-8 JSON bytes directly, without a newline or NUL terminator. For longer JSON, await the ATT response after writing each of these frames.

1. Write the ASCII token `@BEGIN` to open an assembly.
2. Write the raw UTF-8 bytes in chunks that fit the RX limit. The chunks have no sequence headers. BLE fragment boundaries may split a UTF-8 code point because decoding happens after reassembly.
3. Write `@END` to dispatch the assembled request once. Wait for a reply. Normal `@BEGIN` and data writes receive an ATT acknowledgment and no TX frame.
4. Write `@CANCEL` to abandon a transfer and return to idle on a normal authenticated session. Cancellation clears RX and TX transfer buffers and gives no TX reply. A fresh `@BEGIN` replaces an incomplete RX assembly when TX is idle. Control tokens are ASCII, case-sensitive, and matched after trimming surrounding whitespace.

A rejected or lost RX write can invalidate the whole assembly. Restart from a fresh `@BEGIN` after recovery. The worker discards incomplete request data after a sequence gap until it sees a valid boundary or the timeout expires. The RX idle limit defaults to 30 seconds and is configurable from 30 to 120 seconds. Expiry clears the assembly and emits no BLE timeout frame.

### Multipart BLE responses and TX read fallback

When the JSON fits in one TX frame, it arrives as that JSON. For a longer reply the ESP32 sends `@START:<total_bytes>`.

1. Parse the total as a byte count within the 12,000-byte response limit.
2. Send `@NEXT` once for each frame. Receive `@DATA:<sequence>:<raw_bytes>`. The first sequence is 1. Find the colon after the sequence and treat all remaining bytes as data, including any colons in the JSON.
3. Append each expected chunk exactly once. Keep its raw bytes, since UTF-8 code points may cross chunks. Once the byte count matches the advertised total, send one more `@NEXT` and wait for `@DONE`. Validate the length and then decode UTF-8 and JSON.
4. Leave the subscription active until the final frame. Disabling it mid-transfer invalidates queued writes and resets the transfer. The TX idle limit is 120 seconds measured from `@START` or the last data frame prepared. Firmware clears the transfer on expiry.

This simulated exchange shows a complete `GET_TIME` response at MTU 23. Each write and incoming frame fits the 20-byte ATT payload.

```text
App → {"cmd":"GET_TIME"}
Bell → @START:87
App → @NEXT
Bell → @DATA:1:{"status":"s
App → @NEXT
Bell → @DATA:2:uccess","cmd
App → @NEXT
Bell → @DATA:3:":"GET_TIME"
App → @NEXT
Bell → @DATA:4:,"rtc_ready"
App → @NEXT
Bell → @DATA:5::true,"datet
App → @NEXT
Bell → @DATA:6:ime":"2026-1
App → @NEXT
Bell → @DATA:7:2-17T08:30:0
App → @NEXT
Bell → @DATA:8:0"}
App → @NEXT
Bell → @DONE
```

An ATT write acknowledgment accepts the write for processing. It is separate from the outcome in the JSON reply. The firmware caches the current complete TX frame before attempting notification. An authenticated TX read returns that frame, even if notifications are disabled, congested, or fail. Read fallback can also return the previous frame or the initial `{"status":"ready"}`, because reading TX does not consume the cached value or advance the multipart sequence. Correlate notifications and reads with the expected command or data sequence. Seek the expected frame by reading before sending another `@NEXT`. Repeating `@NEXT` can advance past a lost chunk.

The server waits up to one second for local notification completion. After expiry it suspends notifications until a late completion or a new connection. This server timer is separate from the app's per-command deadlines. Set bounded deadlines for receiving a response or each multipart frame and use TX reads during those deadlines. After a missing write, invalid sequence, or exhausted deadline, cancel or reconnect and refresh authoritative state before retrying a mutation. During PIN restart grace, the firmware can still serve `@NEXT` and preserves the readable acknowledgment.

## 5. Complete command index

**Normal access** means authenticated BLE with the PIN-change requirement cleared. **Pairing complete** means authenticated BLE while setup is still permitted. UART JSON uses Development bench access and has no BLE PIN gate. The nine **Automatic profiles** commands require M24 enabled. **UART text** is the separate legacy diagnostic mode. The four multipart tokens are transport framing, covered in [Communication protocol](#4-communication-protocol).

| SN | Command | Category | Purpose | Authentication required | Supported transport | Section link |
| ---: | --- | --- | --- | --- | --- | --- |
| 1 | `GET_SECURITY_STATUS` | Security and PIN | Read the change-required flag and recovery GPIO | Pairing complete on BLE | BLE | [Details](#get_security_status) |
| 2 | `CHANGE_PIN` | Security and PIN | Stage a replacement pairing PIN and restart | Pairing complete on BLE | BLE | [Details](#change_pin) |
| 3 | `GET_TIME` | RTC and time | Read the validated local RTC clock | Pairing complete on BLE | BLE, UART JSON | [Details](#get_time) |
| 4 | `SYNC_RTC` | RTC and time | Write and verify a local RTC time | Normal access on BLE | BLE, UART JSON | [Details](#sync_rtc) |
| 5 | `TEST_BELL` | Manual bell | Start a timed relay and LED pulse | Normal access on BLE | BLE, UART JSON | [Details](#test_bell) |
| 6 | `STOP_BELL` | Manual bell | Stop the current bell and clear pending rings | Normal access on BLE | BLE, UART JSON | [Details](#stop_bell) |
| 7 | `GET_SCHEDULES` | Bell schedules | List the effective profile, one profile, or all schedules | Normal access on BLE | BLE, UART JSON | [Details](#get_schedules) |
| 8 | `ADD_SCHEDULE` | Bell schedules | Create a weekly or date-specific bell schedule | Normal access on BLE | BLE, UART JSON | [Details](#add_schedule) |
| 9 | `UPDATE_SCHEDULE` | Bell schedules | Edit, move, enable, or disable a schedule by ID | Normal access on BLE | BLE, UART JSON | [Details](#update_schedule) |
| 10 | `DELETE_SCHEDULE` | Bell schedules | Delete a schedule by ID | Normal access on BLE | BLE, UART JSON | [Details](#delete_schedule) |
| 11 | `CLEAR_SCHEDULES` | Bell schedules | Clear every profile's bell schedules | Normal access on BLE | BLE, UART JSON | [Details](#clear_schedules) |
| 12 | `GET_PROFILES` | Profiles | List profiles and their schedule counts | Normal access on BLE | BLE, UART JSON | [Details](#get_profiles) |
| 13 | `ADD_PROFILE` | Profiles | Create a profile | Normal access on BLE | BLE, UART JSON | [Details](#add_profile) |
| 14 | `UPDATE_PROFILE` | Profiles | Edit or enable a profile | Normal access on BLE | BLE, UART JSON | [Details](#update_profile) |
| 15 | `SET_ACTIVE_PROFILE` | Profiles | Select the profile manually and save it as the fallback | Normal access on BLE | BLE, UART JSON | [Details](#set_active_profile) |
| 16 | `DELETE_PROFILE` | Profiles | Delete an unused profile | Normal access on BLE | BLE, UART JSON | [Details](#delete_profile) |
| 17 | `GET_HOLIDAYS` | Holidays and vacations | List holiday dates and vacation ranges | Normal access on BLE | BLE, UART JSON | [Details](#get_holidays) |
| 18 | `ADD_HOLIDAY` | Holidays and vacations | Create a holiday or vacation | Normal access on BLE | BLE, UART JSON | [Details](#add_holiday) |
| 19 | `UPDATE_HOLIDAY` | Holidays and vacations | Edit, enable, or disable a holiday or vacation | Normal access on BLE | BLE, UART JSON | [Details](#update_holiday) |
| 20 | `DELETE_HOLIDAY` | Holidays and vacations | Delete a holiday or vacation | Normal access on BLE | BLE, UART JSON | [Details](#delete_holiday) |
| 21 | `CLEAR_HOLIDAYS` | Holidays and vacations | Clear all holidays and vacations | Normal access on BLE | BLE, UART JSON | [Details](#clear_holidays) |
| 22 | `GET_DEFAULT_PROFILE` | Automatic profiles | Read the saved fallback profile | Normal access on BLE | BLE, UART JSON | [Details](#get_default_profile) |
| 23 | `SET_DEFAULT_PROFILE` | Automatic profiles | Save the fallback profile while preserving a timed selection | Normal access on BLE | BLE, UART JSON | [Details](#set_default_profile) |
| 24 | `ADD_PROFILE_SCHEDULE` | Automatic profiles | Create a timed activation and assign its ID | Normal access on BLE | BLE, UART JSON | [Details](#add_profile_schedule) |
| 25 | `GET_PROFILE_SCHEDULES` | Automatic profiles | List activation periods by ID with pagination | Normal access on BLE | BLE, UART JSON | [Details](#get_profile_schedules) |
| 26 | `GET_PROFILE_SCHEDULE` | Automatic profiles | Read one activation by ID | Normal access on BLE | BLE, UART JSON | [Details](#get_profile_schedule) |
| 27 | `UPDATE_PROFILE_SCHEDULE` | Automatic profiles | Edit one activation period | Normal access on BLE | BLE, UART JSON | [Details](#update_profile_schedule) |
| 28 | `ENABLE_PROFILE_SCHEDULE` | Automatic profiles | Enable or disable an activation period | Normal access on BLE | BLE, UART JSON | [Details](#enable_profile_schedule) |
| 29 | `DELETE_PROFILE_SCHEDULE` | Automatic profiles | Delete an activation period | Normal access on BLE | BLE, UART JSON | [Details](#delete_profile_schedule) |
| 30 | `GET_PROFILE_SCHEDULER_STATUS` | Automatic profiles | Read clock validity and default, effective, and upcoming selections | Normal access on BLE | BLE, UART JSON | [Details](#get_profile_scheduler_status) |
| 31 | `1` | Bench diagnostics | Pulse the outputs for one second | Physical serial access | UART text | [Details](#bench-1) |
| 32 | `3` | Bench diagnostics | Pulse the outputs for three seconds | Physical serial access | UART text | [Details](#bench-3) |
| 33 | `5` | Bench diagnostics | Pulse the outputs for five seconds | Physical serial access | UART text | [Details](#bench-5) |
| 34 | `s` | Bench diagnostics | Stop the active output | Physical serial access | UART text | [Details](#bench-s) |
| 35 | `?` | Bench diagnostics | Report whether the bell is active | Physical serial access | UART text | [Details](#bench-ringing) |
| 36 | `i` | Bench diagnostics | Exercise a duration below the lower bound | Physical serial access | UART text | [Details](#bench-i) |
| 37 | `o` | Bench diagnostics | Exercise a duration above the upper bound | Physical serial access | UART text | [Details](#bench-o) |
| 38 | `RTC_READ` | Bench diagnostics | Log validated local time and weekday | Physical serial access | UART text | [Details](#bench-rtc_read) |
| 39 | `RTC_STATUS` | Bench diagnostics | Log detailed clock validity | Physical serial access | UART text | [Details](#bench-rtc_status) |
| 40 | `RTC_PROBE` | Bench diagnostics | Probe the DS3231 | Physical serial access | UART text | [Details](#bench-rtc_probe) |
| 41 | `RTC_SET` | Bench diagnostics | Set and verify the local clock | Physical serial access | UART text | [Details](#bench-rtc_set) |

## 6. Detailed command reference

All examples below use illustrative data and the current firmware handlers with simulated hardware. The JSON blocks are individual wire messages. The read examples assume a board with profile `1` named `Default`, profile `2` named `Exam`, and other sample records. Use free IDs and future dates when testing on your bench. Each success reply describes the expected state for its own request. The examples are independent unless a workflow explicitly chains them.

### Device information and system status

Use the service UUID and the public [Status characteristic](#gatt-attributes) for BLE recognition. `GET_TIME` reports the RTC, `GET_SECURITY_STATUS` reports PIN setup state, and `GET_PROFILE_SCHEDULER_STATUS` reports timed selection. There is no standalone JSON command for the firmware version, hardware metadata, physical bell status, or full device identity. The legacy UART `?` and `RTC_STATUS` [diagnostics](#development-uart-text-diagnostics) report local bell and RTC information in their separate bench mode.

### Security and PIN management

These commands use authenticated BLE, including the mandatory setup phase. Development UART JSON treats both names as unknown.

#### `GET_SECURITY_STATUS`

Read whether the device still requires a new PIN and identify its configured recovery GPIO.

**Access** Authenticated encrypted BLE, including during mandatory PIN change.

| Field | Data type | Required | Allowed values | Default value | Description |
| --- | --- | --- | --- | --- | --- |
| `cmd` | String | Yes | `GET_SECURITY_STATUS` | — | Exact command name. |

**Request**

```json
{"cmd":"GET_SECURITY_STATUS"}
```

**Success**

```json
{"status":"success","cmd":"GET_SECURITY_STATUS","pin_change_required":true,"reset_gpio":4}
```

`pin_change_required` is a boolean. `reset_gpio` is the numeric GPIO selected in the firmware build. An already configured device normally returns `false`.

**Example error** The same request over Development UART JSON. The authenticated BLE handler itself returns success. Failed pre-authentication GATT access produces no JSON.

```json
{"status":"error","cmd":"GET_SECURITY_STATUS","message":"Unknown command"}
```

**Validation, persistence, and app behavior** This read does not alter security state. Use it after connecting, after a PIN-change reboot, and after physical recovery to decide whether to show the setup screen.

#### `CHANGE_PIN`

Validate the current PIN and stage a new pairing PIN.

**Access** Authenticated encrypted BLE, including during mandatory PIN change.

| Field | Data type | Required | Allowed values | Default value | Description |
| --- | --- | --- | --- | --- | --- |
| `cmd` | String | Yes | `CHANGE_PIN` | — | Exact command name. |
| `current_pin` | String | Yes | Exactly six ASCII digits `0`–`9` | — | PIN the user currently uses to pair. |
| `new_pin` | String | Yes | Exactly six ASCII digits, different from the current and factory PINs | — | Requested next PIN. Preserve any leading zero. |

**Request**

```json
{"cmd":"CHANGE_PIN","current_pin":"123456","new_pin":"654321"}
```

**Success**

```json
{"status":"success","cmd":"CHANGE_PIN","message":"PIN staged; rebooting"}
```

`message` confirms the pending change was saved. The response includes no credential fields.

**Example error** The current PIN is incorrect.

```json
{"status":"error","cmd":"CHANGE_PIN","message":"Current PIN incorrect"}
```

**Validation, persistence, and app behavior** Use strings for both PINs. The current PIN must match the active credential. The new PIN must differ from it and from both the configured factory value and the legacy factory value. Success saves a staged record and starts an approximately six-second restart after response handling. Complete the reply, expect disconnection, and reconnect through the normal PIN workflow. The new PIN and bond revocation take effect on reboot. Other errors include `Use 6-digit PIN strings`, `Invalid six-digit PIN`, `New PIN must differ`, `Choose a non-default PIN`, `Unable to stage PIN in flash`, `Security NVS unavailable`, and `Reboot already scheduled`.

### RTC and time synchronization

#### `GET_TIME`

Read the validated DS3231 local clock.

**Access** Authenticated encrypted BLE, including during mandatory PIN change. Also available over Development UART JSON.

| Field | Data type | Required | Allowed values | Default value | Description |
| --- | --- | --- | --- | --- | --- |
| `cmd` | String | Yes | `GET_TIME` | — | Exact command name. |

**Request**

```json
{"cmd":"GET_TIME"}
```

**Success**

```json
{"status":"success","cmd":"GET_TIME","rtc_ready":true,"datetime":"2026-12-17T08:30:00"}
```

`rtc_ready` is a boolean. A valid `datetime` is a local `YYYY-MM-DDTHH:MM:SS` string. When the RTC is unavailable, invalid, or unverified, `rtc_ready` is false and `datetime` is JSON `null`.

**Example error** The clock cannot provide validated time.

```json
{"status":"error","cmd":"GET_TIME","rtc_ready":false,"datetime":null}
```

**Validation, persistence, and app behavior** This read leaves NVS and the RTC unchanged. Neither the success nor the RTC-error reply has a `message` or weekday field. Use the RTC reading for the device's current time and render ticking time locally if the UI needs second-by-second updates.

#### `SYNC_RTC`

Set the DS3231 to the supplied local calendar date and time.

**Access** Authenticated encrypted BLE after PIN setup, or Development UART JSON.

| Field | Data type | Required | Allowed values | Default value | Description |
| --- | --- | --- | --- | --- | --- |
| `cmd` | String | Yes | `SYNC_RTC` | — | Exact command name. |
| `datetime` | String | Yes | `YYYY-MM-DDTHH:MM:SS` in 2000–2099, valid Gregorian calendar time | — | Set the device's local wall clock with a capital T separator. |

**Request**

```json
{"cmd":"SYNC_RTC","datetime":"2026-12-17T08:30:00"}
```

**Success**

```json
{"status":"success","cmd":"SYNC_RTC","message":"DS3231 RTC synchronized to supplied local date/time"}
```

`message` acknowledges the RTC write and verification.

**Example error** The value has a space instead of the required T separator.

```json
{"status":"error","cmd":"SYNC_RTC","message":"Invalid local datetime; use YYYY-MM-DDTHH:MM:SS"}
```

**Validation, persistence, and app behavior** The firmware checks the calendar, writes the time and weekday to the DS3231, verifies readback, and clears and verifies the oscillator-stop flag when needed. It writes RTC registers rather than a timetable NVS key. A missing or non-string field returns `datetime is required: YYYY-MM-DDTHH:MM:SS`. A bus or verification failure returns `Unable to synchronize DS3231 RTC`. The scheduler reevaluates timed profile selection after a sync and skips replay of the minute being set. Get the phone's local time with seconds and omit offsets, fractional seconds, and UTC markers.

### Manual bell control

#### `TEST_BELL`

Immediately pulse the relay and LED for the requested duration.

**Access** Authenticated encrypted BLE after PIN setup, or Development UART JSON.

| Field | Data type | Required | Allowed values | Default value | Description |
| --- | --- | --- | --- | --- | --- |
| `cmd` | String | Yes | `TEST_BELL` | — | Exact command name. |
| `duration` | Integer | Yes | 1,000–60,000 inclusive | — | Pulse duration in milliseconds. |

**Request**

```json
{"cmd":"TEST_BELL","duration":3000}
```

**Success**

```json
{"status":"success","cmd":"TEST_BELL","message":"Manual LED test started"}
```

`message` is the legacy acknowledgment. The physical relay and LED are both controlled.

**Example error** The duration is below the minimum.

```json
{"status":"error","cmd":"TEST_BELL","message":"duration must be 1000..60000 milliseconds"}
```

**Validation, persistence, and app behavior** The independent timer ends the pulse. A second start while ringing returns `Bell is already ringing`. `Unable to start bell` reports output or timer failure. This is an immediate hardware operation with no NVS write or scheduled event. It remains available during holiday and vacation suppression. Request a pulse only after an explicit operator action. Use `STOP_BELL` to end it early.

#### `STOP_BELL`

Stop the current manual or automatic bell and clear any pending automatic rings.

**Access** Authenticated encrypted BLE after PIN setup, or Development UART JSON.

| Field | Data type | Required | Allowed values | Default value | Description |
| --- | --- | --- | --- | --- | --- |
| `cmd` | String | Yes | `STOP_BELL` | — | Exact command name. |

**Request**

```json
{"cmd":"STOP_BELL"}
```

**Success**

```json
{"status":"success","cmd":"STOP_BELL","message":"Bell stopped and pending rings cleared"}
```

`message` confirms the stop. Scheduler-enabled builds clear pending rings. A build without the scheduler uses the same success text when stopping the output.

**Example error** The output driver failed to stop. This error shape is verified from source.

```json
{"status":"error","cmd":"STOP_BELL","message":"Unable to stop bell"}
```

**Validation, persistence, and app behavior** An already idle, initialized output can return success. This is a relay and timer operation. Stored schedules and future evaluation continue to apply. `Unable to stop bell` indicates that the app should ask the operator to check the output.

### Bell schedules

A schedule belongs to one profile and uses a globally unique client-assigned ID. A `WEEKLY` record uses weekday numbers in `days`. A `DATES` record uses full local dates in `dates`. Both use `time` at minute precision and `duration` in milliseconds. Weekly and date-specific schedules use the same commands. [Schedule record format](#schedule-record-format).

#### `GET_SCHEDULES`

List the effective profile's schedules, a selected profile's schedules, or the full timetable.

**Access** Authenticated encrypted BLE after PIN setup, or Development UART JSON.

| Field | Data type | Required | Allowed values | Default value | Description |
| --- | --- | --- | --- | --- | --- |
| `cmd` | String | Yes | `GET_SCHEDULES` | — | Exact command name. |
| `profile_id` | Integer or null | No | Existing positive profile ID when filtering | Effective active profile | Null or omission selects the effective profile in filtered mode. |
| `all` | Boolean or null | No | `true` or `false` | `false` | True selects all profiles. A supplied `profile_id` still goes through type validation. |

**Request**

```json
{"cmd":"GET_SCHEDULES"}
```

**Success**

```json
{"status":"success","cmd":"GET_SCHEDULES","message":"Schedules loaded from ESP32 memory","active_profile_id":1,"profile_id":1,"count":1,"schedules":[{"id":101,"profile_id":1,"name":"First bell","type":"WEEKLY","days":[1,3,5],"time":"09:00","duration":3000,"enabled":true}]}
```

`active_profile_id` is the effective profile ID. `profile_id` is the positive filter ID and appears only for filtered reads. `count` is the array length. `schedules` holds the complete [schedule records](#schedule-record-format). `message` is present on this successful list.

**Example error** A positive filter ID refers to a nonexistent profile. The failure echoes it as `id`.

```json
{"status":"error","cmd":"GET_SCHEDULES","message":"Profile not found","id":999}
```

**Validation, persistence, and app behavior** This read uses the current RAM snapshot. Explicit filtering can show an inactive profile's timetable. Wrong types return `all must be boolean` or `profile_id must be integer`. An unavailable store returns `Unable to load schedules from flash`. Memory failure returns `Unable to list schedules: not enough RAM`. Fetch with an explicit `profile_id` when a user's editor is already scoped to a profile. Use `all:true` when allocating a new globally unique schedule ID.

**All profiles example**

```json
{"cmd":"GET_SCHEDULES","all":true}
```

```json
{"status":"success","cmd":"GET_SCHEDULES","message":"Schedules loaded from ESP32 memory","active_profile_id":1,"count":2,"schedules":[{"id":101,"profile_id":1,"name":"First bell","type":"WEEKLY","days":[1,3,5],"time":"09:00","duration":3000,"enabled":true},{"id":102,"profile_id":2,"name":"Exam bell","type":"DATES","dates":["2026-12-20"],"time":"08:00","duration":2000,"enabled":true}]}
```

**Explicit profile filter example**

```json
{"cmd":"GET_SCHEDULES","profile_id":2}
```

```json
{"status":"success","cmd":"GET_SCHEDULES","message":"Schedules loaded from ESP32 memory","active_profile_id":1,"profile_id":2,"count":1,"schedules":[{"id":102,"profile_id":2,"name":"Exam bell","type":"DATES","dates":["2026-12-20"],"time":"08:00","duration":2000,"enabled":true}]}
```

#### `ADD_SCHEDULE`

Create one weekly or date-specific bell schedule.

**Access** Authenticated encrypted BLE after PIN setup, or Development UART JSON.

| Field | Data type | Required | Allowed values | Default value | Description |
| --- | --- | --- | --- | --- | --- |
| `cmd` | String | Yes | `ADD_SCHEDULE` | — | Exact command name. |
| `id` | Integer | Yes | 1–2,147,483,647, unique across all profiles | — | Client-generated bell schedule ID. |
| `profile_id` | Integer | Conditional | Existing positive profile ID | Effective active profile if implicit scope is available | Required when M24 activation rows exist or activation storage is unavailable. Supply it for unambiguous ownership. |
| `type` | String | Yes | `WEEKLY` or `DATES` | — | Controls which occurrence field the request needs. |
| `days` | Array of integers | For WEEKLY | Nonempty array with each element 0–6 | — | Sun is 0. Duplicates collapse to the same day. Omit it for DATES. |
| `dates` | Array of strings | For DATES | 1–10 distinct valid `YYYY-MM-DD` dates | — | Duplicates are folded. Omit it for WEEKLY. |
| `time` | String | Yes | Local 24-hour `HH:MM` | — | Ringing minute. |
| `duration` | Integer | Yes | 1,000–60,000 inclusive | — | Ringing duration in milliseconds. |
| `name` | String | No | 1–24 UTF-8 bytes | `Bell` | Display name. |
| `enabled` | Boolean | No | `true` or `false` | `true` | Whether the schedule can ring. |

**Request**

```json
{"cmd":"ADD_SCHEDULE","id":103,"profile_id":1,"name":"Morning bell","type":"WEEKLY","days":[1,3,5],"time":"08:45","duration":2500}
```

**Success**

```json
{"status":"success","cmd":"ADD_SCHEDULE","message":"Schedule 103 added and saved to flash","id":103}
```

`id` echoes the created bell schedule ID. `message` reports persistence.

**Example error** The ID is already used by a bell schedule.

```json
{"status":"error","cmd":"ADD_SCHEDULE","message":"Schedule ID already exists","id":101}
```

**Validation, persistence, and app behavior** The target must exist. A disabled or inactive profile may own a saved bell schedule. A new record is validated and committed in `smartbell/list` before success. Adding a schedule leaves the relay idle and skips that schedule for the current minute when the scheduler is running. Use an explicit owner and check the full timetable for ID collisions. A lost acknowledgment can be reconciled by reading that ID in the timetable.

**Date-specific schedule example**

```json
{"cmd":"ADD_SCHEDULE","id":104,"profile_id":2,"name":"Practical exam","type":"DATES","dates":["2026-12-21","2026-12-23"],"time":"08:15","duration":2500}
```

```json
{"status":"success","cmd":"ADD_SCHEDULE","message":"Schedule 104 added and saved to flash","id":104}
```

#### `UPDATE_SCHEDULE`

Edit a bell schedule by ID, including toggling its enabled state.

**Access** Authenticated encrypted BLE after PIN setup, or Development UART JSON.

| Field | Data type | Required | Allowed values | Default value | Description |
| --- | --- | --- | --- | --- | --- |
| `cmd` | String | Yes | `UPDATE_SCHEDULE` | — | Exact command name. |
| `id` | Integer | Yes | Existing positive schedule ID | — | Identifies one record globally. |
| `profile_id` | Integer | No | Existing positive profile ID | Keep owner | Specify a new profile to move the schedule. |
| `expected_profile_id` | Integer | Conditional with M24 | Positive integer equal to the stored owner | No expected-owner check | Required when moving a schedule while explicit scope is enforced. The field may also guard any update when the feature is enabled. |
| `type` | String | No | `WEEKLY` or `DATES` | Keep current type | Changing the type requires the occurrence field for the new type. |
| `days` | Array of integers | When supplying or converting to WEEKLY | Nonempty array, each 0–6 | Keep existing weekly days | Replaces the day set when supplied. |
| `dates` | Array of strings | When supplying or converting to DATES | 1–10 distinct `YYYY-MM-DD` strings | Keep existing dates | Replaces the date set when supplied. |
| `time` | String | No | `HH:MM` | Keep current time | Local ringing minute. |
| `duration` | Integer | No | 1,000–60,000 inclusive | Keep current duration | Milliseconds. |
| `name` | String | No | 1–24 UTF-8 bytes | Keep current name | Display name. |
| `enabled` | Boolean | No | `true` or `false` | Keep current state | Send just the ID and this field to toggle. |

**Request**

```json
{"cmd":"UPDATE_SCHEDULE","id":101,"enabled":false}
```

**Success**

```json
{"status":"success","cmd":"UPDATE_SCHEDULE","message":"Schedule 101 updated and saved to flash","id":101}
```

`id` echoes the edited record. `message` reports the outcome.

**Example error** The request tries to move this record while M24 requires an explicit expected owner.

```json
{"status":"error","cmd":"UPDATE_SCHEDULE","message":"Moving a schedule requires expected_profile_id when profile activation periods are configured","id":101}
```

**Validation, persistence, and app behavior** The update retains omitted values. Explicit `null` is treated as omission for the standard schedule patch fields. A supplied M24 `expected_profile_id` must be a positive integer, including when the owner stays the same. If its value differs from the current owner, the error is `Schedule no longer belongs to expected_profile_id`. Changes commit to NVS. The scheduler clears pending work for the edited ID and skips it for the edit minute. A pulse already in progress can complete on its existing timer. Keep the editor tied to the stored ID and owner across profile switches.

**Intentional move with an expected owner**

```json
{"cmd":"UPDATE_SCHEDULE","id":101,"expected_profile_id":1,"profile_id":2}
```

```json
{"status":"success","cmd":"UPDATE_SCHEDULE","message":"Schedule 101 updated and saved to flash","id":101}
```

#### `DELETE_SCHEDULE`

Delete one bell schedule by its globally unique ID.

**Access** Authenticated encrypted BLE after PIN setup, or Development UART JSON.

| Field | Data type | Required | Allowed values | Default value | Description |
| --- | --- | --- | --- | --- | --- |
| `cmd` | String | Yes | `DELETE_SCHEDULE` | — | Exact command name. |
| `id` | Integer | Yes | Existing positive schedule ID | — | ID returned or read from the timetable. |

**Request**

```json
{"cmd":"DELETE_SCHEDULE","id":102}
```

**Success**

```json
{"status":"success","cmd":"DELETE_SCHEDULE","message":"Schedule 102 deleted from flash","id":102}
```

`id` echoes the deleted ID. `message` reports persistence.

**Example error** The schedule ID is absent.

```json
{"status":"error","cmd":"DELETE_SCHEDULE","message":"Schedule ID not found","id":999}
```

**Validation, persistence, and app behavior** Deletes the record from `smartbell/list`. With the scheduler running, deletion clears pending automatic work, stops an in-progress automatic ring, and skips automatic matching for the edit minute. A manual pulse retains its timer. After a lost reply, list the record's owner before deciding whether to retry.

#### `CLEAR_SCHEDULES`

Remove every bell schedule across all profiles.

**Access** Authenticated encrypted BLE after PIN setup, or Development UART JSON.

| Field | Data type | Required | Allowed values | Default value | Description |
| --- | --- | --- | --- | --- | --- |
| `cmd` | String | Yes | `CLEAR_SCHEDULES` | — | Exact command name. |
| `confirm` | Boolean | Yes | `true` | — | Required destructive-action confirmation. |

**Request**

```json
{"cmd":"CLEAR_SCHEDULES","confirm":true}
```

**Success**

```json
{"status":"success","cmd":"CLEAR_SCHEDULES","message":"All schedules deleted from flash"}
```

`message` confirms the clear. There is no record `id` in this reply.

**Example error** The confirmation is false or missing.

```json
{"status":"error","cmd":"CLEAR_SCHEDULES","message":"Use confirm:true to erase all schedules"}
```

**Validation, persistence, and app behavior** Commits an empty bell schedule list. The scheduler clears pending and duplicate tracking for the removed records, stops an in-progress automatic bell, and skips the edit minute. Profiles, holiday records, and timed activations keep their data. Ask for operator confirmation and refresh the complete schedule list and profile counts.

### Profiles

A profile groups schedules. The factory profile is ID 1 with name `Default`. The saved default can be another enabled profile. The effective profile can change on the RTC when a timed activation applies. Both states are visible through [M24 status](#get_profile_scheduler_status).

#### `GET_PROFILES`

List stored profiles, their enabled state, and how many bell schedules each owns.

**Access** Authenticated encrypted BLE after PIN setup, or Development UART JSON.

| Field | Data type | Required | Allowed values | Default value | Description |
| --- | --- | --- | --- | --- | --- |
| `cmd` | String | Yes | `GET_PROFILES` | — | Exact command name. |

**Request**

```json
{"cmd":"GET_PROFILES"}
```

**Success**

```json
{"status":"success","cmd":"GET_PROFILES","active_profile_id":1,"count":4,"profiles":[{"id":1,"name":"Default","description":"","enabled":true,"schedule_count":1},{"id":2,"name":"Exam","description":"","enabled":true,"schedule_count":1},{"id":3,"name":"Winter","description":"","enabled":true,"schedule_count":0},{"id":4,"name":"Spare","description":"","enabled":true,"schedule_count":0}]}
```

`active_profile_id` is the effective profile. `count` is the length of `profiles`. Each profile has numeric `id`, strings `name` and `description`, boolean `enabled`, and numeric `schedule_count` counting all bell schedules in that profile.

**Example error** The profile store is unavailable.

```json
{"status":"error","cmd":"GET_PROFILES","message":"Unable to load profiles from flash"}
```

**Validation, persistence, and app behavior** Reads the RAM snapshot and verifies that schedule counts can be computed. It may return `Unable to verify profile schedules` if the schedule store cannot provide counts, or `Unable to list profiles: not enough RAM` on allocation failure. Use the returned IDs to filter timetable requests and refresh after changes. Read `GET_DEFAULT_PROFILE` separately when displaying the saved fallback.

#### `ADD_PROFILE`

Create a new, initially empty profile.

**Access** Authenticated encrypted BLE after PIN setup, or Development UART JSON.

| Field | Data type | Required | Allowed values | Default value | Description |
| --- | --- | --- | --- | --- | --- |
| `cmd` | String | Yes | `ADD_PROFILE` | — | Exact command name. |
| `id` | Integer | Yes | 1–2,147,483,647, unique among profiles | — | Client-assigned profile ID. The factory ID 1 already exists. |
| `name` | String | Yes | 1–24 UTF-8 bytes | — | Profile display name. |
| `description` | String | No | 0–64 UTF-8 bytes | Empty string | Optional descriptive text. |
| `enabled` | Boolean | No | `true` or `false` | `true` | Disabled profiles are ineligible for selection. |

**Request**

```json
{"cmd":"ADD_PROFILE","id":5,"name":"Assembly","description":"Assembly timetable"}
```

**Success**

```json
{"status":"success","cmd":"ADD_PROFILE","message":"Profile created and saved to flash","id":5}
```

`id` identifies the new profile. `message` reports the save.

**Example error** The profile ID is already used.

```json
{"status":"error","cmd":"ADD_PROFILE","message":"Profile ID already exists","id":2}
```

**Validation, persistence, and app behavior** The firmware commits the profile to `smartbell/profiles`. Creation leaves the current selection alone. Profiles have a fixed capacity of eight, including the factory profile. Use `GET_PROFILES` to choose a free ID. Names and descriptions are display text and IDs are the record keys.

#### `UPDATE_PROFILE`

Edit a profile's display fields or enabled state.

**Access** Authenticated encrypted BLE after PIN setup, or Development UART JSON.

| Field | Data type | Required | Allowed values | Default value | Description |
| --- | --- | --- | --- | --- | --- |
| `cmd` | String | Yes | `UPDATE_PROFILE` | — | Exact command name. |
| `id` | Integer | Yes | Existing positive profile ID | — | Target profile. |
| `name` | String | No | 1–24 UTF-8 bytes | Keep current name | New display name. |
| `description` | String | No | 0–64 UTF-8 bytes | Keep current description | Use the empty string to clear it. |
| `enabled` | Boolean | No | `true` or `false` | Keep current state | The effective and saved default profiles must remain enabled. |

**Request**

```json
{"cmd":"UPDATE_PROFILE","id":2,"name":"Examination"}
```

**Success**

```json
{"status":"success","cmd":"UPDATE_PROFILE","message":"Profile updated and saved to flash","id":2}
```

`id` echoes the updated profile.

**Example error** The target is the effective profile and cannot be disabled.

```json
{"status":"error","cmd":"UPDATE_PROFILE","message":"Cannot disable the active profile","id":1}
```

**Validation, persistence, and app behavior** Omitted or null optional fields retain their values. A successful change commits to NVS. With M24 enabled, disabling an inactive profile leaves its activation records stored and makes them ineligible. Enabling it can make one of its periods eligible immediately. The saved default also gives `Cannot disable the default profile` when it is a different profile from the effective selection.

#### `SET_ACTIVE_PROFILE`

Manually select and persist an enabled profile as the fallback and effective selection.

**Access** Authenticated encrypted BLE after PIN setup, or Development UART JSON.

| Field | Data type | Required | Allowed values | Default value | Description |
| --- | --- | --- | --- | --- | --- |
| `cmd` | String | Yes | `SET_ACTIVE_PROFILE` | — | Exact command name. |
| `id` | Integer | Yes | Existing enabled positive profile ID | — | Profile to select. This command uses `id`. |

**Request**

```json
{"cmd":"SET_ACTIVE_PROFILE","id":2}
```

**Success**

```json
{"status":"success","cmd":"SET_ACTIVE_PROFILE","message":"Active profile changed and saved to flash","id":2}
```

`id` is the profile selected and saved at the time of the operation.

**Example error** An M24 period currently controls the effective selection.

```json
{"status":"error","cmd":"SET_ACTIVE_PROFILE","message":"A profile activation is active; use SET_DEFAULT_PROFILE","id":1}
```

**Validation, persistence, and app behavior** Saves `smartbell/profiles.active_profile_id`. During an eligible activation this command returns the conflict above. Use `SET_DEFAULT_PROFILE` to edit the fallback during that window. A real manual switch discards old pending automatic work and stops its current automatic pulse. The existing manual bell timer is independent. Refresh `GET_PROFILES` and the selected schedule view after a successful switch.

#### `DELETE_PROFILE`

Delete an unreferenced profile.

**Access** Authenticated encrypted BLE after PIN setup, or Development UART JSON.

| Field | Data type | Required | Allowed values | Default value | Description |
| --- | --- | --- | --- | --- | --- |
| `cmd` | String | Yes | `DELETE_PROFILE` | — | Exact command name. |
| `id` | Integer | Yes | Existing positive profile ID other than the protected factory or saved default | — | Profile to delete. |

**Request**

```json
{"cmd":"DELETE_PROFILE","id":4}
```

**Success**

```json
{"status":"success","cmd":"DELETE_PROFILE","message":"Profile deleted from flash","id":4}
```

`id` echoes the deleted profile.

**Example error** An activation period references the target.

```json
{"status":"error","cmd":"DELETE_PROFILE","message":"Profile is referenced by an activation period","id":3}
```

**Validation, persistence, and app behavior** Factory ID 1 cannot be deleted. To remove the saved default, first save another enabled profile. Remove or move all associated schedules and delete all activation references, even expired or disabled periods. M24 blocks deletion when its references cannot be verified. Successful deletion persists the profile list and never cascades to schedules or activation records.

### Holidays and vacations

A `HOLIDAY` record stores explicit full dates. A `VACATION` record stores a date range including both endpoints. One shared list and command family manages both. On an enabled covered date the rules suppress automatic bells for every profile while timed profile selection can still advance. Explicit `TEST_BELL` remains available. [Closure record format](#closure-record-format).

#### `GET_HOLIDAYS`

Read all holidays and vacations in the shared store.

**Access** Authenticated encrypted BLE after PIN setup, or Development UART JSON.

| Field | Data type | Required | Allowed values | Default value | Description |
| --- | --- | --- | --- | --- | --- |
| `cmd` | String | Yes | `GET_HOLIDAYS` | — | Exact command name. |

**Request**

```json
{"cmd":"GET_HOLIDAYS"}
```

**Success**

```json
{"status":"success","cmd":"GET_HOLIDAYS","count":2,"holidays":[{"id":201,"name":"School holiday","type":"HOLIDAY","dates":["2026-12-25"],"enabled":true},{"id":202,"name":"Winter break","type":"VACATION","start_date":"2027-01-01","end_date":"2027-01-05","enabled":true}]}
```

`count` is the length of `holidays`. Each item contains `id`, `name`, `type`, `enabled`, and the date fields appropriate for its type. See the [closure record format](#closure-record-format). An empty list is `[]`.

**Example error** Holiday storage could not be loaded.

```json
{"status":"error","cmd":"GET_HOLIDAYS","message":"Unable to load holidays from flash"}
```

**Validation, persistence, and app behavior** Reads the RAM snapshot without changing the timetable. Reload this list after an edit. Keep disabled records in the editor and mark them inactive.

#### `ADD_HOLIDAY`

Create one holiday or vacation record.

**Access** Authenticated encrypted BLE after PIN setup, or Development UART JSON.

| Field | Data type | Required | Allowed values | Default value | Description |
| --- | --- | --- | --- | --- | --- |
| `cmd` | String | Yes | `ADD_HOLIDAY` | — | Exact command name. |
| `id` | Integer | Yes | 1–2,147,483,647, unique across holidays and vacations | — | Client-assigned closure ID. |
| `name` | String | Yes | 1–24 UTF-8 bytes | — | Display name. |
| `type` | String | Yes | `HOLIDAY` or `VACATION` | — | Choose a date list or an inclusive period. |
| `dates` | Array of strings | For HOLIDAY | 1–10 distinct valid `YYYY-MM-DD` dates | — | Dates to suppress. Omit for VACATION. |
| `start_date` | String | For VACATION | Valid `YYYY-MM-DD` | — | First suppressed date. Omit for HOLIDAY. |
| `end_date` | String | For VACATION | Valid `YYYY-MM-DD`, at or after `start_date` | — | Last suppressed date. Omit for HOLIDAY. |
| `enabled` | Boolean | No | `true` or `false` | `true` | Only enabled closures can suppress a bell. |

**Request**

```json
{"cmd":"ADD_HOLIDAY","id":203,"name":"School closure","type":"HOLIDAY","dates":["2026-12-27"]}
```

**Success**

```json
{"status":"success","cmd":"ADD_HOLIDAY","message":"Holiday/vacation added and saved to flash","id":203}
```

`id` echoes the closure ID. The success message is shared by both types.

**Example error** A holiday supplies an empty date list.

```json
{"status":"error","cmd":"ADD_HOLIDAY","message":"HOLIDAY needs at least one date","id":203}
```

**Validation, persistence, and app behavior** Both types share a capacity of 20 records. Duplicate dates inside one holiday collapse. Overlap between valid closure records is allowed. Equal vacation endpoints cover one day. This writes `smartbell/holidays`. A successful edit discards pending automatic work and can stop a current automatic ring through the scheduler. Allocate IDs against the full closure list.

**Vacation request and success**

```json
{"cmd":"ADD_HOLIDAY","id":204,"name":"Spring break","type":"VACATION","start_date":"2027-03-28","end_date":"2027-04-02"}
```

```json
{"status":"success","cmd":"ADD_HOLIDAY","message":"Holiday/vacation added and saved to flash","id":204}
```

#### `UPDATE_HOLIDAY`

Edit one holiday or vacation, including toggling its enabled state.

**Access** Authenticated encrypted BLE after PIN setup, or Development UART JSON.

| Field | Data type | Required | Allowed values | Default value | Description |
| --- | --- | --- | --- | --- | --- |
| `cmd` | String | Yes | `UPDATE_HOLIDAY` | — | Exact command name. |
| `id` | Integer | Yes | Existing positive closure ID | — | Targets either stored type. |
| `name` | String | No | 1–24 UTF-8 bytes | Keep current name | Display name. |
| `type` | String | No | `HOLIDAY` or `VACATION` | Keep current type | A type change clears the previous date fields. |
| `dates` | Array of strings | For conversion to HOLIDAY | 1–10 distinct valid dates | Keep dates for an existing HOLIDAY | Replaces the date array if supplied. |
| `start_date` | String | For conversion to VACATION | Valid `YYYY-MM-DD` | Keep existing VACATION start | Change the inclusive start date. |
| `end_date` | String | For conversion to VACATION | Valid `YYYY-MM-DD`, at or after the start | Keep existing VACATION end | Change the inclusive final date. |
| `enabled` | Boolean | No | `true` or `false` | Keep current state | Use ID and this field to toggle. |

**Request**

```json
{"cmd":"UPDATE_HOLIDAY","id":202,"end_date":"2027-01-07"}
```

**Success**

```json
{"status":"success","cmd":"UPDATE_HOLIDAY","message":"Holiday/vacation updated and saved to flash","id":202}
```

`id` echoes the updated record.

**Example error** The new end date falls outside the calendar.

```json
{"status":"error","cmd":"UPDATE_HOLIDAY","message":"Invalid end_date YYYY-MM-DD","id":202}
```

**Validation, persistence, and app behavior** Omitted or null optional fields retain their values. A type change requires the new type's date data. Commit happens before success. A successful holiday operation clears pending automatic rings and stops a current automatic pulse even if the finished update is a no-op. Manual pulses remain independent. Refresh the closure list after a change.

#### `DELETE_HOLIDAY`

Delete the holiday or vacation identified by ID.

**Access** Authenticated encrypted BLE after PIN setup, or Development UART JSON.

| Field | Data type | Required | Allowed values | Default value | Description |
| --- | --- | --- | --- | --- | --- |
| `cmd` | String | Yes | `DELETE_HOLIDAY` | — | Exact command name. |
| `id` | Integer | Yes | Existing positive closure ID | — | ID from the shared `holidays` array. |

**Request**

```json
{"cmd":"DELETE_HOLIDAY","id":201}
```

**Success**

```json
{"status":"success","cmd":"DELETE_HOLIDAY","message":"Holiday/vacation deleted from flash","id":201}
```

`id` echoes the deleted record.

**Example error** The ID is absent.

```json
{"status":"error","cmd":"DELETE_HOLIDAY","message":"Holiday not found","id":999}
```

**Validation, persistence, and app behavior** Commits the edited closure list, clears pending automatic bells, and stops a current automatic pulse. Bell schedules remain stored. Other enabled closures can still suppress the same date. Removing a closure does not replay missed bells.

#### `CLEAR_HOLIDAYS`

Remove every holiday and vacation record.

**Access** Authenticated encrypted BLE after PIN setup, or Development UART JSON.

| Field | Data type | Required | Allowed values | Default value | Description |
| --- | --- | --- | --- | --- | --- |
| `cmd` | String | Yes | `CLEAR_HOLIDAYS` | — | Exact command name. |
| `confirm` | Boolean | Yes | `true` | — | Required destructive-action confirmation. |

**Request**

```json
{"cmd":"CLEAR_HOLIDAYS","confirm":true}
```

**Success**

```json
{"status":"success","cmd":"CLEAR_HOLIDAYS","message":"All holidays deleted from flash"}
```

`message` confirms the clear without a record ID.

**Example error** The confirmation is false or missing.

```json
{"status":"error","cmd":"CLEAR_HOLIDAYS","message":"Use confirm:true to clear all holidays"}
```

**Validation, persistence, and app behavior** Commits an empty closure list and resets current automatic work. Future matching schedules are eligible when other conditions pass. All profiles and bell schedules remain stored. Require deliberate confirmation and refresh the closure list.

### Automatic profile scheduling

A timed activation selects an existing profile while the DS3231 local time satisfies `start <= now < end`. The saved default returns when the last eligible period ends. Both endpoints have second precision. A period must end strictly after it starts. Enabled intervals cannot overlap, even if they target the same profile or a disabled profile. Adjacent intervals are allowed. Disabled periods do not affect selection, but enabling them rechecks overlaps. An enabled record whose profile is disabled remains stored and is ignored for selection. Expired records remain visible until deleted.

The scheduler evaluates the effective profile before checking bell schedules. A switch alone leaves the relay idle. Existing matching bell schedules in the effective profile can ring, subject to clock validity, holidays, vacations, and duplicate suppression. A switch at second zero can make a matching schedule eligible for that minute. Mid-minute profile transitions skip new automatic work for the transition minute. Old-profile queued work is cleared and its current automatic pulse is stopped when the effective profile changes. Manual pulses use their existing timer. After boot or a clock correction the scheduler skips the current minute and does not replay missed bells. The default RTC poll is 250 ms, so a normal live boundary is observed at the next valid poll.

#### `GET_DEFAULT_PROFILE`

Read the saved fallback profile.

**Access** Authenticated encrypted BLE after PIN setup, or Development UART JSON. Requires automatic profile scheduling.

| Field | Data type | Required | Allowed values | Default value | Description |
| --- | --- | --- | --- | --- | --- |
| `cmd` | String | Yes | `GET_DEFAULT_PROFILE` | — | Exact command name. |

**Request**

```json
{"cmd":"GET_DEFAULT_PROFILE"}
```

**Success**

```json
{"status":"success","cmd":"GET_DEFAULT_PROFILE","profile_id":1,"name":"Default"}
```

`profile_id` is its numeric ID and `name` is its display name. This response has no `message` on success.

**Example error** The default profile cannot be read.

```json
{"status":"error","cmd":"GET_DEFAULT_PROFILE","message":"Default profile unavailable"}
```

**Validation, persistence, and app behavior** Reads the profile model. Use this for the fallback selector, and use the scheduler status or `GET_PROFILES` for the effective profile. The two IDs may differ during a timed period.

#### `SET_DEFAULT_PROFILE`

Save the profile that should apply outside eligible timed periods.

**Access** Authenticated encrypted BLE after PIN setup, or Development UART JSON. Requires automatic profile scheduling.

| Field | Data type | Required | Allowed values | Default value | Description |
| --- | --- | --- | --- | --- | --- |
| `cmd` | String | Yes | `SET_DEFAULT_PROFILE` | — | Exact command name. |
| `profile_id` | Integer | Yes | Existing enabled positive profile ID | — | Profile to save as the fallback. This command uses `profile_id`. |

**Request**

```json
{"cmd":"SET_DEFAULT_PROFILE","profile_id":3}
```

**Success**

```json
{"status":"success","cmd":"SET_DEFAULT_PROFILE","message":"Default profile saved to flash","id":3}
```

The response's `id` is the requested profile ID. `message` confirms persistence.

**Example error** The target profile is absent.

```json
{"status":"error","cmd":"SET_DEFAULT_PROFILE","message":"Profile not found","id":999}
```

**Validation, persistence, and app behavior** Saves the choice under the existing profile key in NVS. An in-progress activation keeps priority. With no active period, the saved fallback becomes effective. A disabled target returns `Disabled profile cannot be activated`. Refresh the two profile IDs after success. This handler returns the profile storage error directly rather than adding the `Flash save failed: ` prefix used by the older profile commands.

#### `ADD_PROFILE_SCHEDULE`

Create an activation period for an existing profile.

**Access** Authenticated encrypted BLE after PIN setup, or Development UART JSON. Requires automatic profile scheduling.

| Field | Data type | Required | Allowed values | Default value | Description |
| --- | --- | --- | --- | --- | --- |
| `cmd` | String | Yes | `ADD_PROFILE_SCHEDULE` | — | Exact command name. |
| `profile_id` | Integer | Yes | Existing positive profile ID | — | Profile to activate. |
| `start_date` | String | Yes | Valid local `YYYY-MM-DD` in 2000–2099 | — | Inclusive start date. |
| `start_time` | String | Yes | Valid local `HH:MM:SS` | — | Inclusive start time. |
| `end_date` | String | Yes | Valid local `YYYY-MM-DD` in 2000–2099 | — | Exclusive end date. |
| `end_time` | String | Yes | Valid local `HH:MM:SS` | — | Exclusive end time. |
| `enabled` | Boolean | No | `true` or `false` | `true` | Whether this period participates in eligibility. |
| `id` | Integer | Omit | Field is rejected if present | Firmware assigned | Read the new ID from the response. |

**Request**

```json
{"cmd":"ADD_PROFILE_SCHEDULE","profile_id":2,"start_date":"2027-02-01","start_time":"00:00:00","end_date":"2027-02-15","end_time":"17:00:00"}
```

**Success**

```json
{"status":"success","cmd":"ADD_PROFILE_SCHEDULE","message":"Profile activation period added","id":3}
```

`id` identifies the activation period. `message` describes the outcome.

**Example error** The period overlaps an existing enabled period.

```json
{"status":"error","cmd":"ADD_PROFILE_SCHEDULE","message":"Overlapping enabled profile activation period"}
```

**Validation, persistence, and app behavior** An existing disabled profile can be referenced, but it is ineligible until enabled. Capacity defaults to 32 and can be lowered in menuconfig. The new ID and table commit together to `smartbell/profile_sched` before success. Persist the returned activation ID in UI state. If the response is lost, inspect the table for the matching profile, endpoints, and enabled state before attempting another add.

#### `GET_PROFILE_SCHEDULES`

Read one page of activation records ordered by ascending ID.

**Access** Authenticated encrypted BLE after PIN setup, or Development UART JSON. Requires automatic profile scheduling.

| Field | Data type | Required | Allowed values | Default value | Description |
| --- | --- | --- | --- | --- | --- |
| `cmd` | String | Yes | `GET_PROFILE_SCHEDULES` | — | Exact command name. |
| `after_id` | Integer | No | 0–2,147,483,647 | 0 | Exclusive cursor. Use `next_after_id` from the previous page. |
| `limit` | Integer | No | 1–16 | 16 | Maximum records on this page. |

**Request**

```json
{"cmd":"GET_PROFILE_SCHEDULES","limit":1}
```

**Success**

```json
{"status":"success","cmd":"GET_PROFILE_SCHEDULES","count":1,"total":2,"next_after_id":1,"schedules":[{"id":1,"profile_id":2,"start_date":"2026-12-20","start_time":"08:00:00","end_date":"2026-12-30","end_time":"17:00:00","enabled":true}]}
```

`count` counts the page, `total` counts the whole store, and `next_after_id` is a numeric cursor or `null`. `schedules` is an array of [activation records](#activation-record-format) including disabled and expired periods.

**Example error** The requested page size is greater than 16.

```json
{"status":"error","cmd":"GET_PROFILE_SCHEDULES","message":"limit must be an integer from 1 to 16"}
```

**Validation, persistence, and app behavior** This read uses the current RAM table. Asynchronous edits between pages can change the result. Restart pagination after a mutation or a detected inconsistency. Continue when `next_after_id` is numeric, including when a page contains exactly `limit` items. Stop when it is null.

**Next page example**

```json
{"cmd":"GET_PROFILE_SCHEDULES","after_id":1,"limit":1}
```

```json
{"status":"success","cmd":"GET_PROFILE_SCHEDULES","count":1,"total":2,"next_after_id":null,"schedules":[{"id":2,"profile_id":3,"start_date":"2027-01-01","start_time":"07:00:00","end_date":"2027-02-01","end_time":"00:00:00","enabled":true}]}
```

#### `GET_PROFILE_SCHEDULE`

Read one activation record by its firmware-issued ID.

**Access** Authenticated encrypted BLE after PIN setup, or Development UART JSON. Requires automatic profile scheduling.

| Field | Data type | Required | Allowed values | Default value | Description |
| --- | --- | --- | --- | --- | --- |
| `cmd` | String | Yes | `GET_PROFILE_SCHEDULE` | — | Exact command name. |
| `id` | Integer | Yes | Existing positive activation ID | — | Firmware-issued activation ID. |

**Request**

```json
{"cmd":"GET_PROFILE_SCHEDULE","id":1}
```

**Success**

```json
{"status":"success","cmd":"GET_PROFILE_SCHEDULE","schedule":{"id":1,"profile_id":2,"start_date":"2026-12-20","start_time":"08:00:00","end_date":"2026-12-30","end_time":"17:00:00","enabled":true}}
```

`schedule` is the [activation record](#activation-record-format). The ID is inside that object.

**Example error** The requested activation ID is absent.

```json
{"status":"error","cmd":"GET_PROFILE_SCHEDULE","message":"Profile activation ID not found","id":999}
```

**Validation, persistence, and app behavior** This read includes disabled and expired records and performs no flash write. Use it to reload an editor or confirm field values after a save.

#### `UPDATE_PROFILE_SCHEDULE`

Change the specified fields on an existing activation period.

**Access** Authenticated encrypted BLE after PIN setup, or Development UART JSON. Requires automatic profile scheduling.

| Field | Data type | Required | Allowed values | Default value | Description |
| --- | --- | --- | --- | --- | --- |
| `cmd` | String | Yes | `UPDATE_PROFILE_SCHEDULE` | — | Exact command name. |
| `id` | Integer | Yes | Existing positive activation ID | — | Firmware-issued activation ID. |
| `profile_id` | Integer | No | Existing positive profile ID | Keep target | Replace the target profile. |
| `start_date` | String | No | Valid local `YYYY-MM-DD` in 2000–2099 | Keep date | Inclusive start date. |
| `start_time` | String | No | Valid local `HH:MM:SS` | Keep time | Inclusive start time. |
| `end_date` | String | No | Valid local `YYYY-MM-DD` in 2000–2099 | Keep date | Exclusive end date. |
| `end_time` | String | No | Valid local `HH:MM:SS` | Keep time | Exclusive end time. |
| `enabled` | Boolean | No | `true` or `false` | Keep state | Enable or disable the activation. |

**Request**

```json
{"cmd":"UPDATE_PROFILE_SCHEDULE","id":1,"end_time":"18:00:00"}
```

**Success**

```json
{"status":"success","cmd":"UPDATE_PROFILE_SCHEDULE","message":"Profile activation period updated","id":1}
```

`id` identifies the activation period. `message` describes the outcome.

**Example error** The end time contains an invalid hour.

```json
{"status":"error","cmd":"UPDATE_PROFILE_SCHEDULE","message":"Use a valid local time HH:MM:SS","id":1}
```

**Validation, persistence, and app behavior** Validate the resulting interval with retained fields, including overlap and the target reference. Omit unchanged keys. Unlike ordinary schedule and closure patches, explicitly null fields fail M24 validation. A real change is committed before success and triggers profile reevaluation. Refresh the period and scheduler status.

#### `ENABLE_PROFILE_SCHEDULE`

Enable or disable an activation period by ID.

**Access** Authenticated encrypted BLE after PIN setup, or Development UART JSON. Requires automatic profile scheduling.

| Field | Data type | Required | Allowed values | Default value | Description |
| --- | --- | --- | --- | --- | --- |
| `cmd` | String | Yes | `ENABLE_PROFILE_SCHEDULE` | — | Exact command name. |
| `id` | Integer | Yes | Existing positive activation ID | — | Firmware-issued activation ID. |
| `enabled` | Boolean | Yes | `true` or `false` | — | Set the requested state. |

**Request**

```json
{"cmd":"ENABLE_PROFILE_SCHEDULE","id":1,"enabled":false}
```

**Success**

```json
{"status":"success","cmd":"ENABLE_PROFILE_SCHEDULE","message":"Profile activation period disabled","id":1}
```

`id` echoes the activation ID. `message` is `Profile activation period enabled` or `Profile activation period disabled`.

**Example error** The value is the string `"false"` instead of a JSON boolean.

```json
{"status":"error","cmd":"ENABLE_PROFILE_SCHEDULE","message":"enabled must be true or false","id":1}
```

**Validation, persistence, and app behavior** An enable checks for overlap with every other enabled period. A disable preserves the record and can immediately restore the fallback. The write commits if the state changes. Read status to report the effective profile after a successful toggle.

**Enable request and success**

```json
{"cmd":"ENABLE_PROFILE_SCHEDULE","id":1,"enabled":true}
```

```json
{"status":"success","cmd":"ENABLE_PROFILE_SCHEDULE","message":"Profile activation period enabled","id":1}
```

#### `DELETE_PROFILE_SCHEDULE`

Remove an activation period and release its reference to its profile.

**Access** Authenticated encrypted BLE after PIN setup, or Development UART JSON. Requires automatic profile scheduling.

| Field | Data type | Required | Allowed values | Default value | Description |
| --- | --- | --- | --- | --- | --- |
| `cmd` | String | Yes | `DELETE_PROFILE_SCHEDULE` | — | Exact command name. |
| `id` | Integer | Yes | Existing positive activation ID | — | Firmware-issued activation ID. |

**Request**

```json
{"cmd":"DELETE_PROFILE_SCHEDULE","id":1}
```

**Success**

```json
{"status":"success","cmd":"DELETE_PROFILE_SCHEDULE","message":"Profile activation period deleted","id":1}
```

`id` identifies the activation period. `message` describes the outcome.

**Example error** The activation ID is absent.

```json
{"status":"error","cmd":"DELETE_PROFILE_SCHEDULE","message":"Profile activation ID not found","id":999}
```

**Validation, persistence, and app behavior** Commits the new table and reevaluates selection. If the deleted period was effective, the valid default takes over. The underlying profile and bell schedules remain available. Activation IDs stay allocated in the persistent high-water mark, so remaining records retain their IDs.

#### `GET_PROFILE_SCHEDULER_STATUS`

Read the local clock and the scheduler's current selection.

**Access** Authenticated encrypted BLE after PIN setup, or Development UART JSON. Requires automatic profile scheduling.

| Field | Data type | Required | Allowed values | Default value | Description |
| --- | --- | --- | --- | --- | --- |
| `cmd` | String | Yes | `GET_PROFILE_SCHEDULER_STATUS` | — | Exact command name. |

**Request**

```json
{"cmd":"GET_PROFILE_SCHEDULER_STATUS"}
```

**Success**

```json
{"status":"success","cmd":"GET_PROFILE_SCHEDULER_STATUS","rtc_valid":true,"datetime":"2026-12-17T08:30:00","default_profile_id":1,"default_profile_name":"Default","active_profile_id":1,"active_profile_name":"Default","source":"DEFAULT","activation_id":null,"activation_end":null,"next_activation":{"id":1,"profile_id":2,"start_date":"2026-12-20","start_time":"08:00:00","end_date":"2026-12-30","end_time":"17:00:00","enabled":true},"count":2,"enabled_count":2}
```

`rtc_valid` is boolean. `datetime` is a local date/time or `null`. `default_profile_id` and `default_profile_name` identify the saved fallback. `active_profile_id` and `active_profile_name` identify the effective profile. `source` is `DEFAULT` or `SCHEDULED`. `activation_id` is an integer or `null`, and `activation_end` is a local date/time or `null`. `next_activation` is a future [activation record](#activation-record-format) or `null`. `count` is the total stored and `enabled_count` counts rows with their own flag set, even if expired or targeting a disabled profile.

**Example error** The activation store is unavailable.

```json
{"status":"error","cmd":"GET_PROFILE_SCHEDULER_STATUS","message":"Profile activation storage unavailable"}
```

**Validation, persistence, and app behavior** Uses the scheduler's latest RTC sample, or tries a fresh sample when the scheduler is stopped. An invalid RTC produces a successful status with `rtc_valid:false`, `source:"DEFAULT"`, and null timestamps and activations. It suppresses automatic ringing until validated time returns. A failed refresh may return `Scheduler unavailable`. Query this command after configuration changes and around expected boundaries. Use `source` to decide whether a period is in effect, even if its profile ID equals the fallback.

**Example inside a scheduled period**

```json
{"status":"success","cmd":"GET_PROFILE_SCHEDULER_STATUS","rtc_valid":true,"datetime":"2026-12-21T08:30:00","default_profile_id":1,"default_profile_name":"Default","active_profile_id":2,"active_profile_name":"Exam","source":"SCHEDULED","activation_id":1,"activation_end":"2026-12-30T17:00:00","next_activation":{"id":2,"profile_id":3,"start_date":"2027-01-01","start_time":"07:00:00","end_date":"2027-02-01","end_time":"00:00:00","enabled":true},"count":2,"enabled_count":2}
```

**Example with an invalid RTC**

```json
{"status":"success","cmd":"GET_PROFILE_SCHEDULER_STATUS","rtc_valid":false,"datetime":null,"default_profile_id":1,"default_profile_name":"Default","active_profile_id":1,"active_profile_name":"Default","source":"DEFAULT","activation_id":null,"activation_end":null,"next_activation":null,"count":2,"enabled_count":2}
```

### Development UART text diagnostics

These eleven commands are supported by firmware with **Enable SmartBell UART bench commands** selected. They are ASCII lines of up to 31 printable bytes finished by CR or LF. This mode replaces the UART JSON receiver and disables the Development automatic scheduler. It requires physical serial access and produces serial logs rather than JSON or BLE replies. The log examples below are source-derived and depend on logging being enabled. Commands are case-sensitive.

#### Bench 1

Send `1` to pulse the relay and LED for 1,000 ms. A successful start logs `Bell started` and the duration. It uses the common output timer and has no stored effect.

#### Bench 3

Send `3` to pulse the relay and LED for 3,000 ms. A successful start logs `Bell started` and the duration. It uses the common output timer and has no stored effect.

#### Bench 5

Send `5` to pulse the relay and LED for 5,000 ms. A successful start logs `Bell started` and the duration. It uses the common output timer and has no stored effect.

#### Bench s

Send `s` to stop the current output pulse. An active bell stopped successfully logs `Bell stopped`. This affects output state only.

#### Bench ringing

Send `?` to read the output driver's ringing flag. Example log values are `Ringing: yes` and `Ringing: no`. This is a read.

#### Bench i

Send `i` to exercise validation with 999 ms. The driver reports `Invalid duration: 999 ms (allowed 1000..60000)`. No new pulse is started.

#### Bench o

Send `o` to exercise validation with 60,001 ms. The driver reports `Invalid duration: 60001 ms (allowed 1000..60000)`. No new pulse is started.

#### Bench RTC_READ

Send `RTC_READ` to log validated local clock time and weekday, for example `2026-12-17T08:30:00 weekday=4 (Sun=0)`. An invalid clock reports `Clock validity not confirmed. Check RTC_STATUS.`. An I²C failure reports the driver error.

#### Bench RTC_STATUS

Send `RTC_STATUS` to read the detailed clock flags. Example log text is `Available: yes, Calendar valid: yes, OSF: clear, Time valid: yes`. OSF is the oscillator-stop flag. This is a read.

#### Bench RTC_PROBE

Send `RTC_PROBE` to run RTC initialization or reprobe. An available DS3231 logs `DS3231 detected at address 0x68`. Otherwise the log reports the missing RTC or probe failure.

#### Bench RTC_SET

Send `RTC_SET 2026-12-17T08:30:00` with the desired local calendar time. It writes and verifies the DS3231 and reports `Time set and verified` on success. Invalid date/time, invalid readback, or I²C failures have distinct logs. Use `RTC_READ` to confirm afterward.

## 7. Data formats and validation

### Calendar, time, and weekdays

| Use | Wire value | Rules |
| --- | --- | --- |
| Calendar date | `"2026-12-20"` | `YYYY-MM-DD`, Gregorian years 2000–2099, including valid leap days |
| Bell schedule time | `"09:05"` | `HH:MM` on a 24-hour clock. Occurrences match the RTC minute. |
| Activation start or end time | `"09:05:30"` | `HH:MM:SS`. Hours 00–23, minutes and seconds 00–59. |
| RTC timestamp or activation end in status | `"2026-12-20T09:05:30"` | Local `YYYY-MM-DDTHH:MM:SS` with literal `T`. No timezone, offset, fractional seconds, or leap seconds on the wire. |
| Holiday or specific-date bell | `["2026-12-20","2026-12-21"]` | Full local dates, with repeated dates folded within one record. |
| Vacation | `{"start_date":"2026-12-20","end_date":"2026-12-30"}` | Covers both dates and every date between them. Equal dates cover one day. |
| Activation interval | Start and end date/time fields | Start inclusive, end exclusive, end strictly later. Adjacent enabled periods are allowed. |

The DS3231 stores local wall time. At sync, format the intended local calendar value before serializing. Preserve calendar-day values directly in the UI. Converting them through UTC can shift the date. The clock has no timezone or daylight-saving rule database.

| Day | Sunday | Monday | Tuesday | Wednesday | Thursday | Friday | Saturday |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| JSON day number | 0 | 1 | 2 | 3 | 4 | 5 | 6 |
| Internal mask bit | 1 | 2 | 4 | 8 | 16 | 32 | 64 |

Send `days` as an integer array. Bitwise OR of `1 << day` gives the internal weekly mask. `[1,3,5]` is `2 | 8 | 32 = 42` (`0x2A`), and `[1,2,3,4,5]` is `62` (`0x3E`). The API exposes the array, never a mask field. It returns the unique weekdays in ascending order. Dart's `DateTime.weekday` uses Monday = 1 through Sunday = 7, so `weekday % 7` maps it to the firmware convention.

### Schedule record format

| Response field | Type | Meaning |
| --- | --- | --- |
| `id` | Integer | Positive global bell schedule ID, unique across all profiles |
| `profile_id` | Integer | Owner profile ID |
| `name` | String | Display name, default `Bell` |
| `type` | String | `WEEKLY` or `DATES` |
| `days` | Integer array | Present for WEEKLY only. Each element is 0–6. |
| `dates` | String array | Present for DATES only. Each element is a local full date. |
| `time` | String | Local `HH:MM` |
| `duration` | Integer | 1,000–60,000 ms |
| `enabled` | Boolean | Whether the schedule can take part in automatic ringing |

Schedules can share the same minute. Eligible matches can queue, and the firmware runs one output pulse at a time with a 500 ms minimum gap after observing a stop. Queued work is reevaluated against the effective profile and suppression rules before starting. An occurrence is tracked by schedule ID and minute in RAM. Do not infer that every matching bell has already fired by reading `GET_SCHEDULES`. The JSON API does not expose the output queue or completion events. Older stored schedules without an owner are loaded as belonging to factory profile ID 1. A legacy schedule whose explicit owner is missing can still appear in `all:true` and cannot ring until assigned to an existing eligible profile.

### Profile record format

| Profile response field | Type | Meaning |
| --- | --- | --- |
| `id` | Integer | Positive client-assigned profile ID, unique among profiles |
| `name` | String | Display name |
| `description` | String | Optional text, returned as an empty string when unused |
| `enabled` | Boolean | Eligibility for saved or effective selection |
| `schedule_count` | Integer | Number of stored schedules owned by this profile, including disabled records |

### Closure record format

| Holiday or vacation response field | Type | Meaning |
| --- | --- | --- |
| `id` | Integer | Positive client-assigned ID unique across both closure types |
| `name` | String | Display name |
| `type` | String | `HOLIDAY` or `VACATION` |
| `dates` | String array | Present for HOLIDAY only |
| `start_date` and `end_date` | Strings | Present for VACATION only, both inclusive |
| `enabled` | Boolean | Whether the record participates in automatic suppression |

### Activation record format

| Response field | Type | Meaning |
| --- | --- | --- |
| `id` | Integer | Positive firmware-generated activation ID |
| `profile_id` | Integer | Existing target profile ID |
| `start_date`, `end_date` | Strings | Local calendar dates |
| `start_time`, `end_time` | Strings | Local times with seconds |
| `enabled` | Boolean | Whether the activation participates in the timed selection |

An activation's ID is separate from the IDs assigned by the app to schedules, profiles, or holidays. It is monotonically allocated starting at 1 within the persistent activation store, with maximum `2147483647`. Deleting periods leaves their former IDs reserved, including after reboot. Any stored activation references its profile, including disabled and expired periods. The effective profile override remains in RAM and is calculated again after reboot.

### Capacity and configuration

| Limit or setting | Value | Fixed or configurable |
| --- | --- | --- |
| Bell schedules | 20 total across all profiles, up to 10 distinct dates per DATES schedule | Fixed |
| Profiles | 8 total, including factory profile 1 | Fixed |
| Holidays and vacations | 20 total, up to 10 distinct dates per HOLIDAY | Fixed |
| Activation records | 32 by default, configurable 1–32 for new records | Menuconfig. A reduced limit preserves and evaluates already stored records. |
| Schedule, profile, and closure names | 1–24 UTF-8 bytes | Fixed, measured in bytes even where an error says characters |
| Profile description | 0–64 UTF-8 bytes | Fixed |
| Schedule and holiday store JSON | 3,500 serialized bytes each | Fixed, independent of the record count |
| Profile store JSON | 3,000 serialized bytes | Fixed |
| NVS activation string buffer | 2,081 bytes including its terminator | Fixed storage buffer for up to 32 records |
| Automatic bell poll | 250 ms by default, 50–1,000 ms in multiples of 50 ms | Menuconfig |
| BLE name | Automatic prefix 1–22 printable UTF-8 bytes, legacy literal 1–29 bytes | Menuconfig within the packet limits |
| Device ID prefix | 1–12 uppercase ASCII letters or digits | Menuconfig |
| Pairing PIN and button | Six ASCII digits, hold 10,000 ms by default | Factory PIN, recovery GPIO, polarity, and hold configurable |
| BLE and UART payloads | See the transport limits | Fixed except for negotiated ATT MTU, configurable BLE RX idle limit, and whether UART JSON is compiled |

Encode names with `utf8.encode(value).length` when enforcing byte limits in Flutter. NVS space and per-table byte limits can prevent saving a record before the count limit is reached. The count is therefore an upper bound.

### Persistence

| Data | Firmware storage | App contract |
| --- | --- | --- |
| Bell schedules | NVS string `smartbell/list` | JSON array. Clear writes an empty list. |
| Profiles and saved default | NVS string `smartbell/profiles` | Profile JSON object. Its stored `active_profile_id` is the fallback. API list replies use the same field name for the effective selection. |
| Holidays and vacations | NVS string `smartbell/holidays` | JSON array of both closure types. |
| Activation periods | NVS string `smartbell/profile_sched` | Version 1 compact array `[version,last_id,records]`. Each row stores ID, profile ID, start date and seconds since midnight, end date and seconds since midnight, and the boolean enabled flag. |
| Local clock | DS3231 registers | Time synchronization is a hardware write with verification. |
| Pairing state | Security NVS and Bluedroid bond storage | The app manages pairing through the supported workflow and never receives stored credentials. |

Configuration mutations report success after committing a change or determining the request is a no-op. Firmware validates saved records when loading them. An uncertain write can retain the prior RAM snapshot while blocking further edits or automatic ringing until restart. If a response is lost, access the corresponding read command before retrying the write.

## 8. Application workflows

### First connection and initial PIN change

1. Scan by the service UUID, connect, discover characteristics, and complete the phone's system PIN pairing with the provisioned factory PIN.
2. Open the TX notification subscription. Send `GET_SECURITY_STATUS`. If `pin_change_required` is true, keep normal management actions unavailable in the UI.
3. Prompt for the current PIN and a different new one and send `CHANGE_PIN` using six-digit strings. Drain the acknowledgment completely, including multipart frames. Expect a restart after about six seconds.
4. Let the device advertise again. If needed, use Bluetooth Settings to forget the old bond. Pair using the new PIN, reconnect, and get security status again. Confirm that `pin_change_required` is false before enabling normal management.

### Returning user and time synchronization

1. Reconnect using the selected peripheral identifier and let the existing bond authenticate the new session. Discover the service, confirm the negotiated MTU, and subscribe to TX.
2. Read `GET_SECURITY_STATUS` before loading management data. Call `GET_TIME` to read the clock. If the app or operator needs to sync, send `SYNC_RTC` with the intended local time.
3. Wait for the sync acknowledgment, then read `GET_TIME` to verify. After a sync, refresh M24 status and the schedule view because the effective profile may have changed. Complete these reads sequentially.

### Load and edit profiles and bell schedules

1. Fetch `GET_PROFILES`. Load `GET_SCHEDULES` with `all:true` for an inventory, or an explicit `profile_id` for an editor. Fetch `GET_HOLIDAYS`. On builds with M24 enabled, read `GET_PROFILE_SCHEDULER_STATUS` and page through `GET_PROFILE_SCHEDULES` until its cursor is null.
2. Create a profile with `ADD_PROFILE` and a free profile ID. To select it immediately with no active timed period, send `SET_ACTIVE_PROFILE` using `id`. Refresh `GET_PROFILES` and the schedule view.
3. To add a weekly bell, allocate a globally free bell ID and send `ADD_SCHEDULE` with explicit `profile_id`, `type:"WEEKLY"`, `days`, local `time`, and `duration`. For a date-specific bell use `type:"DATES"` and `dates`. Check the matching request examples under [ADD_SCHEDULE](#add_schedule).
4. Use `UPDATE_SCHEDULE` with the stored ID and changed fields to edit. Send only `id` and `enabled` to toggle. To change the owner while M24 requires explicit scope, send both the old `expected_profile_id` and the new `profile_id`. Use `DELETE_SCHEDULE` with the stored ID to remove the entry.
5. After a mutation, reload the list and any affected profile counts. For a user who initiated editing in one profile, keep the editor's owner and record ID as they were when that editor opened.

### Add holidays or vacations and ring manually

1. Fetch `GET_HOLIDAYS` and allocate an unused closure ID. Send `ADD_HOLIDAY` with type `HOLIDAY` and `dates`, or type `VACATION` with `start_date` and `end_date`. Read back the shared list.
2. Change or toggle an entry with `UPDATE_HOLIDAY`, and remove it with `DELETE_HOLIDAY`. A vacation includes both dates. A closure acts across profiles while enabled.
3. When the user explicitly tests the output, send `TEST_BELL` with the duration in milliseconds. The reply confirms the start. Use `STOP_BELL` if the user requests an early stop. A later automatic event still follows its schedule and suppression rules.

### Set a fallback and manage timed activation

1. Load `GET_PROFILES` and `GET_PROFILE_SCHEDULER_STATUS`. If the user is changing the fallback, send `SET_DEFAULT_PROFILE` using `profile_id`. The scheduler can continue using an active timed period.
2. To create a timed period, choose an existing profile and local endpoints, then send `ADD_PROFILE_SCHEDULE`. Save its assigned ID from the successful acknowledgment. Refresh the page list and status.
3. To show the switch, read `GET_PROFILE_SCHEDULER_STATUS` before the start, within the period, and after its end. Show both the default name and the effective name. `source:"SCHEDULED"` identifies a timed selection.
4. Call `GET_PROFILE_SCHEDULE` with the activation ID before editing. Use `UPDATE_PROFILE_SCHEDULE` for field edits or `ENABLE_PROFILE_SCHEDULE` for the boolean toggle. Use `DELETE_PROFILE_SCHEDULE` for removal. Read back status and the stored records.
5. If a reconnect, lost response, or config edit may have made the local list stale, use a fresh session and repeat the reads. A stale app view retains its own record IDs until refreshed. It never gets an unsolicited switch event from the ESP32.

## 9. Error handling reference

Read `status` first for JSON and allow `id` to be absent. The firmware omits it for several command-level and capacity errors and supplies it for many requests that reach an ID lookup. Match the exact command or recognized error envelope before changing UI state. Human-readable `message` text can contain configuration details or a nested storage error. Attaching a message to a user action is safer than making all client behavior depend on string matching.

Examples for malformed JSON and an M24 request on a build with the feature turned off, respectively

```json
{"status":"error","cmd":"UNKNOWN","message":"Invalid JSON command"}
```

```json
{"status":"error","cmd":"GET_PROFILE_SCHEDULER_STATUS","message":"Unknown command"}
```

| Error code or message | Cause | Related commands | Recommended mobile app action |
| --- | --- | --- | --- |
| `ESP_GATT_INSUF_AUTHENTICATION` or a protected-operation pairing error | The current peer has not completed the required security procedure. | RX, protected TX, CCCD | Let native pairing finish. Reconnect and clear a stale OS bond if pairing still fails. |
| `ESP_GATT_INVALID_ATTR_LEN` · `ESP_GATT_INVALID_OFFSET` · `ESP_GATT_REQ_NOT_SUPPORTED` | Empty or oversized write, unsupported offset, or prepared/execute write | RX, CCCD | Use an ordinary write with response at offset zero. Recompute the negotiated chunk limit. |
| `ESP_GATT_CCC_CFG_ERR` | CCCD write is not the two-byte notification value or its disabled value. | TX subscription | Use the BLE library's normal notification subscription. |
| `ESP_GATT_BUSY` | RX queue full or security state unavailable for accepting a write | RX | Pace writes, abandon a partial request, or reconnect if provisioning is in progress. |
| `@ERROR:EMPTY_JSON` · `@ERROR:NO_RX_TRANSFER` | `@END` finishes an empty request or arrives without an assembly. | Multipart RX | Start again using `@BEGIN`, the complete JSON, and then `@END`. |
| `@ERROR:RX_TOO_LARGE` | More than 3,500 request bytes accumulated. | Multipart RX | Reduce the JSON request, then start a fresh assembly. |
| `@ERROR:RX_IN_PROGRESS` | `@NEXT` arrives while the request is still being assembled. | Multipart RX/TX | Finish the request with `@END` or cancel it. |
| `@ERROR:TX_BUSY` · `@ERROR:NO_RESPONSE` | Another reply is awaiting `@NEXT`, or `@NEXT` was sent with no reply to drain. | Multipart TX | Read and complete the current stream, cancel, or reconnect and refresh as appropriate. |
| `@ERROR:MTU` | The frame budget cannot hold the required prefix and payload. | Multipart TX | Recheck MTU and framing. Reconnect and renegotiate if necessary. |
| `@ERROR:TOO_LARGE` · `@ERROR:INTERNAL` | The firmware could not serialize within its BLE limit or processing failed internally. | BLE responses | Use a smaller filtered response or M24 page size where available. Refresh authoritative state before repeating a write. |
| `@ERROR:RESTARTING` | PIN change or physical recovery is pending. | BLE commands and controls | Finish any PIN acknowledgment with `@NEXT`. Wait for the planned restart and reconnect. |
| `Invalid JSON command` · `cmd must be a string` · `Unknown command` | Malformed input, duplicate handled field, missing or non-string command, or unsupported feature/transport | All JSON | Verify object, spelling, field types, build options, and transport. A feature-disabled M24 command returns `Unknown command`. |
| `Command too long (max 1200 chars)` · `Response too long` | UART request overflow or response serialization exceeded the UART buffer | UART JSON | Send one bounded line, use filters or pagination, or read over BLE if available. The wire wording says chars and the length check counts bytes. |
| `Change default pairing PIN first` under `cmd:"SECURITY"` | Pairing succeeded and mandatory setup is still active. | Normal BLE JSON commands | Show the PIN-change workflow and reconnect before issuing management commands. |
| `Use 6-digit PIN strings` · `Invalid six-digit PIN` · `Current PIN incorrect` · `New PIN must differ` · `Choose a non-default PIN` | PIN input or policy validation | `CHANGE_PIN` | Ask for valid current and new PINs. Preserve leading zeros. |
| `Security NVS unavailable` · `Unable to stage PIN in flash` · `Reboot already scheduled` | Security storage or restart state blocked the request. | `CHANGE_PIN` | Wait for the device to return, inspect security status, and reconcile the active credential before trying again. |
| `rtc_ready:false` with `datetime:null` | DS3231 time is unavailable, invalid, or unverified. | `GET_TIME` | Show clock unavailable. Verify the RTC connection or explicitly synchronize a correct local time. |
| `datetime is required: YYYY-MM-DDTHH:MM:SS` · `Invalid local datetime; use YYYY-MM-DDTHH:MM:SS` · `Unable to synchronize DS3231 RTC` | Missing or mistyped datetime, invalid calendar or format, or failed RTC write verification | `SYNC_RTC` | Fix the format or investigate the RTC, then verify with `GET_TIME`. |
| `duration must be 1000..60000 milliseconds` | Duration is missing, malformed, or out of range. | `TEST_BELL`, schedule add/update | Send a JSON integer in milliseconds. |
| `Bell is already ringing` · `Unable to start bell` · `Unable to stop bell` | Output busy or driver/timer failure | `TEST_BELL`, `STOP_BELL` | Wait for the existing ring or let the user stop it. Report a persistent output failure. |
| `all must be boolean` · `profile_id must be integer` · `Profile not found` | Invalid list filter or missing profile | `GET_SCHEDULES` | Refresh profiles and request a valid explicit filter or `all:true`. |
| `A positive id is required` · `A positive profile id is required` · `A positive holiday id is required` · `profile_id must be a positive integer` | Missing, mistyped, or nonpositive ID | Record mutations and M24 one-record commands | Submit the correct ID field as a positive JSON integer. |
| `Schedule ID already exists` · `Schedule ID not found` · `Profile ID already exists` · `Holiday ID already exists` · `Holiday not found` | Duplicate client-assigned ID or an unknown target | Schedule, profile, and closure edits | Refresh the appropriate record list. Choose an unused ID for adds or reload a stale editor. |
| `Maximum 20 schedules reached` · `Maximum 8 profiles reached` · `Maximum 20 holiday records reached` | Fixed collection capacity reached | Schedule, profile, and closure adds | Show current capacity and let the operator choose records to retire. |
| `new schedule needs type, time, duration, and id` · `type must be a string` · `type must be WEEKLY or DATES` · `time must be HH:MM (24-hour format)` | Missing or invalid schedule type, clock, or fields | `ADD_SCHEDULE`, `UPDATE_SCHEDULE` | Choose the correct schedule type and supply its required values. |
| `WEEKLY schedules use days, not dates` · `days must be an array` · `days must contain numbers 0..6 (Sun..Sat)` · `WEEKLY needs at least one valid day` | Weekly date fields or invalid weekday values | Weekly schedule edits | Send a nonempty `days` array using Sunday = 0. |
| `DATES schedules use dates, not days` · `dates must be an array` · `dates must be valid YYYY-MM-DD values (2000..2099)` · `too many dates in one schedule (max 10)` · `DATES needs at least one date` | Invalid date-based schedule fields | Date-based schedule edits | Send 1–10 valid distinct full dates. |
| `profile_id is required when profile activation periods are configured` · `Target profile does not exist` | Missing owner in explicitly scoped mode or nonexistent target | Bell schedule add/update | Read profiles and supply the intended owner ID. |
| `expected_profile_id must be a positive integer` · `Schedule no longer belongs to expected_profile_id` · `Moving a schedule requires expected_profile_id when profile activation periods are configured` | Invalid, stale, or missing owner guard | `UPDATE_SCHEDULE` | Reload the stored record. Confirm the original owner before performing a deliberate move. |
| `New profile requires name` · `New holiday needs positive id, name and type` · `name must be text` · `name must contain 1 to 24 characters` · `Profile name must be 1..24 bytes` · `Holiday name must be 1..24 bytes` | Missing name or invalid string type or byte count | Schedule, profile, and closure edits | Validate UTF-8 byte length. Supply a nonempty name where required. |
| `description must be text` · `description must be at most 64 bytes` · `enabled must be true or false` · `enabled must be boolean` | Invalid description or enabled flag | Profile, schedule, closure, and activation edits | Use a bounded string and a JSON boolean. |
| `Disabled profile cannot be activated` · `Cannot disable the active profile` · `Cannot disable the default profile` | A selected or fallback profile would become ineligible. | `SET_ACTIVE_PROFILE`, `SET_DEFAULT_PROFILE`, `UPDATE_PROFILE` | Enable a valid target or choose a different eligible fallback first. |
| `A profile activation is active; use SET_DEFAULT_PROFILE` | A timed period controls selection. | `SET_ACTIVE_PROFILE` | Save the fallback with `SET_DEFAULT_PROFILE` or manage the timed period. |
| `Default profile cannot be deleted` · `Switch to another profile first` · `Profile has schedules; move/delete them before deleting profile` · `Profile is referenced by an activation period` | Protected factory ID, saved fallback, or dependencies | `DELETE_PROFILE` | Keep factory ID 1. Change the fallback, then remove or move schedules and remove activation references. |
| `type must be HOLIDAY or VACATION` · `HOLIDAY requires dates, not start_date/end_date` · `VACATION requires start_date/end_date, not dates` | Incorrect closure type or date fields | `ADD_HOLIDAY`, `UPDATE_HOLIDAY` | Send the fields for the selected closure type. |
| `Invalid date; use YYYY-MM-DD (2000..2099)` · `Maximum 10 dates per holiday` · `HOLIDAY needs at least one date` | Invalid or missing holiday dates | `ADD_HOLIDAY`, `UPDATE_HOLIDAY` | Use 1–10 valid distinct full dates. |
| `Invalid start_date YYYY-MM-DD` · `Invalid end_date YYYY-MM-DD` · `VACATION needs valid start_date <= end_date` | Bad or missing vacation endpoints, or a reversed date range | `ADD_HOLIDAY`, `UPDATE_HOLIDAY` | Correct both dates. Same-day vacations are allowed. |
| `Use confirm:true to erase all schedules` · `Use confirm:true to clear all holidays` | Missing boolean confirmation for a destructive operation | `CLEAR_SCHEDULES`, `CLEAR_HOLIDAYS` | Seek explicit operator confirmation before sending boolean `true`. |
| `Firmware assigns the profile activation ID` · `Profile and both date/time endpoints are required` | An add supplied `id` or omitted required activation inputs. | `ADD_PROFILE_SCHEDULE` | Omit `id` and send the profile and both endpoints. |
| `Use a valid local date YYYY-MM-DD in 2000..2099` · `Use a valid local time HH:MM:SS` · `Profile activation end must be later than start` | Invalid activation calendar values, format, or interval order | Activation add/update | Validate both local endpoint tuples. |
| `Overlapping enabled profile activation period` · `Profile activation ID not found` | Conflict between enabled periods, or missing activation ID | Activation add/update/enable and activation lookup/delete | Refresh periods and correct endpoints, or disable the conflicting period before enabling. |
| `limit must be an integer from 1 to 16` · `after_id must be a nonnegative integer` | Invalid M24 paging parameters | `GET_PROFILE_SCHEDULES` | Use the returned cursor and a supported page size. |
| `Maximum profile activation records reached` · `Profile activation IDs exhausted` · `Profile activation data exceeds storage limit` · `Not enough NVS space for profile activation periods` | Capacity, persistent ID exhaustion, or insufficient storage | Activation adds and saves | Report the specific limit. For ID exhaustion, deleting records cannot reuse IDs. For space problems, review configuration size and available NVS space. |
| `Profile activation storage unavailable` · `Unable to verify profile activation references` · `Unable to check NVS space for profile activation periods` · `Unable to save profile activation periods to flash` | Activation storage could not be trusted, read, or written. | M24 commands and profile selection/deletion | Keep pending edits visible as unconfirmed. Refresh on recovery and avoid treating the table as empty. |
| `Unable to load schedules from flash` · `Unable to load profiles from flash` · `Unable to load holidays from flash` · `Unable to verify profile schedules` · `Default profile unavailable` | The corresponding RAM snapshot or reference data is unavailable. | Lists or related edits | Report unavailable data and refresh after recovery. |
| `Unable to list schedules: not enough RAM` · `Unable to list profiles: not enough RAM` · `Unable to list holidays: not enough RAM` · `Unable to build profile scheduler response: not enough RAM` | Firmware could not build a reply. | Lists and M24 reads | Refresh once the firmware is responsive. Preserve the user's unsaved edits. |
| `Unable to save changes to flash: …` · `Flash save failed: …` · `Profile storage state uncertain; restart required` | A schedule, profile, or holiday write or serialization failed. `SET_DEFAULT_PROFILE` can return the raw profile save error. | Stored timetable edits | Report the reason, read back on recovery, and reapply only after verifying existing state. |
| `Scheduler unavailable` · `Unable to save changes to flash: scheduler unavailable` | Scheduler edit coordination or a fresh profile sample was unavailable. | Profile, schedule, closure, and M24 edits/status | Refresh current state and retry the intended action after the scheduler is available. |

Transport errors are text frames, not JSON. They use the same negotiated frame cap. If a specific text frame is longer than the cap, firmware drops it and the app may observe a timeout. Transfer expiry is also silent on BLE. Differentiate those cases from an explicit JSON rejection and from failure to authenticate at GATT.

## 10. Flutter integration notes

- **Make security a connection state.** After connection, wait for native pairing or bond authentication and verify with `GET_SECURITY_STATUS`. A public Status read proves service identity. A successful protected command proves the application session can access the API. After a PIN change, discard the old state and reconnect as a new session.
- **Use one in-flight transaction per device.** Discover by UUID and complete the TX subscription before sending. Wait for each RX write with response. Keep the subscription alive through `@DONE` for multipart replies and release it only after the transaction ends. Cancel interrupted transactions before starting a new one when possible.
- **Buffer bytes, then decode.** Encode a Dart object into UTF-8 JSON first, split that byte array by the negotiated RX limit, and reassemble complex replies from ordered raw chunks. For example, Dart's `utf8.encode(jsonEncode(request))` gives the bytes to measure and `min(negotiatedMtu - 3, 244)` is the RX chunk size. After reassembly, confirm the total, run `utf8.decode` once, and parse `jsonDecode`. Preserve ID numbers as `int`, booleans as `bool`, and PINs and date fields as strings.
- **Keep transport delivery separate from command success.** Handle GATT errors, plain-text `@ERROR:…` frames, and JSON errors separately. Use the expected `cmd`, expected `id` if the operation echoes one, or the expected byte count and sequence for fragments. Treat the initial ready object and stale TX frames as unrelated to the outstanding request. Drop duplicate `@DATA` sequence numbers. A repeated identical JSON body read from TX without a fresh notification can be ambiguous because reads return the latest cached frame.
- **Recover carefully after a timeout.** Try an authenticated TX read for the expected frame before issuing another `@NEXT` or a new request. If recovery fails, cancel or reconnect. Read-only commands can be resent after the stream is idle. For mutations, confirm the new state using the read API before retrying. For a lost M24 add response, use the full intended period and profile to find the record in the list. For a lost PIN change response, allow the reboot and verify the actual pairing state.
- **Read the clock separately from setting it.** Use `GET_TIME` to establish a device clock reading and advance the displayed time locally. Reserve `SYNC_RTC` for an intentional synchronization. Each successful synchronization can suppress automatic ringing for the minute being set.
- **Refresh after events.** Read back after writes, reconnects, app resume, and RTC sync. Refresh scheduler status at the displayed boundary or periodically while the app is open. Compare its effective profile ID with the profile shown by the UI. Update the active badge and list filtering from fresh state. Keep the user's open editor bound to its explicit profile and stable record ID.
- **Distinguish default and effective profiles.** Use `GET_DEFAULT_PROFILE` or the default fields of scheduler status for the saved fallback. Use `active_profile_id` for the effective profile. While timed selection applies, use `SET_DEFAULT_PROFILE` to edit the fallback and use the activation API to change timed selection. An ordinary `SET_ACTIVE_PROFILE` can be rejected in that window.
- **Handle builds with different capabilities.** Declare M24 available after a successful feature probe. A valid `Unknown command` means the feature is absent. Storage errors indicate failure and should remain visible to the operator. Prefer an explicit `profile_id` on creation regardless of mode. For intentional moves with M24, include `expected_profile_id` and surface the conflict if ownership has changed.

## 11. Quick test commands

Send one line at a time through authenticated BLE or Development UART JSON, subject to each command's access rules. Treat the IDs and dates as examples. Query the board for available IDs and its local time before writing. A line with an NVS, RTC, PIN, or relay effect acts on the physical board. Run those operations deliberately on a bench device.

**Read-only**. The first command is BLE-only. The M24 commands require the feature.

```json
{"cmd":"GET_SECURITY_STATUS"}
{"cmd":"GET_TIME"}
{"cmd":"GET_PROFILES"}
```
```json
{"cmd":"GET_SCHEDULES","all":true}
```
```json
{"cmd":"GET_HOLIDAYS"}
{"cmd":"GET_DEFAULT_PROFILE"}
{"cmd":"GET_PROFILE_SCHEDULES","limit":1}
{"cmd":"GET_PROFILE_SCHEDULE","id":1}
{"cmd":"GET_PROFILE_SCHEDULER_STATUS"}
```

**RTC write**. Replace the sample timestamp with the intended device-local time. Sync can change which timed profile is effective.

```json
{"cmd":"SYNC_RTC","datetime":"2026-12-17T08:30:00"}
```

**Physical relay**. The first command energizes the relay and LED. The second stops the output.

```json
{"cmd":"TEST_BELL","duration":3000}
{"cmd":"STOP_BELL"}
```

**Bell schedules, stored configuration**. Replace owner and schedule IDs with your intended records. The date-specific example creates an additional schedule.

```json
{"cmd":"ADD_SCHEDULE","id":103,"profile_id":1,"name":"Morning bell","type":"WEEKLY","days":[1,3,5],"time":"08:45","duration":2500}
{"cmd":"UPDATE_SCHEDULE","id":101,"enabled":false}
{"cmd":"DELETE_SCHEDULE","id":102}
```
```json
{"cmd":"ADD_SCHEDULE","id":104,"profile_id":2,"name":"Practical exam","type":"DATES","dates":["2026-12-21","2026-12-23"],"time":"08:15","duration":2500}
```

**Profiles, stored configuration**. These sample edits assume the fixture profiles described above. Choosing an active or default profile can affect automatic bell eligibility. Reserve removal for a profile without dependencies.

```json
{"cmd":"ADD_PROFILE","id":5,"name":"Assembly","description":"Assembly timetable"}
{"cmd":"UPDATE_PROFILE","id":2,"name":"Examination"}
{"cmd":"SET_ACTIVE_PROFILE","id":2}
{"cmd":"SET_DEFAULT_PROFILE","profile_id":3}
{"cmd":"DELETE_PROFILE","id":4}
```

**Holidays and vacations, stored configuration**. Adding or changing coverage can suppress automatic bells, and deleting a rule can restore future eligibility.

```json
{"cmd":"ADD_HOLIDAY","id":203,"name":"School closure","type":"HOLIDAY","dates":["2026-12-27"]}
{"cmd":"UPDATE_HOLIDAY","id":202,"end_date":"2027-01-07"}
{"cmd":"DELETE_HOLIDAY","id":201}
```
```json
{"cmd":"ADD_HOLIDAY","id":204,"name":"Spring break","type":"VACATION","start_date":"2027-03-28","end_date":"2027-04-02"}
```

**M24 periods, stored configuration**. Replace the endpoints with a non-overlapping period. Use the ID from the add response for the remaining operations. Applying or removing a period can change which schedules are eligible.

```json
{"cmd":"ADD_PROFILE_SCHEDULE","profile_id":2,"start_date":"2027-02-01","start_time":"00:00:00","end_date":"2027-02-15","end_time":"17:00:00"}
{"cmd":"UPDATE_PROFILE_SCHEDULE","id":1,"end_time":"18:00:00"}
{"cmd":"ENABLE_PROFILE_SCHEDULE","id":1,"enabled":false}
{"cmd":"DELETE_PROFILE_SCHEDULE","id":1}
```

**Bulk deletion, stored configuration**. Each confirmed line clears the indicated collection on the board.

```json
{"cmd":"CLEAR_SCHEDULES","confirm":true}
{"cmd":"CLEAR_HOLIDAYS","confirm":true}
```

**PIN and reboot, BLE only**. Substitute the current PIN and a new PIN chosen by the user. This stages credentials, restarts the ESP32, and revokes old bonds.

```json
{"cmd":"CHANGE_PIN","current_pin":"123456","new_pin":"654321"}
```


## 12. Documentation validation

The command inventory was extracted from the current dispatchers, the GATT constants were compared with the actual little-endian service table, and data types, credentials handling, timeouts, NVS limits, and default values were cross-checked against the implementations and saved build options. All 30 JSON success replies, 29 primary error examples, and 10 additional examples were replayed against the actual dispatcher with simulated RTC, NVS, and output. The `Unable to stop bell` error example is source-derived. The legacy console log samples are source-derived. The examples represent software verification. Physical BLE and UART testing is independent of this reference.

Validation parsed 141 JSON objects and checked 67 internal links, the four custom BLE UUIDs, and the exact byte count of the MTU-23 transcript. The host dispatcher checked every JSON command with unpaired BLE, factory-PIN BLE, normal BLE, and Development UART contexts. All nine M24 names were also checked with the feature compiled out.

The existing RTC, BLE transfer, mocked GATT session, PIN management, recovery, and protocol suites recorded 55 passes and zero failures. Five LeakSanitizer checks were skipped because the runtime requires execution outside ptrace. These suites cover RTC validation, characteristic access and advertising, queue loss and TX read fallback, authentication and PIN staging, and compatibility with the reviewed Flutter command contract. Saved Development and Production build configurations also passed the UART and BLE symbol checks.

### Source differences to account for

- Legacy documents can show a recovery GPIO of 25 or the fixed name `SmartBell-01`. The current Kconfig defaults are GPIO4 and automatic advertising names. Read `reset_gpio` for the configured board.
- The Status characteristic still says `SmartBell V1.8 Secure`. A build may expose M24 while its configured version is `M16`. Feature probes and the effective status fields give the app the information it needs.
- The legacy acknowledgment `Manual LED test started` is returned when the relay and LED start. Use `SYNC_RTC` to set the clock over BLE or UART JSON. `RTC_SET` is available in the separate UART text bench console. JSON `SET_TIME`, `RING_NOW`, `GET_DEVICE_INFO`, and `GET_SYSTEM_STATUS` are unsupported.
- Older Arduino multipart references mention `@ERROR:MEMORY`. The current native transfer state uses fixed buffers, and its actual error frames are listed [above](#9-error-handling-reference).
- `GET_PROFILES` depends on readable schedule counts. `GET_TIME` can return a typed error with no `message`. `GET_SCHEDULES` uses `id` for a missing positive filter ID, while its successful filtered list uses `profile_id`. Error replies and successful data should be parsed with their command-specific schemas.
