# SmartBell V1.8 NVS storage and backup

## Application schema

The sketch's `Preferences.begin()` calls leave the partition-label argument empty. The installed Arduino-ESP32 3.3.4 `Preferences` implementation calls `nvs_open()` in this case and commits on each successful put/remove. Use the default `nvs` partition at the original device's confirmed offset and size. Namespace/key spelling and NVS value types are part of the compatibility contract. [ESP-IDF v5.5 NVS API](https://docs.espressif.com/projects/esp-idf/en/release-v5.5/esp32/api-reference/storage/nvs_flash.html).

| Namespace | Key | Arduino API / native NVS type | Format |
| --- | --- | --- | --- |
| `smartbell` | `list` | `putString` / NVS string (`nvs_set_str`) | Compact JSON root array of schedules, up to 3500 serialized bytes. |
| `smartbell` | `profiles` | `putString` / NVS string | Compact JSON root object with integer `active_profile_id` and array `profiles`, up to 3000 bytes. |
| `smartbell` | `holidays` | `putString` / NVS string | Compact JSON root array combining holidays and vacation intervals, up to 3500 bytes. |
| `bellsec` | `pairpin` | `putUInt` / `uint32_t` | Active numeric passkey. Arduino accepts 100000–999999. M10 accepts 0–999999 to match the app's six-digit strings. The first-use default is `123456`. |
| `bellsec` | `pending` | `putUInt` / `uint32_t` | Staged next PIN. Missing or zero means idle. M10 uses `1000000` to stage the PIN `000000`. A completed transition removes the key. |
| `bellsec` | `needchg` | `putBool` / `uint8_t` | `1` means change required, `0` means unrestricted. Arduino `getBool()` tests equality to `1`. |

NVS strings have a terminating zero, excluded from the application's reported payload length. For native reads, query the required buffer length including the terminator. The ESP-IDF string limit is 4000 bytes including that byte, and a write needs enough contiguous free entries in one NVS page. A full partition or fragmentation can cause a write to fail below the application's budgets. [ESP-IDF v5.5 NVS API](https://docs.espressif.com/projects/esp-idf/en/release-v5.5/esp32/api-reference/storage/nvs_flash.html#keys-and-values).

### Serialized values

This `smartbell/list` example holds a weekly and a dated schedule.

```json
[{"id":1,"profile_id":1,"name":"Morning","type":"WEEKLY","days":[1,2,3,4,5],"time":"09:00","duration":3000,"enabled":true},{"id":2,"profile_id":1,"name":"Assembly","type":"DATES","dates":["2026-12-15"],"time":"10:30","duration":1000,"enabled":true}]
```

Weekly records write `days` and dated records write `dates`. `duration` is milliseconds. Dates are serialized as strings and represented by integer keys in memory. `lastRingDate` and `pending` in the schedule struct are runtime state. `CLEAR_SCHEDULES` writes `[]`.

This `smartbell/profiles` example has Default active and an alternate exam profile.

```json
{"active_profile_id":1,"profiles":[{"id":1,"name":"Default","description":"","enabled":true},{"id":2,"name":"Exam","description":"Exam timetable","enabled":true}]}
```

`schedule_count` is synthesized in `GET_PROFILES`. The stored records have only `id`, `name`, `description` and `enabled`.

This `smartbell/holidays` example has one date and one vacation interval.

```json
[{"id":1,"name":"Holiday","type":"HOLIDAY","dates":["2026-12-15"],"enabled":true},{"id":2,"name":"Winter break","type":"VACATION","start_date":"2026-12-20","end_date":"2027-01-05","enabled":true}]
```

`CLEAR_HOLIDAYS` writes `[]`. The DS3231 maintains its own clock. There is no application NVS key for RTC time or readiness.

### Load, update and failure behavior

| Data | Boot behavior |
| --- | --- |
| Profiles | Seed RAM with active, enabled `Default` (ID 1, empty description). If read-only namespace open fails, attempt to persist that Default. If the `profiles` key is absent, also attempt to persist Default. Existing JSON must have an integer `active_profile_id`, a nonempty array of at most eight valid objects with unique positive IDs, a profile ID 1 and an enabled profile matching the active ID. Any failed validation keeps RAM at the seeded default and returns failure without rewriting the existing value. An existing unreadable string uses an empty-string fallback and fails parsing. |
| Holidays | Start empty. Failed namespace open returns failure. Missing key or a failed string read uses `[]`. A malformed/non-array value, malformed member, overflow past 20 or duplicate ID rejects the whole collection and leaves RAM empty. A valid array is installed after all entries validate. |
| Schedules | Start empty. Failed namespace open returns failure. Missing key or a failed string read uses `[]`. Malformed/non-array JSON returns failure and leaves RAM empty. A valid array is loaded record by record, skipping non-objects, invalid records, duplicates after the first valid ID and entries after 20 accepted schedules. The load can report success with a partial result. Missing or null `profile_id` loads as 1 (V1.5 behavior). Profile existence is checked during command mutations and by the scheduler. |
| PIN | Open `bellsec` read/write. Missing, unusable or out-of-range `pairpin` falls back to `123456` and attempts to persist it. Read `needchg` with a default based on whether the loaded PIN is default. First boot, an invalid `pairpin` or a missing flag with default PIN forces and writes `true`. Read `pending` with zero fallback. An out-of-range nonzero value locks BLE, as do an open failure and unsuccessful required initialization writes. |

Schedule/profile/holiday mutations save the whole serialized collection and publish the candidate to live RAM only after a successful save. A future write after a partial/fallback load can replace stored records that were ignored on boot. The individual application loaders avoid erasing flash. The installed Arduino core also initializes NVS during `initArduino()` before the sketch and has an erase-and-retry branch for `ESP_ERR_NVS_NO_FREE_PAGES` and `ESP_ERR_NVS_NEW_VERSION_FOUND`. A native migration should surface such errors on a device with existing data and preserve the original partition for recovery.

PIN staging writes and commits `pending` first, then separately commits `needchg`. Only after both succeed does the transaction become staged in RAM and request a restart. Power loss or a write failure between them can leave a persisted pending PIN paired with the old flag. On boot the application brings up the BLE stack, removes old bonds through Bluedroid GAP, verifies the bond table is empty, writes and commits `pairpin`, then removes and commits `pending`. Power loss after the `pairpin` write can leave `pending` for another purge on restart. A failed purge/commit keeps BLE unavailable for that boot. Test these cases and retain backward-readable keys during the migration.

### SDK-owned state

The Arduino application calls the bond APIs and never parses Bluetooth storage. The installed classic ESP32 Arduino SDK enables Bluedroid SMP bond persistence in NVS. The installed v5.5.4 Bluedroid source uses namespace `bt_config.conf` and blobs named `bt_cfg_key0`, `bt_cfg_key1`, etc. They hold stack-owned section/key configuration text split at 1536-byte boundaries. Treat this as SDK implementation detail. The Arduino release uses its own prebuilt SDK revision. Neither the exact device contents nor compatibility of existing bonds have been verified. Keep the whole default NVS partition in the backup and let Bluedroid manage its own records.

The Arduino SDK configuration also enables PHY calibration storage. In the installed v5.5.4 PHY implementation, namespace `phy` holds `cal_version` (`uint32_t`), `cal_mac` (six-byte blob) and `cal_data` (SDK calibration blob). PHY checks its calibration format version and the device MAC when reading this data. Treat these as SDK-owned keys and preserve them in the raw backup.

## Native M4 persistence

- M4 initializes the default NVS partition with `nvs_flash_init()`. An initialization error leaves schedule commands unavailable. Manual bell and RTC commands remain available. There is no erase-and-retry path.
- M4 opens `smartbell` read-only during startup. Missing `profiles` supplies Default ID 1 in RAM without a flash write. A valid `profiles` object provides the known IDs and the persisted enabled active profile. Missing `list` supplies an empty collection. Legacy records with an omitted or null `profile_id` load with ID 1. Schedules that reference another positive ID retain that ID even when its profile is absent, and remain visible to `GET_SCHEDULES` with `all:true`.
- An unreadable or wrong-type key, invalid JSON or record, duplicate schedule ID, or over-limit collection rejects the whole load and keeps schedule commands unavailable, including clear. This deliberately differs from the Arduino schedule loader, which skips invalid entries and can subsequently replace the original list with a partial collection. M4 detects errors reported by NVS and validates the records NVS returns. Native NVS can recover at page level after an interrupted flash operation, so a key reported as missing by the SDK is treated as absent. Keep a verified raw backup for recovery.
- M4 serializes the full candidate list to the same `smartbell/list` key, checks the 3500-byte budget, calls `nvs_set_str()` and checks `nvs_commit()` before publishing the candidate to RAM. The schedule lock spans staging, storage and publication. A no-change update or repeat clear of a persisted empty list skips the write. Confirmed clear of a fresh device stores `[]`.
- An open, serialization or space failure leaves the published list unchanged. A commit failure or write result that leaves the on-flash outcome uncertain also locks mutations until reboot. Reads use the previous snapshot for that boot. A reboot reloads whichever valid string survived. A reset or lost UART acknowledgment during the operation can leave the command's outcome unknown to the caller. Query `GET_SCHEDULES` after reconnecting before retrying. [ESP-IDF v5.5 NVS API](https://docs.espressif.com/projects/esp-idf/en/release-v5.5/esp32/api-reference/storage/nvs_flash.html).
- Only `smartbell/list` is written by the M4 application. `smartbell/profiles` is read for context. Holidays, PIN state, bonds and SDK data are reserved for their owning modules. No binary structure conversion is needed for schedules.

## Native M6 profile persistence

- M6 loads `smartbell/profiles` before `smartbell/list`. A genuinely absent profile key gets a committed, enabled `Default` profile with ID 1, an empty description and active ID 1. This also covers an older installation with a schedule list and no profile key. Valid existing data loads as stored, including its active ID and its current name for ID 1.
- Profiles use the Arduino Preferences-compatible string and the same 3000-byte JSON budget. Every load requires a unique set of one to eight valid positive IDs, profile 1, and an existing enabled active ID. Wrong-type, unreadable, malformed or invalid data is preserved for recovery. Unlike the Arduino RAM fallback after a bad load, M6 leaves profile-dependent reads, edits and automatic ringing unavailable until the storage problem is resolved. Manual ringing and RTC commands remain available.
- Mutations serialize a candidate and publish it only after the write and commit succeed. A definite failure leaves the previous snapshot in use. An uncertain profile write retains the last readable RAM snapshot, blocks profile and schedule writes until reboot, and stops automatic ringing. After reconnecting, read `GET_PROFILES` and `GET_SCHEDULES` before retrying an interrupted operation.
- The timetable model serializes profile deletion checks with schedule assignment. An uncertain schedule commit blocks profile deletion because durable associations cannot be verified. Real profile switches write only `smartbell/profiles`. Same-value profile requests retain the Arduino success reply and reuse the committed data. `schedule_count` is synthesized from the schedule list. Holidays, PIN state, Bluetooth bonds and SDK data stay in their existing keys. [ESP-IDF v5.5 NVS API](https://docs.espressif.com/projects/esp-idf/en/release-v5.5/esp32/api-reference/storage/nvs_flash.html)

## Native M7 holiday persistence

- M7 reads `smartbell/holidays` as an NVS string using the Arduino-compatible array and 3500-byte JSON budget. It validates every entry before publishing any records. A missing key is an empty holiday list, with the first write deferred until a mutation. A saved `[]` is also an empty list.
- A wrong NVS type, read failure, malformed array, invalid field, duplicate record ID, or excessive size leaves automatic eligibility unavailable. The original key is preserved, including when `CLEAR_HOLIDAYS` is requested. This is stricter than accepting the Arduino fallback of an empty list after some storage failures.
- The loader checks key presence before reading the string. If a key found by NVS vanishes during the read, the loader blocks retries for that boot, including when the SDK invalidates the entry because its payload CRC fails. If NVS recovery has already discarded a damaged entry before the presence check runs, the public API reports it as absent. Keep a verified backup of deployed data.
- Successful mutations save only the holiday key. The timetable lock excludes readers until the new list is committed and published. Repeated identical updates reuse the saved value. An explicitly confirmed clear writes `[]` if the list was absent or nonempty.
- A definite write failure retains the prior in-memory restrictions. An uncertain write keeps the last readable snapshot available for inspection and blocks holiday mutations and automatic ringing through reboot. Re-read the list after restarting if the device reset before acknowledging a change. Schedule and profile records, holiday-independent manual ringing, and unrelated NVS keys remain available according to their own storage state. [ESP-IDF v5.5 NVS API](https://docs.espressif.com/projects/esp-idf/en/release-v5.5/esp32/api-reference/storage/nvs_flash.html)

## Native M8 security persistence

M8 uses the existing default NVS partition and the Arduino-compatible `bellsec` keys and scalar types above. It reads the stored types before reading the values. The Bluetooth stack starts only after the application security configuration has loaded successfully.

| Boot condition | Native M8 behavior |
| --- | --- |
| All three security keys absent | Commit the default `pairpin` as U32 and then `needchg=1` as U8. BLE starts with restricted access after both required operations succeed. |
| Valid default PIN and missing `needchg` | Commit the required flag. This also recovers an interrupted first boot after the PIN commit. |
| Valid default PIN with a stored zero flag | Require a PIN change in RAM and preserve the stored record. |
| Valid nondefault PIN | Use the stored PIN. `needchg=1` retains restrictions. A missing or zero flag follows the Arduino unrestricted access rule for a nondefault PIN. M8 still limits BLE to short reads. |
| `pending` absent or zero | Continue with the validated active PIN and change flag. |
| Any nonzero `pending`, missing PIN with other security records, invalid PIN/flag, type mismatch, NVS read error or required commit failure | Leave BLE unavailable and report the failure. Local UART and scheduler readiness follow their existing checks. Resolve staged PIN changes with the M10 recovery flow. |

M8 leaves `smartbell/list`, `smartbell/profiles` and `smartbell/holidays` under their existing components. The application makes no bond-removal or NVS erase calls. Bluedroid owns the bond records under `bt_config.conf`. It can invalidate an individual peer record for certain authentication failures. M8 refuses new peer addresses when the bond table reaches the configured limit of 15. Bond reuse from Arduino depends on the SDK records and peer identity and requires testing on the same device. [ESP-IDF v5.5.4 GAP API](https://docs.espressif.com/projects/esp-idf/en/v5.5.4/esp32/api-reference/bluetooth/esp_gap_ble.html), [Bluedroid bond storage implementation](https://github.com/espressif/esp-idf/blob/v5.5.4/components/bt/host/bluedroid/btc/core/btc_dm.c).

## Native M10 PIN transitions

1. After validating the active PIN over authenticated BLE, the firmware commits the new PIN to `bellsec/pending`. A valid physical hold uses the same key to stage `123456`. During staging, `pairpin` and `needchg` retain their previous values. A successful command reply means the pending key is committed. Flash errors return a command error. An uncertain write outcome pauses new BLE sessions until reboot.
2. On boot with a valid pending key, the firmware enables Bluedroid while advertising remains off. It removes each old BLE bond, checks the GAP completion events and verifies the SDK bond table is empty. After removals it reloads Bluedroid and checks the table again to detect stale bonds in the persisted SDK state.
3. With the old bond table verified empty, it commits the new `pairpin`, then commits `needchg=1` for the factory PIN or `0` for any other PIN. It then erases and commits only `bellsec/pending`. Advertising starts after the active passkey is applied to Bluedroid.

If power is lost after staging, or between the boot commits, the next boot sees the pending marker and retries. The target PIN determines the final change-required flag, including when loading a pending Arduino record whose old flag survived an interrupted stage. A failed purge or boot commit keeps BLE unavailable for that boot. UART and the automatic scheduler continue under their normal prerequisites. The `smartbell` records and DS3231 time stay under their existing owners. [ESP-IDF v5.5 NVS API](https://docs.espressif.com/projects/esp-idf/en/release-v5.5/esp32/api-reference/storage/nvs_flash.html), [ESP-IDF v5.5.4 GAP API](https://docs.espressif.com/projects/esp-idf/en/v5.5.4/esp32/api-reference/bluetooth/esp_gap_ble.html).

For a planned rollback to Arduino V1.8, use a nondefault PIN beginning with `1` through `9` and finish the PIN transition before flashing the reference image. The original reference treats leading-zero PINs as invalid, including the M10 pending sentinel for `000000`. The partition table, namespace and key types retain their original layout. [Arduino PIN validation](../reference_arduino/BellSecurity.cpp).

### Configurable factory pairing PIN

M13 lets a build select its six-digit factory PIN. A saved active `pairpin` survives a reflash. Physical recovery still writes the legacy value `123456` to `pending` as its recovery marker. On the next boot, the firmware resolves that marker to the build's chosen factory PIN and requires a change. The marker also lets interrupted first-time setup of a custom factory PIN resume without granting unrestricted access. `bellsec` key names and value types remain compatible. [Factory PIN setup](M13_MENUCONFIG_GUIDE.md#set-the-factory-pairing-pin).

### Rollback from an M15 build

Current firmware uses `bellsec/pairpin` and `bellsec/pending` as U32 and `bellsec/needchg` as U8. An obsolete `bellsec/setup_used` record is ignored and left in flash. A valid saved PIN and existing Bluetooth bonds carry through ordinary startup. A valid staged `pending` change or recovery completes through the M10 transaction above.

If interrupted M15 initialization left a `needchg` flag without `pairpin` or a valid legacy recovery marker, the restored validation keeps BLE unavailable and preserves the stored records. Make a backup before investigating that condition. [NVS backup procedure](#back-up-the-original-device-before-flashing).

## Partition compatibility

The sketch supplies no partition CSV or board-menu selection for the deployed device. The observed requirement is the default NVS partition with room for app keys, BLE bonds and SDK state. The sketch contains no filesystem or OTA application code. The installed Arduino core 3.3.4 board definition for ESP32 Dev Module offers several partition schemes. Its *default 4 MB* table is shown below for comparison. Read the original board's table to establish which scheme was actually flashed.

| Layout | Relevant entries (offset / size) |
| --- | --- |
| Installed Arduino core `tools/partitions/default.csv` | `nvs` `0x9000 / 0x5000`, `otadata` `0xe000 / 0x2000`, `app0` `0x10000 / 0x140000`, `app1` `0x150000 / 0x140000`, `spiffs` `0x290000 / 0x160000`, `coredump` `0x3f0000 / 0x10000` |
| M0–M3 single-app IDF table, 4 MB configuration | `nvs` `0x9000 / 0x6000`, `phy_init` `0xf000 / 0x1000`, `factory` `0x10000 / 0x100000` |
| M4–M14 custom ESP-IDF table, 4 MB configuration | `nvs` `0x9000 / 0x5000`, unassigned `0xe000–0xffff`, `factory` `0x10000 / 0x100000` |

M4 `idf.py flash` writes bootloader at `0x1000`, partition table at `0x8000` and the application at `0x10000`. The generated flash list contains those three images. The selected `nvs` range and the unassigned gap are outside their sector erase ranges. A full flash still replaces the old bootloader, partition table and the start of Arduino's `app0` in the common layout. Verify the exact build and original map before an in-place test. M0–M3 used a larger NVS extent and did not initialize application NVS. The current partition table on a previously flashed board does not establish its original NVS geometry. [M4 partition table](../firmware/partitions.csv), [ESP-IDF v5.5.4 partition tables](https://docs.espressif.com/projects/esp-idf/en/v5.5.4/esp32/api-guides/partition-tables.html), [esptool flash and erase ranges](https://docs.espressif.com/projects/esptool/en/release-v4/esp32/esptool/basic-commands.html#erasing-flash-before-write).

<a id="back-up-the-original-device-before-m0"></a>

## Back up the original device before flashing

Use a spare classic ESP32 for the M4 test if available. With Arduino still running on the original device, send these UART commands at 115200 baud with Newline and save their JSON replies outside the project.

```json
{"cmd":"GET_SCHEDULES","all":true}
{"cmd":"GET_PROFILES"}
{"cmd":"GET_HOLIDAYS"}
{"cmd":"GET_TIME"}
```

These are logical data exports. A complete flash dump also captures the bootloader, partition table, NVS (including PIN state and bonds), OTA data and Arduino binaries. The DS3231 time lives outside flash. Disconnect the external bell load for maintenance, close the Serial Monitor, activate the installed ESP-IDF v5.5.4 environment, and replace `/dev/ttyUSB0` below with the original device's actual port. Complete the read commands before flashing that device.

```sh
PORT=/dev/ttyUSB0
backup_dir=$(mktemp -d "$HOME/smartbell-arduino-backup.XXXXXX")
printf 'Backup folder %s\n' "$backup_dir"
python -m esptool --chip esp32 -p "$PORT" flash_id
python -m esptool --chip esp32 -p "$PORT" -b 460800 read_flash 0x0 ALL "$backup_dir/arduino-full.bin"
python -m esptool --chip esp32 -p "$PORT" read_flash 0x8000 0x1000 "$backup_dir/arduino-partitions.bin"
python "$IDF_PATH/components/partition_table/gen_esp32part.py" "$backup_dir/arduino-partitions.bin"
python "$IDF_PATH/components/partition_table/parttool.py" --port "$PORT" --partition-table-file "$backup_dir/arduino-partitions.bin" get_partition_info --partition-name nvs --info offset size
python "$IDF_PATH/components/partition_table/parttool.py" --port "$PORT" --partition-table-file "$backup_dir/arduino-partitions.bin" read_partition --partition-name nvs --output "$backup_dir/arduino-nvs.bin"
(cd "$backup_dir" && sha256sum arduino-full.bin arduino-partitions.bin arduino-nvs.bin > SHA256SUMS && sha256sum -c SHA256SUMS)
```

`0x8000` is the Arduino core's standard partition-table address. If the table fails to decode, use the address from the original Arduino upload details before extracting `nvs`. Verify that the full dump size equals the size reported by `flash_id`, the NVS dump length matches the decoded NVS entry and the checksum check passes. Backups contain device credentials. Keep the dumps and the JSON replies in a private location. Secure Boot, flash encryption or disabled UART download may require the device's original signed/encrypted recovery workflow. Use a spare board if the original device cannot be backed up and restored through its supported workflow. [esptool read and security behavior](https://docs.espressif.com/projects/esptool/en/release-v4/esp32/esptool/basic-commands.html), [ESP-IDF partition tool](https://docs.espressif.com/projects/esp-idf/en/v5.5.4/esp32/api-guides/partition-tables.html#partition-tool-parttool-py).

## Verify the data on a spare

1. Decode the original and generated tables. For the M4 table run `python "$IDF_PATH/components/partition_table/gen_esp32part.py" build/partition_table/partition-table.bin` from `firmware/`. Verify the original NVS is unencrypted and exactly `0x9000 / 0x5000` for the stock M4 image.
2. For a confirmed match on a standard unencrypted board, flash M4 on a spare classic ESP32. Close the serial terminal, verify the **spare** port, and write the verified NVS copy to the spare using the command below. This replaces the spare's NVS. The original stays available for rollback. After resetting the spare, compare `GET_SCHEDULES` with `all:true` against the Arduino export and verify the default and explicit profile filters. BLE bond reuse on a different device MAC is outside this test.
3. If the source NVS geometry differs, keep the original untouched. To test the entire image's NVS on a spare, build a partition table that preserves the verified original NVS offset and size and has no overlap with the bootloader, partition table or M4 app. Verify that table and test a copy at the verified offset on the spare before considering in-place use. A schedule-only bench alternative is to replay backed-up schedule records as `ADD_SCHEDULE` on a fresh spare. M4 requires the referenced profiles to exist, so a fresh Default-only board can accept only Default profile records as-is.

```sh
SPARE_PORT=/dev/ttyUSB1  # Replace with the verified spare-board port.
(cd "$backup_dir" && sha256sum -c SHA256SUMS) &&
python -m esptool --chip esp32 -p "$SPARE_PORT" write_flash 0x9000 "$backup_dir/arduino-nvs.bin"
```

## Roll back the original device

Use the backup and range comparison before any write to the original device. Use ordinary flash options that preserve the NVS sectors. For rollback on the same standard, unencrypted, non-Secure-Boot device, verify the backup and restore the complete image through the original serial port.

```sh
(cd "$backup_dir" && sha256sum -c SHA256SUMS) &&
python -m esptool --chip esp32 -p "$PORT" -b 460800 write_flash 0x0 "$backup_dir/arduino-full.bin"
```

This rollback rewrites flash from the snapshot, including any state changed since the backup. After booting Arduino again, compare the logical exports and confirm the RTC time and phone bond on the original unit. [esptool write behavior](https://docs.espressif.com/projects/esptool/en/release-v4/esp32/esptool/basic-commands.html#write-binary-data-to-flash-write-flash).
