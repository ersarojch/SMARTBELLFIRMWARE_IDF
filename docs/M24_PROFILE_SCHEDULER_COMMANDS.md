# M24 profile scheduling commands

Send one JSON object per line to the existing Development UART console at 115200 baud. The same commands are available through the existing authenticated BLE transfer. Dates and times are DS3231 local values. Responses below use a board with default profile `1` named `Regular School`, profile `2` named `Examination`, and a fresh activation table.

## Default profile

`SET_DEFAULT_PROFILE` requires a positive integer `profile_id` identifying an existing enabled profile. It saves the fallback and leaves any eligible timed period in control until that period ends.

Request

```json
{"cmd":"SET_DEFAULT_PROFILE","profile_id":1}
```

Response

```json
{"status":"success","cmd":"SET_DEFAULT_PROFILE","message":"Default profile saved to flash","id":1}
```

Request

```json
{"cmd":"GET_DEFAULT_PROFILE"}
```

Response

```json
{"status":"success","cmd":"GET_DEFAULT_PROFILE","profile_id":1,"name":"Regular School"}
```

## Create and retrieve a period

`ADD_PROFILE_SCHEDULE` requires `profile_id`, `start_date`, `start_time`, `end_date`, and `end_time`. Dates are `YYYY-MM-DD` in 2000–2099. Times are `HH:MM:SS` in 24-hour format. The end must be strictly after the start. `enabled` is optional and defaults to `true`. Firmware assigns the ID.

Request

```json
{"cmd":"ADD_PROFILE_SCHEDULE","profile_id":2,"start_date":"2026-12-20","start_time":"08:00:00","end_date":"2026-12-30","end_time":"17:00:00","enabled":true}
```

Response

```json
{"status":"success","cmd":"ADD_PROFILE_SCHEDULE","message":"Profile activation period added","id":1}
```

Request

```json
{"cmd":"GET_PROFILE_SCHEDULE","id":1}
```

Response

```json
{"status":"success","cmd":"GET_PROFILE_SCHEDULE","schedule":{"id":1,"profile_id":2,"start_date":"2026-12-20","start_time":"08:00:00","end_date":"2026-12-30","end_time":"17:00:00","enabled":true}}
```

## List periods

`GET_PROFILE_SCHEDULES` returns a page ordered by activation ID with disabled and expired records included. `limit` is optional and defaults to 16, with a valid range of 1–16. `after_id` is optional and defaults to 0. It is an exclusive cursor. Use a non-null `next_after_id` as the next request's `after_id`. `total` counts all stored periods and `count` counts the current page.

Request

```json
{"cmd":"GET_PROFILE_SCHEDULES"}
```

Response

```json
{"status":"success","cmd":"GET_PROFILE_SCHEDULES","count":1,"total":1,"next_after_id":null,"schedules":[{"id":1,"profile_id":2,"start_date":"2026-12-20","start_time":"08:00:00","end_date":"2026-12-30","end_time":"17:00:00","enabled":true}]}
```

Example next page request when a previous response returned `"next_after_id":16`

```json
{"cmd":"GET_PROFILE_SCHEDULES","after_id":16,"limit":16}
```

## Edit, enable, disable, and delete

`UPDATE_PROFILE_SCHEDULE` requires the activation `id`. It accepts any subset of the six add fields, retaining omitted values. `ENABLE_PROFILE_SCHEDULE` requires `id` and a boolean `enabled`. Enabled periods must be disjoint. `DELETE_PROFILE_SCHEDULE` removes the period identified by `id`.

Requests

```json
{"cmd":"UPDATE_PROFILE_SCHEDULE","id":1,"profile_id":2,"start_date":"2026-12-20","start_time":"09:00:00","end_date":"2026-12-30","end_time":"18:00:00","enabled":true}
{"cmd":"ENABLE_PROFILE_SCHEDULE","id":1,"enabled":false}
{"cmd":"ENABLE_PROFILE_SCHEDULE","id":1,"enabled":true}
{"cmd":"DELETE_PROFILE_SCHEDULE","id":1}
```

Responses

```json
{"status":"success","cmd":"UPDATE_PROFILE_SCHEDULE","message":"Profile activation period updated","id":1}
{"status":"success","cmd":"ENABLE_PROFILE_SCHEDULE","message":"Profile activation period disabled","id":1}
{"status":"success","cmd":"ENABLE_PROFILE_SCHEDULE","message":"Profile activation period enabled","id":1}
{"status":"success","cmd":"DELETE_PROFILE_SCHEDULE","message":"Profile activation period deleted","id":1}
```

## Scheduler status

Request

```json
{"cmd":"GET_PROFILE_SCHEDULER_STATUS"}
```

Response inside the example period, before its deletion

```json
{"status":"success","cmd":"GET_PROFILE_SCHEDULER_STATUS","rtc_valid":true,"datetime":"2026-12-21T10:00:00","default_profile_id":1,"default_profile_name":"Regular School","active_profile_id":2,"active_profile_name":"Examination","source":"SCHEDULED","activation_id":1,"activation_end":"2026-12-30T18:00:00","next_activation":null,"count":1,"enabled_count":1}
```

Example before the period starts

```json
{"status":"success","cmd":"GET_PROFILE_SCHEDULER_STATUS","rtc_valid":true,"datetime":"2026-12-20T08:59:59","default_profile_id":1,"default_profile_name":"Regular School","active_profile_id":1,"active_profile_name":"Regular School","source":"DEFAULT","activation_id":null,"activation_end":null,"next_activation":{"id":1,"profile_id":2,"start_date":"2026-12-20","start_time":"09:00:00","end_date":"2026-12-30","end_time":"18:00:00","enabled":true},"count":1,"enabled_count":1}
```

`next_activation` is the next future enabled period with an enabled profile. It is a full record or `null`. `enabled_count` includes all periods whose own enabled flag is true, including expired periods or periods with a disabled profile. `datetime` is the last validated scheduler sample or `null` when `rtc_valid` is false. An invalid clock gives `source:"DEFAULT"` and null activation fields. Unavailable storage gives an error.

## Error examples

```json
{"status":"error","cmd":"ADD_PROFILE_SCHEDULE","message":"Firmware assigns the profile activation ID"}
{"status":"error","cmd":"ADD_PROFILE_SCHEDULE","message":"Profile and both date/time endpoints are required"}
{"status":"error","cmd":"ADD_PROFILE_SCHEDULE","message":"Use a valid local date YYYY-MM-DD in 2000..2099"}
{"status":"error","cmd":"ADD_PROFILE_SCHEDULE","message":"Use a valid local time HH:MM:SS"}
{"status":"error","cmd":"ADD_PROFILE_SCHEDULE","message":"Profile activation end must be later than start"}
{"status":"error","cmd":"ADD_PROFILE_SCHEDULE","message":"Profile not found"}
{"status":"error","cmd":"ADD_PROFILE_SCHEDULE","message":"Overlapping enabled profile activation period"}
{"status":"error","cmd":"ADD_PROFILE_SCHEDULE","message":"Maximum profile activation records reached"}
{"status":"error","cmd":"ADD_PROFILE_SCHEDULE","message":"Not enough NVS space for profile activation periods"}
{"status":"error","cmd":"SET_DEFAULT_PROFILE","message":"Disabled profile cannot be activated","id":2}
{"status":"error","cmd":"GET_PROFILE_SCHEDULE","message":"Profile activation ID not found","id":98}
{"status":"error","cmd":"ENABLE_PROFILE_SCHEDULE","message":"enabled must be true or false","id":1}
{"status":"error","cmd":"GET_PROFILE_SCHEDULES","message":"limit must be an integer from 1 to 16"}
{"status":"error","cmd":"GET_PROFILE_SCHEDULER_STATUS","message":"Profile activation storage unavailable"}
{"status":"error","cmd":"UNKNOWN","message":"Invalid JSON command"}
```

Existing commands use the same reply shapes when a timed activation prevents the requested operation. For example, while profile 2 is scheduled, `{"cmd":"SET_ACTIVE_PROFILE","id":1}` returns the first response below. Deleting the referenced profile returns the second.

```json
{"status":"error","cmd":"SET_ACTIVE_PROFILE","message":"A profile activation is active; use SET_DEFAULT_PROFILE","id":1}
{"status":"error","cmd":"DELETE_PROFILE","message":"Profile is referenced by an activation period","id":2}
```

An unauthenticated BLE connection cannot reach this dispatcher. During the existing mandatory PIN-change phase, M24 commands get the existing security response.

```json
{"status":"error","cmd":"SECURITY","message":"Change default pairing PIN first"}
```

The maximum page is bounded for both transports. BLE continues to use the existing short and multipart reply mechanisms. The [integration notes](M24_APP_INTEGRATION.md) describe schedule edit scoping.
