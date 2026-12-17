# SmartBell V1.8 command protocol

Source contract from [BellCommands.cpp](../reference_arduino/BellCommands.cpp), [BellManagement.cpp](../reference_arduino/BellManagement.cpp), [BellSecurity.cpp](../reference_arduino/BellSecurity.cpp) and [BellBLE.cpp](../reference_arduino/BellBLE.cpp). The examples use illustrative date, record and PIN values. Each request/reply code span below is a complete JSON message.

## Native ESP-IDF UART command coverage

The native UART processor implements the RTC, manual bell, schedule, profile, and holiday commands in the sections below. M7 adds `GET_HOLIDAYS`, `ADD_HOLIDAY`, `UPDATE_HOLIDAY`, `DELETE_HOLIDAY`, and `CLEAR_HOLIDAYS`. `SYNC_RTC` is the original set-clock command. `TEST_BELL` requires an explicit JSON integer `duration`. The M1 LED and relay driver handles ringing. The M2 RTC driver retains the Sunday `0` through Saturday `6` convention internally. The wire response to `GET_TIME` has no weekday field.

| Native firmware condition | Exact response or behavior |
| --- | --- |
| RTC invalid or unavailable for `GET_TIME` | `{"status":"error","cmd":"GET_TIME","rtc_ready":false,"datetime":null}`. All four Arduino field names are retained. The native driver supplies no timestamp when the clock is untrusted. |
| RTC write or readback fails after a valid `SYNC_RTC` request | `{"status":"error","cmd":"SYNC_RTC","message":"Unable to synchronize DS3231 RTC"}`. Success follows the M2 driver's verified write. |
| Ringing hardware fails to start or stop | `{"status":"error","cmd":"TEST_BELL","message":"Unable to start bell"}` or `{"status":"error","cmd":"STOP_BELL","message":"Unable to stop bell"}`. Busy requests retain `Bell is already ringing`. |
| Deferred command, security command on UART, or unknown command | The Arduino `Unknown command` error envelope echoes the supplied `cmd`. |
| Invalid or ambiguous input | Malformed JSON, trailing non-whitespace, repeated `cmd` or a repeated parameter used by the selected command are rejected. Decimal and exponent spellings of `duration` are rejected as integers, including `3000.0` and `3e3`. Nonstandard JSON numbers such as `03000`, invalid UTF-8 and embedded NUL strings are rejected before dispatch. |
| Partial/oversized UART input | An idle read interval leaves the partial line intact. A line with more than 1200 non-CR bytes is discarded through LF and receives the original `Command too long (max 1200 chars)` error. Detected receive loss invalidates the frame through the next LF so a damaged request cannot ring the bell. |

M7 retains 115200 baud, the Arduino 1200-byte UART command limit, LF/CRLF input and the 2048-byte native UART RX ring. The native response limit is 4608 bytes before the newline. This accommodates the full 3500-byte stored lists, fields added for legacy defaults, and the response envelope. The Arduino source sets no UART response-length cap. The reference BLE limits are 3500 input bytes and 12000 output bytes. The M1/M2 bench console and JSON receiver are mutually exclusive. See [M7 test procedure](M7_HOLIDAY_VACATION_TEST.md).

Both security commands are BLE-only. M10 stages and applies PIN changes, and adds physical PIN recovery. [M10 PIN management test](M10_PIN_MANAGEMENT_TEST.md).

The M11 review maps the installed Flutter app's 18 commands to the 21 JSON commands supported by both firmware versions. The app sets the RTC with `SYNC_RTC` after unrestricted authentication and reads it back with `GET_TIME`. The dashboard then loads profiles, holidays and active-profile schedules. **Copy Profile** uses the existing profile and schedule commands in sequence. [M11 compatibility matrix and Android acceptance](M11_FLUTTER_INTEGRATION_TEST.md).

## JSON and UART framing

- UART uses 115200 baud and LF to submit one JSON object per line. CR bytes are discarded and the accumulated line is trimmed. Blank lines are ignored. The buffer limit before trimming is 1200 bytes. Excess input is discarded through LF, then the error below is printed. There is no UART line timeout. Responses are followed by a Serial newline and diagnostics can appear between replies.
- `cmd` must be a JSON string and uses exact case. Required values have the types below. Optional fields tested with `isNull()` treat explicit JSON `null` as omitted. Extra fields the command does not read are ignored. Updates retain omitted fields, except where a type change resets the old date/day data. IDs and integer values must pass ArduinoJson `is<int>()` (signed ESP32 `int`). IDs are unique within their own collection, with schedule IDs global across profiles.
- Generic replies use `status`, `cmd` and `message`, plus `id` only when the response builder receives a positive ID. List/read commands and security status have the specific shapes below. Use JSON booleans and numbers where shown, and strings for date/time fields, names, types and PINs.

| Input | Exact ordinary JSON error |
| --- | --- |
| `{` or `[]` | `{"status":"error","cmd":"UNKNOWN","message":"Invalid JSON command"}` |
| `{}` or `{"cmd":5}` | `{"status":"error","cmd":"UNKNOWN","message":"cmd must be a string"}` |
| `{"cmd":"get_time"}` | `{"status":"error","cmd":"get_time","message":"Unknown command"}` |
| UART line over 1200 bytes | `{"status":"error","cmd":"UNKNOWN","message":"Command too long (max 1200 chars)"}` |
| `{"cmd":"CHANGE_PIN"}` on UART | `{"status":"error","cmd":"CHANGE_PIN","message":"Unknown command"}` |
| `{"cmd":"GET_SECURITY_STATUS"}` on UART | `{"status":"error","cmd":"GET_SECURITY_STATUS","message":"Unknown command"}` |
| `{"cmd":"GET_SCHEDULES"}` on authenticated BLE with `needchg=true` | `{"status":"error","cmd":"SECURITY","message":"Change default pairing PIN first"}` |

The forced-change BLE gate runs before ordinary JSON validation. While gated it returns the `SECURITY` error for ordinary input that does not parse to an allowed command, including malformed JSON. BLE transport frames are handled before command dispatch.

## RTC and manual bell

| Request | Success response | Example error response |
| --- | --- | --- |
| `{"cmd":"GET_TIME"}` | `{"status":"success","cmd":"GET_TIME","rtc_ready":true,"datetime":"2026-12-15T08:30:00"}` | No command-specific error. When unready, the shape is the same with `rtc_ready:false` and the timestamp read from the RTC. |
| `{"cmd":"SYNC_RTC","datetime":"2026-12-15T08:30:00"}` | `{"status":"success","cmd":"SYNC_RTC","message":"DS3231 RTC synchronized to supplied local date/time"}` | `{"status":"error","cmd":"SYNC_RTC","message":"Invalid local datetime; use YYYY-MM-DDTHH:MM:SS"}` |
| `{"cmd":"TEST_BELL","duration":3000}` | `{"status":"success","cmd":"TEST_BELL","message":"Manual LED test started"}` | `{"status":"error","cmd":"TEST_BELL","message":"Bell is already ringing"}` |
| `{"cmd":"STOP_BELL"}` | `{"status":"success","cmd":"STOP_BELL","message":"Bell stopped and pending rings cleared"}` | No command-specific error. |

`SYNC_RTC` requires a string in exact local format `YYYY-MM-DDTHH:MM:SS`. Calendar dates are Gregorian (2000–2099 inclusive), hours `00`–`23`, minutes and seconds `00`–`59`. Wrong type or absence yields `datetime is required: YYYY-MM-DDTHH:MM:SS`. A string with invalid format or value yields the error shown above. `TEST_BELL` requires integer `duration` from 1000 through 60000 ms. Missing, mistyped or out-of-range values yield `duration must be 1000..60000 milliseconds` before the active-bell check. Test starts all three outputs. Stop is unconditional.

## Schedules

| Request | Success response | Example error response |
| --- | --- | --- |
| `{"cmd":"GET_SCHEDULES"}` | `{"status":"success","cmd":"GET_SCHEDULES","message":"Schedules loaded from ESP32 memory","active_profile_id":1,"profile_id":1,"count":1,"schedules":[{"id":11,"profile_id":1,"name":"First bell","type":"WEEKLY","days":[1,2,3,4,5],"time":"09:00","duration":3000,"enabled":true}]}` | `{"status":"error","cmd":"GET_SCHEDULES","message":"Profile not found","id":99}` |
| `{"cmd":"ADD_SCHEDULE","id":11,"name":"First bell","type":"WEEKLY","days":[1,2,3,4,5],"time":"09:00","duration":3000}` | `{"status":"success","cmd":"ADD_SCHEDULE","message":"Schedule 11 added and saved to flash","id":11}` | `{"status":"error","cmd":"ADD_SCHEDULE","message":"Schedule ID already exists","id":11}` |
| `{"cmd":"UPDATE_SCHEDULE","id":11,"time":"09:05","enabled":false}` | `{"status":"success","cmd":"UPDATE_SCHEDULE","message":"Schedule 11 updated and saved to flash","id":11}` | `{"status":"error","cmd":"UPDATE_SCHEDULE","message":"time must be HH:MM (24-hour format)","id":11}` |
| `{"cmd":"DELETE_SCHEDULE","id":11}` | `{"status":"success","cmd":"DELETE_SCHEDULE","message":"Schedule 11 deleted from flash","id":11}` | `{"status":"error","cmd":"DELETE_SCHEDULE","message":"Schedule ID not found","id":11}` |
| `{"cmd":"CLEAR_SCHEDULES","confirm":true}` | `{"status":"success","cmd":"CLEAR_SCHEDULES","message":"All schedules deleted from flash"}` | `{"status":"error","cmd":"CLEAR_SCHEDULES","message":"Use confirm:true to erase all schedules"}` |

- `GET_SCHEDULES` defaults to the active profile. `{"cmd":"GET_SCHEDULES","profile_id":2}` selects that profile, including a disabled one if it exists. `{"cmd":"GET_SCHEDULES","all":true}` selects all profiles and omits the response's top-level `profile_id`. Both parameter types are validated even when `all` is true. With `all:true`, the supplied integer `profile_id` need not exist. Empty results use `count:0` and `schedules:[]`.
- Add requires a positive `id`, exact type `WEEKLY` or `DATES`, string `time` in `HH:MM` (24-hour zero-padded format), integer `duration` in 1000–60000 ms, and the corresponding nonempty `days` or `dates` array. `profile_id` defaults to active on add and is retained on update. If supplied it must be a positive integer. The final target profile must exist, even if disabled. `name` defaults to `Bell` and is limited to 1–24 bytes by `strlen`. `enabled` defaults to `true` and must be a boolean when supplied.
- Weekly `days` elements are integers `0`–`6` (Sun–Sat). Duplicate weekdays collapse and responses list them in ascending order. Dated `dates` elements are valid `YYYY-MM-DD` strings (2000–2099). Duplicate dates collapse in first-seen order and at most ten distinct dates are allowed. A non-null array for the other type is rejected. Example `{"cmd":"ADD_SCHEDULE","id":12,"type":"DATES","time":"13:30","duration":1000,"dates":["2026-12-15"]}` replies with `{"status":"success","cmd":"ADD_SCHEDULE","message":"Schedule 12 added and saved to flash","id":12}`. Its list entry is `{"id":12,"profile_id":1,"name":"Bell","type":"DATES","dates":["2026-12-15"],"time":"13:30","duration":1000,"enabled":true}` with profile 1 active.
- Update and delete require the existing `id`. A type change needs the new type's array because old matching fields are reset. `CLEAR_SCHEDULES` requires the boolean `true` and clears every profile's schedules. There are at most 20 schedules in total.
- To enable or disable a schedule, send `{"cmd":"UPDATE_SCHEDULE","id":11,"enabled":true}` or the same request with `false`. Either successful update returns `{"status":"success","cmd":"UPDATE_SCHEDULE","message":"Schedule 11 updated and saved to flash","id":11}`. `ENABLE_SCHEDULE` is unknown in both firmware versions.

| Command or stage | Exact error `message` strings | Response `id` |
| --- | --- | --- |
| `GET_SCHEDULES` filters | `all must be boolean` · `profile_id must be integer` | Omitted |
| `GET_SCHEDULES` selection | `Profile not found` | Requested profile ID if positive |
| Add/update/delete ID check | `A positive id is required` | Omitted |
| Add duplicate or update/delete missing | `Schedule ID already exists` · `Schedule ID not found` | Schedule ID |
| Add at capacity | `Maximum 20 schedules reached` | Omitted |
| Add required types | `new schedule needs type, time, duration, and id` | Schedule ID |
| Add/update fields | `profile_id must be a positive integer` · `type must be a string` · `type must be WEEKLY or DATES` · `name must be text` · `name must contain 1 to 24 characters` · `time must be HH:MM (24-hour format)` · `duration must be 1000..60000 milliseconds` · `enabled must be true or false` | Schedule ID |
| Add/update weekly | `WEEKLY schedules use days, not dates` · `days must be an array` · `days must contain numbers 0..6 (Sun..Sat)` · `WEEKLY needs at least one valid day` | Schedule ID |
| Add/update dates | `DATES schedules use dates, not days` · `dates must be an array` · `dates must be valid YYYY-MM-DD values (2000..2099)` · `too many dates in one schedule (max 10)` · `DATES needs at least one date` | Schedule ID |
| Add/update target | `Target profile does not exist` | Schedule ID |
| Clear confirmation | `Use confirm:true to erase all schedules` | Omitted |
| Saving any schedule mutation | `Unable to save changes to flash: not enough RAM to serialize schedules` · `Unable to save changes to flash: schedule JSON exceeds 3500 bytes; delete some schedules/dates` · `Unable to save changes to flash: cannot open ESP32 flash storage` · `Unable to save changes to flash: NVS write failed; old schedules kept in RAM` | Schedule ID for add/update/delete. Omitted for clear. |

The shared storage validator uses `id must be a positive integer` for invalid stored schedule IDs. Its guards `changing to WEEKLY requires days` and `changing to DATES requires dates` sit after the nonempty checks. With a type change and missing or null array, the earlier `WEEKLY needs at least one valid day` or `DATES needs at least one date` is the command reply.

If M4 cannot initialize NVS or validate the complete schedule and profile data, a schedule request that reaches storage returns `{"status":"error","cmd":"GET_SCHEDULES","message":"Unable to load schedules from flash"}`, with the corresponding command name for mutations. Suspect storage is left as found. M4 retains the previous readable RAM snapshot when a write fails. An uncertain write or failed commit blocks further mutations until restart. A list response that cannot allocate its result returns `{"status":"error","cmd":"GET_SCHEDULES","message":"Unable to list schedules: not enough RAM"}`.

## Schedule profiles

| Request | Success response | Example error response |
| --- | --- | --- |
| `{"cmd":"GET_PROFILES"}` | `{"status":"success","cmd":"GET_PROFILES","active_profile_id":1,"count":1,"profiles":[{"id":1,"name":"Default","description":"","enabled":true,"schedule_count":0}]}` | `{"status":"error","cmd":"GET_PROFILES","message":"Unable to load profiles from flash"}` on the native firmware if profiles are unavailable. |
| `{"cmd":"ADD_PROFILE","id":2,"name":"Exam","description":"Exam timetable"}` | `{"status":"success","cmd":"ADD_PROFILE","message":"Profile created and saved to flash","id":2}` | `{"status":"error","cmd":"ADD_PROFILE","message":"Profile ID already exists","id":2}` |
| `{"cmd":"UPDATE_PROFILE","id":2,"name":"Examination"}` | `{"status":"success","cmd":"UPDATE_PROFILE","message":"Profile updated and saved to flash","id":2}` | `{"status":"error","cmd":"UPDATE_PROFILE","message":"Cannot disable the active profile","id":2}` |
| `{"cmd":"SET_ACTIVE_PROFILE","id":2}` | `{"status":"success","cmd":"SET_ACTIVE_PROFILE","message":"Active profile changed and saved to flash","id":2}` | `{"status":"error","cmd":"SET_ACTIVE_PROFILE","message":"Disabled profile cannot be activated","id":2}` |
| `{"cmd":"DELETE_PROFILE","id":2}` | `{"status":"success","cmd":"DELETE_PROFILE","message":"Profile deleted from flash","id":2}` | `{"status":"error","cmd":"DELETE_PROFILE","message":"Switch to another profile first","id":2}` |

`GET_PROFILES` counts every profile and every associated schedule, including disabled ones. Mutations require a positive `id`. Add requires a unique ID and string `name` (1–24 bytes). Description defaults to the empty string and accepts 0–64 bytes. `enabled` defaults to `true`. Update accepts any subset of name, description and enabled after the ID check. The active profile cannot be disabled or deleted. Profile ID 1 cannot be deleted under any selection. A profile with any attached schedule cannot be deleted. Selection requires an existing enabled profile. The eight-profile limit includes Default.

| Command or stage | Exact error `message` strings | Response `id` |
| --- | --- | --- |
| All profile mutations | `A positive profile id is required` | Omitted |
| Add uniqueness / capacity / required name | `Profile ID already exists` · `Maximum 8 profiles reached` · `New profile requires name` | Omitted only for capacity |
| Add/update fields | `name must be text` · `Profile name must be 1..24 bytes` · `description must be text` · `description must be at most 64 bytes` · `enabled must be true or false` | Profile ID. Add's required-name check precedes name validation. |
| Update/delete/select lookup | `Profile not found` | Profile ID |
| Update active profile | `Cannot disable the active profile` | Profile ID |
| Delete restrictions, checked in order | `Default profile cannot be deleted` · `Switch to another profile first` · `Profile has schedules; move/delete them before deleting profile` | Profile ID |
| Select disabled | `Disabled profile cannot be activated` | Profile ID |
| Save | `Flash save failed: Insufficient RAM serializing profiles` · `Flash save failed: Profiles JSON exceeds 3000 bytes` · `Flash save failed: Cannot open flash for profiles` · `Flash save failed: Could not save profiles to flash` | Profile ID |

`Profile id must be a positive integer` is the storage validator's error for a bad record ID. `Unknown profile command` is an internal fallback. Dispatcher routing keeps it out of ordinary wire replies.

Use `{"cmd":"UPDATE_PROFILE","id":2,"enabled":false}` to disable an inactive profile and the same request with `true` to enable it. An inactive Default can be temporarily disabled. Selecting the already active profile returns the original success reply and reuses the previously committed value. A real switch keeps every schedule in place, stops automatic ringing and drops queued rings in the bench build, and lets a manual ring finish.

If schedule storage is unavailable or its last write outcome is uncertain, native `GET_PROFILES` and an otherwise eligible `DELETE_PROFILE` return `Unable to verify profile schedules`. Delete includes the requested ID. Native `GET_PROFILES` can also report `Unable to list profiles: not enough RAM`. After an uncertain profile write, subsequent profile edits return the flash-save error and schedule edits return `Profile storage state uncertain; restart required`. Manual bell commands remain available.

## Holidays and vacations

| Request | Success response | Example error response |
| --- | --- | --- |
| `{"cmd":"GET_HOLIDAYS"}` | `{"status":"success","cmd":"GET_HOLIDAYS","count":2,"holidays":[{"id":1,"name":"Holiday","type":"HOLIDAY","dates":["2026-12-15"],"enabled":true},{"id":2,"name":"Winter break","type":"VACATION","start_date":"2026-12-20","end_date":"2027-01-05","enabled":true}]}` | `{"status":"error","cmd":"GET_HOLIDAYS","message":"Unable to load holidays from flash"}` if the native store is unavailable. An empty list uses `count:0` and `holidays:[]`. |
| `{"cmd":"ADD_HOLIDAY","id":1,"name":"Holiday","type":"HOLIDAY","dates":["2026-12-15"]}` | `{"status":"success","cmd":"ADD_HOLIDAY","message":"Holiday/vacation added and saved to flash","id":1}` | `{"status":"error","cmd":"ADD_HOLIDAY","message":"HOLIDAY needs at least one date","id":1}` |
| `{"cmd":"ADD_HOLIDAY","id":2,"name":"Winter break","type":"VACATION","start_date":"2026-12-20","end_date":"2027-01-05"}` | `{"status":"success","cmd":"ADD_HOLIDAY","message":"Holiday/vacation added and saved to flash","id":2}` | `{"status":"error","cmd":"ADD_HOLIDAY","message":"VACATION needs valid start_date <= end_date","id":2}` |
| `{"cmd":"UPDATE_HOLIDAY","id":2,"end_date":"2027-01-07"}` | `{"status":"success","cmd":"UPDATE_HOLIDAY","message":"Holiday/vacation updated and saved to flash","id":2}` | `{"status":"error","cmd":"UPDATE_HOLIDAY","message":"Invalid end_date YYYY-MM-DD","id":2}` |
| `{"cmd":"DELETE_HOLIDAY","id":1}` | `{"status":"success","cmd":"DELETE_HOLIDAY","message":"Holiday/vacation deleted from flash","id":1}` | `{"status":"error","cmd":"DELETE_HOLIDAY","message":"Holiday not found","id":1}` |
| `{"cmd":"CLEAR_HOLIDAYS","confirm":true}` | `{"status":"success","cmd":"CLEAR_HOLIDAYS","message":"All holidays deleted from flash"}` | `{"status":"error","cmd":"CLEAR_HOLIDAYS","message":"Use confirm:true to clear all holidays"}` |

Add requires positive unique `id`, exact `type`, string `name` (1–24 bytes) and the type-specific date fields. `enabled` defaults to `true`. `HOLIDAY` has 1–10 distinct valid `dates` with duplicates collapsed in first-seen order. `VACATION` takes `start_date` and `end_date`, with both ends included and equal dates allowed. All date fields use Gregorian `YYYY-MM-DD` in 2000–2099. Supplying a non-null date field for the other type is rejected. Update retains omitted fields unless changing type, in which case the new dates or both endpoints must be supplied. Delete requires an existing positive ID. Clear requires actual boolean `true`. The combined cap is 20 records.

| Command or stage | Exact error `message` strings | Response `id` |
| --- | --- | --- |
| Add/update/delete ID check | `A positive holiday id is required` | Omitted |
| Lookup | `Holiday ID already exists` · `Holiday not found` | Holiday ID |
| Add at capacity | `Maximum 20 holiday records reached` | Omitted |
| Add required types | `New holiday needs positive id, name and type` | Holiday ID |
| Add/update fields | `type must be HOLIDAY or VACATION` · `name must be text` · `Holiday name must be 1..24 bytes` · `enabled must be boolean` | Holiday ID |
| Add/update `HOLIDAY` | `HOLIDAY requires dates, not start_date/end_date` · `dates must be an array` · `Invalid date; use YYYY-MM-DD (2000..2099)` · `Maximum 10 dates per holiday` · `HOLIDAY needs at least one date` | Holiday ID |
| Add/update `VACATION` | `VACATION requires start_date/end_date, not dates` · `Invalid start_date YYYY-MM-DD` · `Invalid end_date YYYY-MM-DD` · `VACATION needs valid start_date <= end_date` | Holiday ID |
| Clear confirmation | `Use confirm:true to clear all holidays` | Omitted |
| Save | `Flash save failed: Insufficient RAM serializing holidays` · `Flash save failed: Holiday JSON exceeds 3500 bytes` · `Flash save failed: Cannot open flash for holidays` · `Flash save failed: Failed writing holidays to flash` | Holiday ID for add/update/delete. Omitted for clear. |

`Unknown holiday command` is an internal fallback excluded by ordinary dispatcher routing.

Use `UPDATE_HOLIDAY` with `enabled:true` or `enabled:false` to change eligibility. Rules apply across all profiles. A successful holiday or vacation mutation stops an active automatic ring and clears pending rings, while a manual ring finishes as usual. Removing a block in the current minute does not replay that minute or earlier missed rings.

An unreadable or corrupt native store returns `Unable to load holidays from flash` on reads and otherwise valid mutations. This error includes the record ID for add, update and delete. An indeterminate write preserves the last readable snapshot, blocks automatic ringing and rejects further changes with the flash-save error until reboot. Native `GET_HOLIDAYS` can also return `Unable to list holidays: not enough RAM`.

<a id="native-esp-idf-m8-short-ble-commands"></a>
<a id="native-esp-idf-m9-ble-commands"></a>

## Native ESP-IDF BLE commands

Send JSON as UTF-8 without a line ending. Each RX write uses GATT write with response and accepts up to `min(MTU - 3, 244)` bytes. The RX queue has four entries. Short requests can use a single write. Longer requests use `@BEGIN`, raw byte fragments in order and `@END`, up to 3500 JSON bytes. Replies up to `min(MTU - 3, 100)` bytes arrive as one frame. Larger replies up to 12000 JSON bytes use the V1.8 `@START`/`@NEXT` exchange below. Android SmartBell requests ATT MTU 247 automatically. TX retains the latest frame for protected reads within the current connection. A GATT write response acknowledges ATT acceptance. The command's JSON reply confirms the application result.

| Condition or request | Exact response or behavior |
| --- | --- |
| Link has no authenticated, encrypted Secure Connections session | Protected GATT operations fail. No command runs and no JSON response is sent. |
| `{"cmd":"GET_TIME"}` on authenticated BLE | The same response as UART, for example `{"status":"success","cmd":"GET_TIME","rtc_ready":true,"datetime":"2026-12-15T11:27:02"}`. |
| `{"cmd":"GET_SECURITY_STATUS"}` on authenticated BLE with default-PIN restrictions | `{"status":"success","cmd":"GET_SECURITY_STATUS","pin_change_required":true,"reset_gpio":25}` with the default wiring. `reset_gpio` reports the selected recovery GPIO. An unrestricted configuration returns `false`. |
| Other JSON, including malformed input, while the PIN-change requirement is active | `{"status":"error","cmd":"SECURITY","message":"Change default pairing PIN first"}`. The allowlist is `GET_TIME`, `GET_SECURITY_STATUS` and `CHANGE_PIN`. |
| Valid `CHANGE_PIN` on authenticated BLE | `{"status":"success","cmd":"CHANGE_PIN","message":"PIN staged; rebooting"}` after NVS staging succeeds. |
| RTC, manual bell, schedule, profile and holiday commands on an unrestricted authenticated link | The same command handlers and JSON replies as UART, including writes. |
| A reply exceeds the 12000-byte BLE JSON limit | `@ERROR:TOO_LARGE`. |
| Internal command processing failure | `@ERROR:INTERNAL`. |
| Oversize RX write, prepare write or full queue | An ATT error. A gap in accepted writes invalidates the incoming assembly. Retry using `@CANCEL` or a fresh `@BEGIN`. |

M10 keeps the M8 device name, UUIDs, characteristic properties and security permissions. Each control or data write requires the current link's authenticated, MITM-protected encrypted session. The dispatcher checks authorization again before processing completed JSON. Disconnect clears queued writes, transfers, subscription and cached TX data. In normal operation, advertising resumes after at least 300 ms. [M10 app test](M10_PIN_MANAGEMENT_TEST.md), [M9 multipart app test](M9_BLE_MULTIPART_TEST.md), [M8 GATT and security](M8_BLE_SECURITY_TEST.md), [ESP-IDF v5.5.4 GATT server API](https://docs.espressif.com/projects/esp-idf/en/v5.5.4/esp32/api-reference/bluetooth/esp_gatts.html).

### Native PIN change and recovery

`CHANGE_PIN` accepts `current_pin` and `new_pin` as six ASCII digits in JSON strings, for example `{"cmd":"CHANGE_PIN","current_pin":"123456","new_pin":"042638"}`. M10 accepts leading zeros in line with the installed SmartBell app. The new value must differ from the active PIN, the configured factory PIN and the original factory value. Validation uses the active value loaded from NVS. A rejected request returns `{"status":"error","cmd":"CHANGE_PIN","message":"Current PIN incorrect"}` with the appropriate message from the Arduino section below. [Factory PIN setup](M13_MENUCONFIG_GUIDE.md#set-the-factory-pairing-pin).

Once staged, M10 makes the acknowledgment available through TX and waits about six seconds before rebooting. The usual MTU 247 lets the app read the full 73-byte JSON acknowledgment from TX if the notification times out. At small MTUs, the same reply uses the normal `@START` and `@NEXT` exchange. During the countdown, `@NEXT` can drain the reply. Other writes receive `@ERROR:RESTARTING` via notification while TX reads retain the most recent reply frame. Boot revokes the old bonds and commits the PIN before advertising. The physical recovery button is the only reset path. [M10 testing and expected logs](M10_PIN_MANAGEMENT_TEST.md), [Native security storage](NVS_STORAGE_FORMAT.md#native-m10-pin-transitions).

## Arduino BLE-only security commands

| Request | Success response | Example error response |
| --- | --- | --- |
| `{"cmd":"GET_SECURITY_STATUS"}` | `{"status":"success","cmd":"GET_SECURITY_STATUS","pin_change_required":true,"reset_gpio":4}` | No security-status-specific error. Authentication and the transport gate still apply. |
| `{"cmd":"CHANGE_PIN","current_pin":"123456","new_pin":"654321"}` | `{"status":"success","cmd":"CHANGE_PIN","message":"PIN staged; rebooting"}` | `{"status":"error","cmd":"CHANGE_PIN","message":"Current PIN incorrect"}` |

`pin_change_required` reflects stored or staged change state. It is `false` after applying the example new PIN. Both PIN inputs must be JSON strings with exactly six ASCII digits and numeric value `100000`–`999999`, so a leading `0` is rejected. The first check is storage readiness, followed by staged/restart state, string types, digits/range, current PIN equality, new PIN difference, nondefault new PIN, and the NVS staging result, in that order.

The `CHANGE_PIN` error envelope above has no `id`. Its exact `message` options in precedence order are `Security NVS unavailable`, `Reboot already scheduled`, `Use 6-digit PIN strings`, `Invalid six-digit PIN`, `Current PIN incorrect`, `New PIN must differ`, `Choose a non-default PIN`, and `Unable to stage PIN in flash`. BLE typically rejects input captured during a restart with `@ERROR:RESTARTING` before this handler runs. `{"status":"error","cmd":"UNKNOWN","message":"Invalid security JSON"}` and `{"status":"error","cmd":"UNKNOWN","message":"Unknown security command"}` are internal security-handler fallbacks. The BLE dispatcher parses and routes the two known names before calling the handler.

## Arduino BLE GATT and authentication

Device name `SmartBell-01`, service `28a5d000-7caa-4c1f-9227-7a4e09bd0001`. Advertising includes the service and enables scan response. Local MTU is set to 247. The firmware uses the negotiated peer MTU to size outbound frames.

The installed Arduino Bluedroid advertising defaults use connectable `ADV_TYPE_IND`, a public own address, all three advertising channels, an unrestricted scan/connection filter and interval settings `0x20`–`0x40` (20–40 ms). The sketch uses those interval defaults and supplies the service UUID and scan-response setting.

| Attribute | UUID | Properties, permissions and value |
| --- | --- | --- |
| Status | `28a5d000-7caa-4c1f-9227-7a4e09bd0002` | Advertised property `READ`, with no explicit permission override. The core characteristic default is `ESP_GATT_PERM_READ | ESP_GATT_PERM_WRITE`. The sketch sets the text value `SmartBell V1.8 Secure` at startup. |
| RX | `28a5d000-7caa-4c1f-9227-7a4e09bd0003` | Advertised property `WRITE`. Access `ESP_GATT_PERM_WRITE_ENC_MITM`. Use write with response. |
| TX | `28a5d000-7caa-4c1f-9227-7a4e09bd0004` | Advertised properties `READ` and `NOTIFY`. Access `ESP_GATT_PERM_READ_ENC_MITM`. Initial value `{"status":"ready"}`. After a send, reading yields the last value assigned to the characteristic. |
| TX CCCD | `0x2902` | Arduino `BLE2902`, initially `00 00`, with core default descriptor read/write permissions. Enable TX notifications via this descriptor. The application gates emission on an authenticated connection. |

The Arduino code also ORs in `PROPERTY_WRITE_AUTHEN` for RX and `PROPERTY_READ_AUTHEN` for TX. Both constants are zero in the installed Arduino Bluedroid wrapper. The explicit `setAccessPermissions()` calls define the authenticated access.

The firmware requests bonding, MITM and Secure Connections, display-only IO capability (`ESP_IO_CAP_OUT`), a static numeric passkey, and 16-byte keys. The installed wrapper sets `ESP_LE_AUTH_BOND | ESP_LE_AUTH_REQ_MITM | ESP_LE_AUTH_REQ_SC_ONLY` and the MITM encryption level. Application authentication requires the successful GAP result's MITM bit. Security callbacks accept peer security requests. Unauthenticated writes can receive a GATT error. Any command reaching the application queue without an authenticated, connected link is dropped with a Serial diagnostic and no JSON reply. Initial or recovered `123456` requires changing the PIN for unrestricted BLE access. Phones may need to forget the old bond after the reboot and pair again.

The installed core's `BLESecurity` constructor applies `ESP_BLE_ENC_KEY_MASK | ESP_BLE_ID_KEY_MASK` for both initiator and responder key distribution. Its `m_forceSecurity` default is true, so the wrapper can initiate pairing/security at connection time, before protected characteristic access.

## BLE multipart framing and bounds

The native M9 wire flow follows Arduino V1.8. The table lists the reference's limits and behavior. M9 uses the same ATT payload cap and timeout intervals. Native RX copies explicit byte lengths and rejects a full queue at the ATT layer. Embedded NUL and invalid UTF-8 fail the native JSON validator.

Treat notification payloads and lengths as bytes. Buffer raw response fragments in order and decode UTF-8/JSON after reassembly because a split can fall inside a multibyte character. For input, controls are compared after trimming, while data fragments are appended as received. Embedded zero bytes are unsuitable for RX because the queue uses a C-string buffer. The direct and multipart paths use the same JSON dispatcher.

| Limit | Source behavior |
| --- | --- |
| Individual RX write | 1–255 bytes accepted by the app callback. Ordinary ATT writes also have the negotiated `MTU - 3` constraint (244 bytes at MTU 247). Empty writes are ignored. At 256 bytes or more the callback drops the write and logs the error. |
| RX queue | Four entries, each a 256-byte C-string buffer. A full queue drops the write and logs it, with no protocol error frame. The main loop takes one entry per tick. Pace client writes. |
| Multipart RX | At most 3500 accumulated bytes. Idle timeout triggers when elapsed time exceeds 30000 ms since `@BEGIN` or last accepted data fragment. Timeout clears the RX assembly and logs it, with no timeout notification. |
| TX notification | `min(max(peer_mtu, 23) - 3, 100)` bytes including any prefix. Fallback is 20 bytes without a connected peer/server. Thus MTU 247 gives a 100-byte app ceiling. Oversize notifications are logged and skipped. |
| Multipart TX | At most 12000 response bytes. Idle timeout triggers when elapsed exceeds 120000 ms since `@START` or last transmitted data chunk. Timeout clears the TX assembly and logs it, with no timeout notification. |

**Input.** Write JSON directly if it fits. For a long request write `@BEGIN`, each raw UTF-8 fragment, then `@END`. A new `@BEGIN` replaces an existing RX assembly. The example shows one write per line with no newline bytes in the writes.

```text
@BEGIN
{"cmd":"GET_
TIME"}
@END
```

**Output.** A response at or below the notification cap arrives as a single JSON notification. A longer response emits `@START:<total>` (decimal JSON byte count). For each `@NEXT` write, the server replies `@DATA:<seq>:<payload>`, sequence starting at 1. The payload capacity shrinks as the decimal sequence prefix grows. After receiving all advertised bytes, send one additional `@NEXT` for `@DONE`. TX remains busy until that write, cancellation, disconnect processing or timeout. The `@DATA` prefix ends at the second colon, and any remaining colons belong to payload data.

For example, with ATT MTU 23, the 73-byte `CHANGE_PIN` success JSON sends `@START:73` and then the following notifications, one per `@NEXT`. Drain them within the six-second restart countdown.

```text
@DATA:1:{"status":"s
@DATA:2:uccess","cmd
@DATA:3:":"CHANGE_PI
@DATA:4:N","message"
@DATA:5::"PIN staged
@DATA:6:; rebooting"
@DATA:7:}
@DONE
```

**Cancellation and precedence.** `@CANCEL` clears RX and TX with a Serial log and no notification. When restarting, only `@NEXT` is permitted. Otherwise `@NEXT` is handled before all transfer-busy checks, then `@CANCEL`, then the active TX buffer guard, then RX controls and JSON. Disconnect processing clears both assemblies and the queue, with advertising restarted after at least 300 ms. The TX attribute keeps the last value set by the application until overwritten.

| Exact transport error | Trigger |
| --- | --- |
| `@ERROR:RESTARTING` | Any write other than `@NEXT` consumed during the PIN restart countdown. |
| `@ERROR:RX_IN_PROGRESS` | `@NEXT` received during an active multipart RX. |
| `@ERROR:NO_RESPONSE` | `@NEXT` with neither an RX assembly nor a buffered TX response. |
| `@ERROR:MTU` | TX limit cannot fit the `@DATA:<seq>:` prefix and at least one payload byte. A defensive check with the present cap and response limits. |
| `@ERROR:TX_BUSY` | Pending TX response and a write other than `@NEXT` or `@CANCEL`, outside the restart gate. |
| `@ERROR:MEMORY` | Failed multipart RX buffer reservation on `@BEGIN` or failed copy of multipart TX response. |
| `@ERROR:EMPTY_JSON` | `@END` completed an empty active RX assembly. |
| `@ERROR:RX_TOO_LARGE` | Appending a fragment would exceed 3500 bytes. Drops the entire assembly. |
| `@ERROR:NO_RX_TRANSFER` | `@END` without an active RX assembly and without a busy TX response. |
| `@ERROR:TOO_LARGE` | JSON reply exceeds 12000 bytes. |

Control/error notifications use the same size check as data. At ATT MTU 23, `@ERROR:RX_IN_PROGRESS` and `@ERROR:NO_RX_TRANSFER` are each 21 bytes and exceed the 20-byte notification limit. The server logs the oversized notification and the client receives no such frame at that MTU.

Native multipart buffers are allocated at build time. After an overflow or detected write gap the firmware discards remaining RX fragments until `@END`, `@CANCEL`, a new `@BEGIN`, or the RX timeout. Notification submission failure leaves the latest frame cached for a protected TX read. A notification's local completion reports stack acceptance only.

Flutter subscribes and reads a TX baseline before each command, then disables notifications when the command finishes or fails. In M11, an enabled-to-disabled CCCD transition abandons both transfers on that link. Queued writes and late replies tied to the old subscription are discarded. TX keeps the latest frame for protected reads, so the next command can compare its reply against the baseline. The app's read fallback accepts a changed, complete short JSON reply with a matching `cmd` and relevant ID. Multipart responses require notifications in the app. A timeout can occur after a write has committed, so refresh the list before repeating an interrupted mutation. [M11 multipart behavior](M11_FLUTTER_INTEGRATION_TEST.md#multipart-and-tx-reads).
