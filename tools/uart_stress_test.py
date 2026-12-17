#!/usr/bin/env python3
"""Exercise read-only SmartBell UART JSON requests on an explicitly selected port."""

import argparse
from collections import Counter
from datetime import datetime
import json
import math
from pathlib import Path
import statistics
import time

from serial_io import BAUD, LineReader, available_ports, open_port, report_path, save_report, send_line, timestamp


COMMANDS = ("GET_TIME", "GET_SCHEDULES", "GET_PROFILES", "GET_HOLIDAYS")
LIST_FIELDS = {"GET_SCHEDULES": ("schedules", 20), "GET_PROFILES": ("profiles", 8), "GET_HOLIDAYS": ("holidays", 20)}
DEFAULT_RESULTS = Path(__file__).resolve().parents[1] / "tests/results"


def reply_status(command, reply):
    if not isinstance(reply, dict) or reply.get("cmd") != command:
        raise ValueError("reply command mismatch")
    status = reply.get("status")
    if status not in ("success", "error"):
        raise ValueError("invalid response status")
    if command == "GET_TIME":
        if status == "success":
            stamp = reply.get("datetime")
            if reply.get("rtc_ready") is not True or not isinstance(stamp, str):
                raise ValueError("invalid RTC reply")
            parsed = datetime.fromisoformat(stamp)
            if parsed.tzinfo is not None or parsed.isoformat(timespec="seconds") != stamp:
                raise ValueError("RTC time is not in the firmware's local format")
        elif reply.get("rtc_ready") is not False or "datetime" not in reply or reply["datetime"] is not None:
            raise ValueError("invalid RTC error reply")
    elif status == "error":
        if not isinstance(reply.get("message"), str):
            raise ValueError("missing error message")
    else:
        key, limit = LIST_FIELDS[command]
        records = reply.get(key)
        count = reply.get("count")
        if type(count) is not int or not isinstance(records, list) or len(records) != count or count > limit:
            raise ValueError("list count differs from records")
        if any(not isinstance(item, dict) or type(item.get("id")) is not int or item["id"] <= 0 for item in records):
            raise ValueError("invalid list record ID")
        if len({item["id"] for item in records}) != count:
            raise ValueError("duplicate list record ID")
        if command in ("GET_PROFILES", "GET_SCHEDULES"):
            active = reply.get("active_profile_id")
            if type(active) is not int or active <= 0:
                raise ValueError("invalid active profile ID")
            if command == "GET_PROFILES" and not any(item["id"] == active and item.get("enabled") is True for item in records):
                raise ValueError("missing enabled active profile")
            if command == "GET_SCHEDULES" and (reply.get("profile_id") != active or
                    any(item.get("profile_id") != active for item in records)):
                raise ValueError("schedule list does not match the active profile")
    return status


def exercise(fd, args, results):
    reader = LineReader(fd)
    for i in range(args.iterations):
        command = args.commands[i % len(args.commands)]
        result = {"iteration": i + 1, "command": command, "at_utc": timestamp(), "malformed": 0, "other_lines": 0}
        results.append(result)
        started = time.monotonic()
        deadline = started + args.timeout
        try:
            send_line(fd, json.dumps({"cmd": command}, separators=(",", ":")).encode() + b"\n", deadline)
            while True:
                try:
                    line = reader.read(deadline)
                    if line is None:
                        raise TimeoutError("reply timed out")
                    body = line.lstrip()
                    if body.startswith((b"[CONFIG]", b"[IDENTITY]", b"[SECURITY]", b"[SMARTBELL]")) or not body.startswith((b"{", b"[")):
                        result["other_lines"] += 1
                        continue
                    result["status"] = reply_status(command, json.loads(line.decode("utf-8")))
                    break
                except (ValueError, RecursionError) as error:
                    result["malformed"] += 1
                    result["last_malformed"] = str(error)
        except TimeoutError as error:
            result.update(status="timeout", detail=str(error))
        except (OSError, EOFError) as error:
            result.update(status="disconnected", detail=str(error))
        except KeyboardInterrupt:
            result["status"] = "interrupted"
        result["latency_ms"] = round((time.monotonic() - started) * 1000, 3)
        if result["status"] in ("timeout", "disconnected", "interrupted"):
            break  # The protocol has no request ID to separate a late answer from a retry.
        if i + 1 < args.iterations:
            time.sleep(args.interval)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--list", action="store_true", help="list ports without opening them")
    parser.add_argument("--port", help="explicit Linux serial device")
    parser.add_argument("--reset-lines-disconnected", action="store_true", help="confirm DTR/RTS are isolated from reset and boot")
    parser.add_argument("--iterations", type=int, default=20)
    parser.add_argument("--interval", type=float, default=0.25, help="seconds between requests, at least 0.1")
    parser.add_argument("--timeout", type=float, default=3.0, help="seconds per response")
    parser.add_argument("--commands", nargs="+", choices=COMMANDS, default=COMMANDS)
    parser.add_argument("--output-dir", type=Path, default=DEFAULT_RESULTS)
    args = parser.parse_args()
    if args.list or not args.port:
        print("\n".join(available_ports()) or "No USB serial ports found")
        return 0
    if args.iterations < 1 or not math.isfinite(args.interval) or args.interval < 0.1 or not math.isfinite(args.timeout) or args.timeout <= 0:
        parser.error("use positive iterations and timeout, and an interval of at least 0.1 seconds")

    results = []
    report = {"started_utc": timestamp(), "port": args.port, "baud": BAUD, "requested": args.iterations, "results": results}
    try:
        with open_port(args.port, args.reset_lines_disconnected, writable=True) as (fd, port):
            report["port"] = str(port)
            exercise(fd, args, results)
    except (OSError, ValueError, KeyboardInterrupt) as error:
        report["error"] = str(error) or "interrupted"

    statuses = Counter(item["status"] for item in results)
    latencies = [item["latency_ms"] for item in results if item["status"] in ("success", "error")]
    report.update(completed_utc=timestamp(), statuses=dict(statuses), unattempted=args.iterations - len(results),
                  malformed=sum(item["malformed"] for item in results))
    if latencies:
        report["response_latency_ms"] = {"min": min(latencies), "median": statistics.median(latencies), "max": max(latencies)}
    path = report_path(args.output_dir, "uart")
    save_report(path, report)
    print(f"{statuses['success']}/{args.iterations} successful replies. Report {path}")
    if "error" in report:
        print(report["error"])
    return int(statuses["success"] != args.iterations or bool(report["malformed"]) or "error" in report)


if __name__ == "__main__":
    raise SystemExit(main())
