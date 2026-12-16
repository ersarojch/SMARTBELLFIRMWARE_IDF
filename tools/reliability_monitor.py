#!/usr/bin/env python3
"""Collect passive SmartBell diagnostics or summarize a saved serial log."""

import argparse
from collections import Counter
import re
from pathlib import Path
import sys
import time

from serial_io import MAX_LINE, LineReader, open_port, report_path, save_report, timestamp


DEFAULT_RESULTS = Path(__file__).resolve().parents[1] / "tests/results"
EVENTS = {
    "watchdog": r"watchdog (?:got triggered|timeout|reset)|\b(?:TG[01]|RTC|INT|TASK)_?WDT\w*",
    "panic": r"guru meditation|panic'ed|panic handler|assert failed|abort\(\) was called",
    "stack_overflow": r"stack (?:canary|overflow)|A stack overflow",
    "ble_error": r"\b(?:BLE(?:_RX|_TX)?|SECURITY): .*?(?:fail|timed out|timeout|congested|unavailable|rejected|refused)",
    "i2c_error": r"\b(?:(?:I2C|i2c\.master): .*?(?:fail|timed out|timeout|NACK|error)|RTC: I2C transaction failed)",
    "rtc_error": r"\b(?:RTC|SCHEDULER): .*?(?:RTC unavailable|Invalid RTC time|DS3231 not detected|Clock validity not confirmed|I2C transaction failed|Initialization failed)",
    "nvs_error": r"\b(?:STORAGE|SCHEDULE|PROFILES|HOLIDAYS|SECURITY|nvs): .*?(?:NVS .*?(?:fail|unreadable|uncertain)|(?:write|commit|read|load|save) failed)",
    "scheduler_error": r"\bSCHEDULER: .*?(?:failed|unavailable|No occurrence slot)",
    "bell_start": r"\bBELL_OUTPUT: Bell started\b",
    "bell_stop": r"\bBELL_OUTPUT: Bell stopped\b",
}
PATTERNS = {name: re.compile(pattern, re.I) for name, pattern in EVENTS.items()}
BOOT = re.compile(r"\brst:\s*0x[0-9a-f]+", re.I)
FREE_HEAP = re.compile(r"\b(?:Free heap after BLE setup:|Available heap:|Transfer completed; heap)\s*(\d+)", re.I)
MIN_HEAP = re.compile(r"\b(?:minimum free heap\s*[:=]?|heap \d+ bytes, minimum)\s*(\d+)", re.I)
LARGEST = re.compile(r"\blargest (?:available |free )?(?:memory )?block\s*[:=]?\s*(\d+)", re.I)
STACK = re.compile(r"\b(?P<tag>BLE_TX|BLE|SCHEDULER|SECURITY): .*?(?:Task minimum free stack:|Worker minimum free stack so far:|worker stack minimum)\s*(?P<bytes>\d+)", re.I)
EXPECTED_RESTART = re.compile(r"Restarting to apply staged PIN and revoke bonds|Restarting to apply pairing PIN", re.I)


def parse_duration(text):
    match = re.fullmatch(r"(\d+)([smhd]?)", text.lower())
    if not match or int(match[1]) < 1:
        raise argparse.ArgumentTypeError("duration must be a positive number with optional s, m, h or d")
    return int(match[1]) * {"": 1, "s": 1, "m": 60, "h": 3600, "d": 86400}[match[2]]


class Observations:
    def __init__(self):
        self.counts = Counter()
        self.memory = {}
        self.stack = {}
        self.unpaired_starts = 0
        self.expected_restart = False
        self.active_context = False

    def measure(self, key, value):
        entry = self.memory.setdefault(key, {"samples": 0, "first": value, "min": value, "max": value})
        entry.update(samples=entry["samples"] + 1, min=min(entry["min"], value), max=max(entry["max"], value), last=value)

    def observe(self, line):
        self.counts["lines"] += 1
        if EXPECTED_RESTART.search(line):
            self.expected_restart = True
        if BOOT.search(line):
            self.counts["boot_markers"] += 1
            if self.expected_restart:
                self.counts["announced_reboot"] += 1
            elif self.active_context or self.counts["boot_markers"] > 1:
                self.counts["unexpected_reboot"] += 1
            else:
                self.counts["initial_boot_marker"] += 1
            self.expected_restart = False
        elif re.search(r"\b(?:BLE|RTC|SCHEDULER|BELL_OUTPUT|UART_JSON|SECURITY|SMARTBELL):", line) or line.strip() in (
            "GET_TIME", "TEST_BELL", "SYNC_RTC", "GET_SECURITY_STATUS", "GET_SCHEDULES"
        ):
            self.active_context = True
        for key, regex in PATTERNS.items():
            if regex.search(line):
                self.counts[key] += 1
                if key == "bell_start":
                    self.unpaired_starts += 1
                elif key == "bell_stop" and self.unpaired_starts:
                    self.unpaired_starts -= 1
        for key, regex in (("free_heap_bytes", FREE_HEAP), ("minimum_free_heap_bytes", MIN_HEAP),
                           ("largest_available_block_bytes", LARGEST)):
            match = regex.search(line)
            if match:
                self.measure(key, int(match[1]))
        match = STACK.search(line)
        if match:
            tag = match["tag"].upper().replace("BLE_TX", "BLE")
            value = int(match["bytes"])
            self.stack[tag] = min(self.stack.get(tag, value), value)


def write_line(obs, output, line):
    text = line.decode("utf-8", errors="replace").rstrip("\r\n")
    obs.observe(text)
    output.write(f"{timestamp()} {text}\n")


def collect_live(fd, obs, output, deadline):
    reader = LineReader(fd)
    while time.monotonic() < deadline:
        try:
            line = reader.read(min(deadline, time.monotonic() + 1))
            if line is not None:
                write_line(obs, output, line)
        except ValueError:
            obs.counts["oversized_lines"] += 1


def collect_file(path, obs, output):
    with path.open("rb") as source:
        while (line := source.readline(MAX_LINE + 1)):
            if len(line) > MAX_LINE:
                obs.counts["oversized_lines"] += 1
                while line and not line.endswith(b"\n"):
                    line = source.readline(MAX_LINE + 1)
                continue
            write_line(obs, output, line)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sources = parser.add_mutually_exclusive_group(required=True)
    sources.add_argument("--input", type=Path, help="analyze a captured log without opening a serial port")
    sources.add_argument("--stdin", action="store_true", help="observe an existing log stream without opening a serial port")
    sources.add_argument("--port", help="explicit Linux serial device for passive observation")
    parser.add_argument("--reset-lines-disconnected", action="store_true", help="confirm DTR/RTS isolation from reset and boot")
    parser.add_argument("--duration", type=parse_duration, default=600, metavar="PERIOD", help="live period, e.g. 10m, 8h or 72h")
    parser.add_argument("--output-dir", type=Path, default=DEFAULT_RESULTS)
    args = parser.parse_args()
    log = report_path(args.output_dir, "reliability", ".log")
    report = {"mode": "offline" if args.input else "live", "source": str(args.input or args.port or "stdin"),
              "started_utc": timestamp(), "log_path": str(log), "requested_seconds": None if args.input else args.duration}
    obs = Observations()
    started = time.monotonic()
    finished = False
    try:
        with log.open("x", encoding="utf-8", buffering=1) as output:
            if args.input:
                collect_file(args.input, obs, output)
            elif args.stdin:
                started = time.monotonic()
                collect_live(sys.stdin.fileno(), obs, output, started + args.duration)
            else:
                with open_port(args.port, args.reset_lines_disconnected) as (fd, _):
                    started = time.monotonic()
                    collect_live(fd, obs, output, started + args.duration)
            finished = True
    except (OSError, EOFError, ValueError, KeyboardInterrupt) as error:
        report["ended_early"] = str(error) or "interrupted"
    elapsed = time.monotonic() - started
    report.update(completed_utc=timestamp(), processing_seconds=round(elapsed, 3),
                  live_observed_seconds=None if args.input else round(elapsed, 3),
                  completed_requested_window=bool(finished and not args.input and elapsed >= args.duration),
                  events=dict(obs.counts), heap=obs.memory, task_stack_minimum_free_bytes=obs.stack,
                  starts_without_observed_stop=obs.unpaired_starts)
    path = report_path(args.output_dir, "reliability")
    save_report(path, report)
    print(f"Observed {obs.counts['lines']} lines. Report {path}")
    return int(not finished or any(obs.counts[key] for key in ("panic", "watchdog", "stack_overflow", "unexpected_reboot")))


if __name__ == "__main__":
    raise SystemExit(main())
