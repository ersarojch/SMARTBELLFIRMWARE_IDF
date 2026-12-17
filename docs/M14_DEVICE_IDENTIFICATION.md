# M14 device identification

SmartBell derives its public device ID and BLE name once per boot from the six-byte factory base MAC. All ESP32 units with the same hardware and build settings can run the same application image. The identity component publishes both strings after successful initialization and keeps them in RAM. [Identity component](../firmware/components/bell_identity/bell_identity.c), [ESP-IDF factory MAC API](https://docs.espressif.com/projects/esp-idf/en/v5.5.4/esp32/api-reference/system/misc_system_api.html#_CPPv426esp_efuse_mac_get_defaultP7uint8_t).

## Formats and stability

| Item | Format | Example |
| --- | --- | --- |
| Factory base MAC from `esp_efuse_mac_get_default()` | Six bytes read from the factory eFuse field | `A4:CF:12:AB:12:34` |
| Device ID | Product ID prefix, hyphen, all six bytes in uppercase hex without colons | `SB-A4CF12AB1234` |
| Automatic advertising name | BLE prefix, hyphen, final three MAC bytes in uppercase hex | `SmartBell-AB1234` |
| Legacy advertising name | Complete configured name | `SmartBell-01` |

Each byte uses two digits, so `00:00:0A` produces the suffix `00000A`. The ID and automatic name survive reconnect, reboot, power loss, PIN recovery and normal firmware updates with the same product prefixes. Changing a build prefix changes the corresponding label. The underlying factory MAC remains the same. Legacy mode still derives the full device ID.

Startup uses the factory value directly. It leaves the Bluetooth controller's existing public address and the bond database under their original owners. Identity generation requires neither NVS nor a working RTC. A MAC read error, zero or multicast address, invalid label, or insufficient output capacity leaves the identity unavailable and prevents advertising. Failure is reported without substituting a shared name or restarting the unit. Local RTC, output, scheduler and UART continue under their usual prerequisites. [Identity API](../firmware/components/bell_identity/include/bell_identity.h), [startup order](../firmware/main/main.c).

## Device Identification menu

Open **SmartBell Configuration → Device Identification** in `idf.py menuconfig`.

| Setting | CONFIG symbol | Default | Validation |
| --- | --- | --- | --- |
| Enable automatic BLE device naming | `CONFIG_SMARTBELL_BLE_AUTO_NAMING` | On | Clear to use the configured legacy name. |
| BLE advertising name prefix | `CONFIG_SMARTBELL_BLE_NAME_PREFIX` | `SmartBell` | 1–22 UTF-8 bytes. Visible in automatic mode. Reuses the M13 prefix setting. |
| Device ID prefix | `CONFIG_SMARTBELL_DEVICE_ID_PREFIX` | `SB` | 1–12 uppercase ASCII letters or digits. Used in both modes. |
| Legacy BLE advertising name | `CONFIG_SMARTBELL_BLE_LEGACY_NAME` | `SmartBell-01` | 1–29 UTF-8 bytes. Visible in legacy mode. |

The label limits count bytes and exclude the terminating zero. BLE labels reject malformed UTF-8, ASCII and C1 control characters, and all-space labels. The firmware reserves room for the separator and six hex digits before writing an automatic name. The legacy scan response accepts at most 29 name bytes. [Kconfig](../firmware/components/bell_config/Kconfig.projbuild), [validation](../firmware/components/bell_identity/bell_identity.c).

## Advertising payload

The ESP32 still uses legacy connectable undirected advertising on all three channels. The existing configured advertising intervals are unchanged. The primary packet and scan response each have a separate 31-byte data limit. Every advertising field has a one-byte length and a one-byte type before its value.

| Packet and field | Type | Payload bytes | Total field bytes |
| --- | ---: | ---: | ---: |
| Primary · General discoverable and no BR/EDR flags | `0x01` | 1 | 3 |
| Primary · Complete 128-bit SmartBell service UUID | `0x07` | 16 | 18 |
| Scan response · Complete local name | `0x09` | Name length | Name length + 2 |
| Scan response · Preferred connection interval range (40–80 ms) | `0x12` | 4 | 6, when space permits |

The primary data is always **21 bytes**. The scan response is **24 bytes** for the default automatic name and **20 bytes** for `SmartBell-01`. Names of at most 23 bytes leave space for the original preferred interval range. Longer names use only the complete-name field, up to **31 bytes** at the 29-byte name limit. The previous TX-power field is omitted. Bluedroid v5.5.4 accepts a raw scan response of exactly 31 bytes. [Packet builder](../firmware/components/bell_ble/private/bell_ble_advertising.h), [Bluedroid v5.5.4 raw GAP implementation](https://github.com/espressif/esp-idf/blob/v5.5.4/components/bt/host/bluedroid/api/esp_gap_ble_api.c).

The generated name is passed to both the GAP device-name API and the raw scan response. Firmware checks the submission results and waits for successful advertising-data, scan-response and GATT-service completion before starting advertising. Failed configuration blocks start. A disconnect reuses the same configured payload after the existing advertising restart delay. [BLE callbacks and radio worker](../firmware/components/bell_ble/bell_ble.c).

| GATT attribute | UUID |
| --- | --- |
| Service | `28a5d000-7caa-4c1f-9227-7a4e09bd0001` |
| Status | `28a5d000-7caa-4c1f-9227-7a4e09bd0002` |
| RX | `28a5d000-7caa-4c1f-9227-7a4e09bd0003` |
| TX | `28a5d000-7caa-4c1f-9227-7a4e09bd0004` |

## Existing Android app and bonds

The current GitHub versions of the four reviewed Flutter files match the earlier compatibility snapshot. The app scans in low-latency mode, accepts the exact legacy name or the advertised service UUID, and keys scan results and recent devices by the Bluetooth device ID returned by Android. It displays the discovered name and saves a refreshed name after a successful connection. Dynamic naming takes the existing UUID discovery path. [Profile filter](https://github.com/ersarojch/SMARTBELLAPP/blob/fd20eb14e05c73f465ef1f7d0fe61791d9bf8914/lib/ble/ble_profile.dart), [scan and connection controller](https://github.com/ersarojch/SMARTBELLAPP/blob/fd20eb14e05c73f465ef1f7d0fe61791d9bf8914/lib/ble/ble_controller.dart), [recent-device store](https://github.com/ersarojch/SMARTBELLAPP/blob/fd20eb14e05c73f465ef1f7d0fe61791d9bf8914/lib/ble/recent_device_store.dart).

The app still has help and fallback text that says `SmartBell-01`. Android or the recent list may initially display a cached name. Refresh the scan and reconnect before judging the label. The existing address, UUIDs and PIN workflow remain available for a normal bonded reconnect. The actual Android scan and display behavior still needs the installed-app test. [Connection screen](https://github.com/ersarojch/SMARTBELLAPP/blob/fd20eb14e05c73f465ef1f7d0fe61791d9bf8914/lib/ui/ble_connection_screen.dart), [hardware test](M14_DEVICE_IDENTIFICATION_TEST.md#installed-app-hardware-acceptance).

## Manufacturing and privacy

Select one hardware configuration and stable product prefixes for the model, then build and distribute the same verified Production image to units with that configuration. Each board derives its own labels at boot. Use the full ID for inventory and the short BLE name for nearby discovery. Two factory MACs with the same final three bytes produce the same short name under one prefix. A full ID comparison uses all six bytes and depends on the factory MAC supply being unique.

The labels are public. Nearby scanners can observe the stable name and the existing Bluetooth address. The primary and scan-response data carry only the fields listed above. PINs, bond data, the full logical device ID and schedules have no advertising fields. Pairing, encrypted GATT access and mandatory PIN change continue to use the existing security component. Development prints the derived ID and name at startup. Production omits those values from application logs. [Existing PIN lifecycle](M10_PIN_MANAGEMENT_TEST.md), [security configuration](M13_CONFIGURATION_REFERENCE.md).

See the [build matrix, 10,000-device simulation and hardware checklist](M14_DEVICE_IDENTIFICATION_TEST.md).
