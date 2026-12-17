#!/usr/bin/env python3
"""Build and run the SmartBell host suites without contacting a device."""

import argparse
import datetime as dt
import json
import os
from pathlib import Path
import re
import resource
import shlex
import shutil
import subprocess
import sys
import tempfile
import time


ROOT = Path(__file__).resolve().parents[1]
TESTS = ROOT / "tests"
FIRMWARE = ROOT / "firmware"
COMPONENTS = FIRMWARE / "components"
FIXTURES = TESTS / "fixtures"
RESULTS = TESTS / "results"
SECURITY_CASES = """fresh interrupted-init resume-factory-setup default-with-clear-flag legacy-default legacy-pin required-with-legacy-pin
legacy-idle-marker orphan-flag wrong-type invalid-value invalid-pending init-commit-failure
change stage-no-space stage-uncertain recovery button pending pending-leading-zero pending-all-zero
pending-default pending-bond-failure pending-active-write-failure pending-flag-write-failure
pending-erase-failure legacy-record-with-obsolete-key""".split()
PROFILE_SCHEDULER_FLAGS = ["-DCONFIG_SMARTBELL_SCHEDULER_ENABLED=1",
                           "-DCONFIG_SMARTBELL_PROFILE_SCHEDULING=1",
                           "-DCONFIG_SMARTBELL_PROFILE_SCHEDULE_LIMIT=32"]


def idf_location(explicit):
    candidates = [explicit] if explicit else [
        os.environ.get("IDF_PATH"), "/media/saroj/soft/espressif/esp-idf-v5.5.4",
        Path.home() / "esp" / "esp-idf",
    ]
    for candidate in candidates:
        if candidate:
            path = Path(candidate).expanduser()
            if (path / "components/json/cJSON/cJSON.c").is_file():
                return path.resolve()
    return None


def isolated_config(directory, source):
    if not source.is_file():
        return None
    symbols = dict(re.findall(r"^(CONFIG_[A-Z0-9_]+)=(.+)$", source.read_text(), re.M))
    if symbols.get("CONFIG_IDF_TARGET") != '"esp32"':
        return None
    # Command tests use mocked RTC and output directly. The scheduler suite enables its task path separately.
    symbols.pop("CONFIG_SMARTBELL_SCHEDULER_ENABLED", None)
    symbols.pop("CONFIG_SMARTBELL_PROFILE_SCHEDULING", None)
    symbols.pop("CONFIG_SMARTBELL_PROFILE_SCHEDULE_LIMIT", None)
    symbols.pop("CONFIG_SMARTBELL_SERIAL_APP_COMMANDS", None)
    header = ["#pragma once"]
    header.extend(f"#define {name} {1 if value == 'y' else value}" for name, value in symbols.items() if value != "n")
    (directory / "sdkconfig.h").write_text("\n".join(header) + "\n")
    return symbols


def invoke(command, timeout=180, leak_check=False):
    started = time.monotonic()
    env = os.environ.copy()
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    env["ASAN_OPTIONS"] = f"detect_leaks={int(leak_check)}:halt_on_error=1"
    env["UBSAN_OPTIONS"] = "halt_on_error=1:print_stacktrace=1"
    try:
        result = subprocess.run(command, cwd=ROOT, env=env, capture_output=True, text=True,
                                errors="replace", timeout=timeout, check=False)
        return result.returncode, result.stdout, result.stderr, time.monotonic() - started
    except subprocess.TimeoutExpired as error:
        stdout = (error.stdout or b"").decode(errors="replace")
        return 124, stdout, f"Timed out after {timeout} seconds", time.monotonic() - started
    except OSError as error:
        return 127, "", str(error), time.monotonic() - started


class Report:
    def __init__(self, only):
        self.only = only
        self.cases = []
        self.runs = []
        self.leak_check = False

    def add(self, suite, name, status, seconds=None, detail=None):
        result = {"suite": suite, "name": name, "status": status}
        if seconds is not None:
            result["seconds"] = round(seconds, 4)
        if detail:
            result["detail"] = detail
        self.cases.append(result)
        print(f"{status:7} {suite}/{name}" + (f" ({detail})" if detail else ""), flush=True)

    def run(self, suite, name, command, *, build=False):
        code, stdout, stderr, elapsed = invoke(command, leak_check=self.leak_check)
        metrics = []
        for line in stdout.splitlines():
            if line.startswith("METRIC "):
                try:
                    metrics.append(json.loads(line[7:]))
                except json.JSONDecodeError:
                    code = code or 1
                    stderr += f"\nInvalid metric record: {line}"
        self.runs.append({"suite": suite, "name": name, "build": build, "exit_code": code,
                          "seconds": round(elapsed, 4), "stdout": stdout, "stderr": stderr, "metrics": metrics})
        if build and code == 0:
            return True
        markers = dict.fromkeys(re.findall(r"^CASE START (\w+)$", stdout, re.M), "FAIL")
        reasons = dict(re.findall(r"^CASE SKIP (\w+) (.+)$", stdout, re.M))
        for case in re.findall(r"^CASE PASS (\w+)$", stdout, re.M):
            if case in markers:
                markers[case] = "PASS"
        for case in reasons.keys() & markers.keys():
            markers[case] = "SKIPPED"
        if markers:
            for case, status in markers.items():
                self.add(suite, case, status, detail=reasons.get(case))
            if code and "FAIL" not in markers.values():
                self.add(suite, f"{name} process", "FAIL", elapsed)
        else:
            self.add(suite, name, "PASS" if code == 0 else "FAIL", elapsed)
        if code and stderr:
            print(stderr.rstrip(), file=sys.stderr, flush=True)
        return code == 0


def suites(idf):
    app = [COMPONENTS / name for name in (
        "bell_commands/bell_commands.c", "bell_date/bell_date.c", "bell_holidays/bell_holidays.c",
        "bell_holidays/holiday_json.c", "bell_json/bell_json.c", "bell_profiles/bell_profiles.c",
        "bell_schedule/bell_schedule.c", "bell_schedule/schedule_json.c", "bell_security/bell_security.c",
        "bell_storage/bell_storage.c",
        "bell_commands/profile_scheduler_commands.c", "bell_profile_scheduler/bell_profile_scheduler.c",
    )] + [FIXTURES / "bell_nvs_host_mock.c", idf / "json/cJSON/cJSON.c"]
    transfer = COMPONENTS / "bell_ble/bell_ble_transfer.c"
    security = COMPONENTS / "bell_security/bell_security.c"
    bluedroid = COMPONENTS / "bell_security/bell_security_bluedroid.c"
    storage = [COMPONENTS / "bell_storage/bell_storage.c", FIXTURES / "bell_nvs_host_mock.c"]
    return {
        "rtc": ([*(COMPONENTS / path for path in ("rtc_driver/rtc_driver.c", "i2c_bus/i2c_bus.c")),
                 TESTS / "unit/rtc_i2c_test.c"], [], [("rtc and I2C", [])]),
        "output": ([COMPONENTS / "bell_output/bell_output.c", TESTS / "unit/bell_output_test.c"], ["-Wno-unused-parameter"],
                   [("output", []), ("expiry fault injection", ["expiry-fault"])]),
        "commands": ([*app, transfer, TESTS / "integration/bell_commands_host_test.c"], [],
                     [("command and NVS regressions", []), ("command and NVS stress", ["stress"]),
                      ("profile key read fault", ["profile-read-fault"]), ("schedule key read fault", ["schedule-read-fault"])]),
        "uart": ([*app, TESTS / "integration/uart_transport_test.c"], [], [("UART streaming", [])]),
        "scheduler": ([*app, TESTS / "simulation/bell_scheduler_host_test.c"],
                      ["-DCONFIG_SMARTBELL_SCHEDULER_ENABLED=1"],
                      [("scheduler regressions", []), ("uncertain holiday commit", ["uncertain-holiday"]),
                       ("32-day calendar", ["calendar"]), ("profile scheduling off", ["profile-disabled"])]),
        "profile_scheduler": ([*app, TESTS / "simulation/bell_scheduler_host_test.c"], PROFILE_SCHEDULER_FLAGS,
                              [(name, [name]) for name in ("periods", "clock", "ring", "capacity",
                                                            "storage", "indexed-corruption", "corruption",
                                                            "exhausted", "legacy", "eligibility")]),
        "profile_scheduler_small": ([*app, TESTS / "simulation/bell_scheduler_host_test.c"],
                                    [*PROFILE_SCHEDULER_FLAGS[:-1], "-DCONFIG_SMARTBELL_PROFILE_SCHEDULE_LIMIT=1"],
                                    [("lowered profile schedule limit", ["reduced-limit"])]),
        "ble_transfer": ([transfer, TESTS / "regression/bell_ble_transfer_host_test.c"], [], [("multipart framing", [])]),
        "ble_session": ([transfer, security, bluedroid, *storage, TESTS / "regression/bell_ble_session_host_test.c"],
                        ["-ffunction-sections", "-fdata-sections", "-Wl,--gc-sections"],
                        [("mocked GATT sessions", []), ("factory pairing and idle advertising", ["factory-advertising"]),
                         ("pairing retries and bonded reconnect", ["pairing-retry"]),
                         ("worker allocation failure", ["worker-allocation-fault"])]),
        "identity": ([security, *storage, TESTS / "unit/bell_identity_host_test.c"], [],
                     [("factory identity and manufacturing sample", [])]),
        "security": ([security, *storage, TESTS / "unit/bell_security_host_test.c"], [],
                     [(kind, [kind]) for kind in SECURITY_CASES]),
        "security_runtime": ([security, bluedroid, *storage,
                              TESTS / "unit/security_runtime_test.c"],
                             ["-DSMARTBELL_TEST_LOG_CAPTURE=1", "-ffunction-sections", "-fdata-sections", "-Wl,--gc-sections"],
                             [("hardware-input mock", []), ("redaction", ["logs"])]),
    }


def run_native(report, root, sdk, compiler, sanitizer_mode, config_source):
    group_names = suites(Path("."))
    symbols = isolated_config(root, config_source)
    missing = []
    if not sdk:
        missing.append("ESP-IDF SDK source unavailable (use --idf-path)")
    if not compiler or not shutil.which(compiler[0]):
        missing.append("host C compiler unavailable")
    if symbols is None:
        missing.append(f"classic ESP32 configuration unavailable at {config_source}")
    if missing:
        for name in (*group_names, "configuration", "static"):
            if not report.only or report.only == name:
                report.add(name, "native checks", "SKIPPED", detail="; ".join(missing))
        return {"sanitizers": False}

    idf = sdk / "components"
    sanitizer_flags = ["-g", "-fno-omit-frame-pointer", "-fno-pie", "-no-pie", "-fsanitize=address,undefined"]
    probe = root / "probe.c"
    probe.write_text("int main(void) { return 0; }\n")
    probe_binary = root / "probe"
    use_sanitizers = sanitizer_mode != "off" and (
        invoke([*compiler, *sanitizer_flags, str(probe), "-o", str(probe_binary)])[0] == 0 and
        invoke([str(probe_binary)])[0] == 0)
    if not use_sanitizers and sanitizer_mode != "off":
        report.add("environment", "ASan and UBSan", "FAIL" if sanitizer_mode == "required" else "SKIPPED",
                   detail="compiler or sanitizer runtime unavailable")
    if use_sanitizers:
        code, _, message, _ = invoke([str(probe_binary)], leak_check=True)
        report.leak_check = code == 0
        if code:
            reason = "LeakSanitizer runtime failed under ptrace" if "ptrace" in message else "LeakSanitizer runtime unavailable"
            report.add("environment", "LeakSanitizer", "SKIPPED", detail=reason)

    includes = [root, FIXTURES, FIXTURES / "host_stubs", FIXTURES / "scheduler_stubs", FIXTURES / "ble_stubs"]
    includes.extend(idf / path for path in (
        "esp_common/include", "esp_system/include", "hal/include", "soc/esp32/include", "soc/esp32/register", "json/cJSON",
        "nvs_flash/include", "esp_partition/include", "esp_app_format/include", "esp_hw_support/include",
        "bt/include/esp32/include", "bt/host/bluedroid/api/include/api",
    ))
    includes.extend(component / "include" for component in sorted(COMPONENTS.iterdir()))
    includes.extend(COMPONENTS / path for path in ("bell_ble/private", "bell_security/private", "bell_scheduler",
                                                   "bell_ble", "bell_identity", "bell_security", "uart_transport"))
    common = [*compiler, "-std=c17", "-O1", "-Wall", "-Wextra", "-Werror", "-pthread"]
    for directory in includes:
        common.extend(["-I", str(directory)])

    for suite, (sources, flags, invocations) in suites(idf).items():
        if report.only and report.only != suite:
            continue
        if suite in ("ble_session", "security_runtime") and symbols.get("CONFIG_BT_BLUEDROID_ENABLED") != "y":
            report.add(suite, "mocked Bluetooth checks", "SKIPPED", detail="Bluedroid disabled in firmware configuration")
            continue
        binary = root / suite
        build_args = [*common, *(sanitizer_flags if use_sanitizers else []), *flags, *map(str, sources),
                      str(FIXTURES / "esp_error_names.c"), "-lm", "-o", str(binary)]
        if report.run(suite, "host compilation", build_args, build=True):
            for name, arguments in invocations:
                report.run(suite, name, [str(binary), *arguments])
        else:
            for name, _ in invocations:
                report.add(suite, name, "SKIPPED", detail="host compilation failed")

    if report.only in (None, "configuration"):
        config_tests = TESTS / "regression/check_configuration.py"
        report.run("configuration", "configuration validation",
                   [sys.executable, str(config_tests), str(root / "sdkconfig.h"), *common])

    if report.only in (None, "static"):
        analyzer = [*common, "-O0", "-fanalyzer", "-c"]
        target = str(root / "analyzed.o")
        if invoke([*analyzer, str(probe), "-o", target])[0] != 0:
            report.add("static", "compiler analyzer", "SKIPPED", detail="-fanalyzer unavailable")
        else:
            files = ["bell_output/bell_output.c", "bell_config/bell_gpio_config.c", "i2c_bus/i2c_bus.c", "rtc_driver/rtc_driver.c",
                     "bell_commands/bell_commands.c", "bell_json/bell_json.c", "bell_ble/bell_ble_transfer.c",
                     "bell_storage/bell_storage.c", "bell_schedule/bell_schedule.c", "bell_profiles/bell_profiles.c",
                     "bell_holidays/bell_holidays.c", "bell_security/bell_security.c", "uart_transport/uart_transport.c",
                     "bell_date/bell_date.c", "bell_schedule/schedule_json.c", "bell_holidays/holiday_json.c",
                     "bell_scheduler/bell_scheduler.c", "bell_security/bell_security_runtime.c",
                     "bell_identity/bell_identity.c", "../main/main.c",
                     "bell_commands/profile_scheduler_commands.c", "bell_profile_scheduler/bell_profile_scheduler.c"]
            if symbols.get("CONFIG_BT_BLUEDROID_ENABLED") == "y":
                files.extend(["bell_ble/bell_ble.c", "bell_security/bell_security_bluedroid.c"])
            for path in files:
                extra = ["-Wno-unused-parameter"] if path == "bell_output/bell_output.c" else []
                if path in ("bell_scheduler/bell_scheduler.c", "../main/main.c", "bell_commands/bell_commands.c",
                            "bell_commands/profile_scheduler_commands.c", "bell_profile_scheduler/bell_profile_scheduler.c"):
                    extra.extend(PROFILE_SCHEDULER_FLAGS)
                report.run("static", path, [*analyzer, *extra, str(COMPONENTS / path), "-o", target])

    return {"idf_path": str(sdk), "sdkconfig": str(config_source),
            "compiler": invoke([*compiler, "--version"])[1].splitlines()[:1],
            "sanitizers": use_sanitizers, "leak_sanitizer": report.leak_check}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--idf-path", help="ESP-IDF SDK checkout for host headers and cJSON")
    parser.add_argument("--sdkconfig", type=Path, default=FIRMWARE / "sdkconfig",
                        help="read a saved ESP32 build configuration for native host tests")
    parser.add_argument("--sanitizers", choices=("auto", "off", "required"), default="auto")
    parser.add_argument("--suite", choices=(*suites(Path(".")), "configuration", "static", "tools", "protocol"))
    parser.add_argument("--output", type=Path, help="JSON results path")
    args = parser.parse_args()
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
    report = Report(args.suite)
    sdk = idf_location(args.idf_path)
    started = dt.datetime.now(dt.timezone.utc)
    project_config = (FIRMWARE / "CMakeLists.txt").read_text()
    version = re.search(r'^set\(PROJECT_VER\s+"([^"]+)"\)', project_config, re.M)
    with tempfile.TemporaryDirectory(prefix="smartbell-host-") as work:
        env = {"python": sys.version.split()[0], "firmware": version[1] if version else None,
               "test_transport": "host simulation"}
        if args.suite not in ("tools", "protocol"):
            env.update(run_native(report, Path(work), sdk, shlex.split(os.environ.get("CC", "cc")),
                                  args.sanitizers, args.sdkconfig.resolve()))
        if args.suite in (None, "tools"):
            report.run("tools", "offline and pseudo-terminal tools", [sys.executable, str(TESTS / "integration/test_tools.py")])
            report.run("tools", "isolated profile scheduler terminal",
                       [sys.executable, str(TESTS / "integration/test_m24_profile_scheduler_tool.py")])
        if args.suite in (None, "protocol"):
            report.run("protocol", "command inventory", [sys.executable, str(TESTS / "regression/check_protocol.py")])
    totals = {status: sum(item["status"] == status.upper() for item in report.cases)
              for status in ("pass", "fail", "skipped")}
    output = args.output or RESULTS / f"host-{started:%Y%m%dT%H%M%S.%fZ}.json"
    output.parent.mkdir(parents=True, exist_ok=True)
    record = {"timestamp_utc": started.isoformat(), "environment": env, "totals": totals,
              "cases": report.cases, "runs": report.runs,
              "seconds": (dt.datetime.now(dt.timezone.utc) - started).total_seconds()}
    output.write_text(json.dumps(record, indent=2) + "\n")
    print(f"\n{totals['pass']} passed, {totals['fail']} failed, {totals['skipped']} skipped")
    print(f"Results {output}")
    return int(bool(totals["fail"]) or not totals["pass"])


if __name__ == "__main__":
    raise SystemExit(main())
