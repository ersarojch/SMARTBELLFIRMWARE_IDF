"""Check compiled Development and Production ESP32 artifacts without a device."""

import argparse
import json
from pathlib import Path
import re
import subprocess


def require(condition, message):
    if not condition:
        raise SystemExit(message)


def check(build, production):
    mode = "PRODUCTION" if production else "DEVELOPMENT"
    project = json.loads((build / "project_description.json").read_text())
    settings = json.loads((build / "config/sdkconfig.json").read_text())
    require(project["target"] == "esp32", f"{mode} must target the classic ESP32")
    require(settings[f"SMARTBELL_MODE_{mode}"], f"{build} is not a {mode} image")
    require(settings["SMARTBELL_SCHEDULER_ENABLED"], f"{mode} lost the automatic scheduler")
    require(settings["BT_STACK_NO_LOG"] and not settings["BT_HCI_LOG_DEBUG_EN"],
            f"{mode} exposes SDK Bluetooth traces")
    require(not any(settings.get(name) for name in
                    ("SECURE_BOOT", "SECURE_FLASH_ENC_ENABLED", "NVS_ENCRYPTION", "ESP_COREDUMP_ENABLE_TO_UART")),
            f"{mode} changed flash protection or enabled UART core dumps")

    files = json.loads((build / "compile_commands.json").read_text())
    filenames = {Path(entry["file"]).name for entry in files}
    require(("uart_transport.c" in filenames) != production, f"{mode} has the wrong UART compile inputs")
    require("bell_output_test.c" not in filenames, f"{mode} unexpectedly builds the legacy console")

    cache = (build / "CMakeCache.txt").read_text()
    nm = re.search(r"^CMAKE_NM:FILEPATH=(.+)$", cache, re.MULTILINE)
    require(nm is not None, f"{build} has no Xtensa symbol tool in its CMake cache")
    table = subprocess.run([nm[1], "--defined-only", str(build / project["app_elf"])],
                           check=True, capture_output=True, text=True, timeout=30).stdout
    symbols = {line.split()[-1] for line in table.splitlines() if line.strip()}
    required = {"bell_commands_process", "bell_ble_init", "bell_scheduler_start", "bell_output_start",
                "rtc_driver_get_time", "bell_security_configure_bluedroid", "bell_identity_init"}
    require(required <= symbols, f"{mode} misses application symbols {sorted(required - symbols)}")
    require(("uart_transport_run" in symbols) != production, f"{mode} has the wrong UART entry point")
    require("bell_output_test_run" not in symbols, f"{mode} linked the legacy console")

    if production:
        disabled = ("SMARTBELL_UART_JSON", "SMARTBELL_BELL_OUTPUT_TEST", "SMARTBELL_TASK_STACK_DIAGNOSTICS",
                    "SMARTBELL_SERIAL_APP_COMMANDS", "SMARTBELL_SCHEDULER_BENCH")
        require(not any(settings.get(name) for name in disabled), "Production enabled a Development setting")
        require(all(settings[name] == 2 for name in ("LOG_DEFAULT_LEVEL", "LOG_MAXIMUM_LEVEL", "BOOTLOADER_LOG_LEVEL")),
                "Production preset must compile application, SDK and bootloader logging at Warning")
        image = (build / project["app_bin"]).read_bytes()
        for text in (b"Free heap after BLE setup", b"Worker minimum free stack", b"UART%d ready",
                     b"Advertising configuration complete", b"static passkey %6d"):
            require(text not in image, f"Production has a forbidden diagnostic string {text!r}")
    require(bool((build / "app-flash_args").read_text().splitlines()), f"{mode} lacks application flash arguments")
    print(f"PASS {mode} build configuration, compiled files and linked symbols")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("development", type=Path)
    parser.add_argument("production", type=Path)
    args = parser.parse_args()
    check(args.development, production=False)
    check(args.production, production=True)
    partition_file = Path("partition_table/partition-table.bin")
    require((args.development / partition_file).read_bytes() == (args.production / partition_file).read_bytes(),
            "Development and Production partition tables differ")
    print("PASS both application partition tables are byte-identical")


if __name__ == "__main__":
    main()
