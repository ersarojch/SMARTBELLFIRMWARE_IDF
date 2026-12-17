#!/usr/bin/env python3
"""Inspect or test SmartBell M24 over the development JSON console."""

import argparse
from dataclasses import dataclass
from datetime import datetime, timedelta
import json
import sys
import time


MAX_REQUEST_BYTES = 1200
MAX_LINE_BYTES = 8192
MAX_PERIODS = 32
START_DELAY = timedelta(seconds=60)
TEST_LENGTH = timedelta(seconds=120)
END_CHECK = timedelta(seconds=10)
LOCAL_FORMAT = "%Y-%m-%dT%H:%M:%S"


class TestError(Exception):
    """A command or test could not be verified."""


class Rejected(TestError):
    """The device sent an explicit error reply."""


class NoReply(TestError):
    """The serial response deadline expired."""


class SerialCommands:
    def __init__(self, port, timeout):
        self.port = port
        self.timeout = timeout
        self.pending = bytearray()
        self.discarding = False

    def request(self, command, /, **fields):
        encoded = json.dumps({"cmd": command, **fields}, separators=(",", ":"), allow_nan=False).encode("ascii")
        if len(encoded) > MAX_REQUEST_BYTES:
            raise TestError(f"{command} exceeds the {MAX_REQUEST_BYTES}-byte UART request limit")
        if self.port.write(encoded + b"\n") != len(encoded) + 1:
            raise TestError(f"Short write for {command}")
        deadline = time.monotonic() + self.timeout
        while time.monotonic() < deadline:
            line, separator, remainder = self.pending.partition(b"\n")
            if separator:
                self.pending = bytearray(remainder)
                if self.discarding or len(line) > MAX_LINE_BYTES:
                    self.discarding = False
                    continue
                try:
                    reply = json.loads(line)
                except (ValueError, RecursionError):
                    continue
                if not isinstance(reply, dict) or reply.get("cmd") != command:
                    continue
                if reply.get("status") == "error" and isinstance(reply.get("message"), str):
                    raise Rejected(f"{command}: {reply['message']}")
                if reply.get("status") != "success":
                    raise TestError(f"Invalid reply from {command}: {reply}")
                return reply
            if len(self.pending) > MAX_LINE_BYTES:
                self.pending.clear()
                self.discarding = True
            self.pending.extend(self.port.read(max(1, min(512, self.port.in_waiting))))
        self.pending.clear()
        self.discarding = False
        self.port.reset_input_buffer()
        raise NoReply(f"No reply to {command} within {self.timeout:g} seconds")


def read_startup_profiles(client):
    # Opening the USB serial port can reset the board, losing the first frame during boot.
    try:
        return client.request("GET_PROFILES")
    except NoReply:
        print("Waiting for the SmartBell console. Retrying GET_PROFILES.", flush=True)
    try:
        return client.request("GET_PROFILES")
    except NoReply as error:
        raise TestError("No SmartBell JSON reply after two GET_PROFILES attempts. Close other serial monitors "
                        "and verify Development UART JSON is enabled on this port.") from error


def int_field(response, key, minimum=1):
    value = response.get(key)
    if type(value) is not int or not minimum <= value <= 2**31 - 1:
        raise TestError(f"Invalid {key} in {response.get('cmd', 'device record')}")
    return value


def array_field(response, key):
    result = response.get(key)
    if (not isinstance(result, list) or len(result) != int_field(response, "count", 0)
            or any(not isinstance(item, dict) for item in result)):
        raise TestError(f"Invalid {key} list from {response.get('cmd', 'device')}")
    return result


def local_time(value):
    try:
        result = datetime.strptime(value, LOCAL_FORMAT)
    except (TypeError, ValueError) as error:
        raise TestError("Device returned an invalid local date/time") from error
    if not 2000 <= result.year <= 2099 or result.strftime(LOCAL_FORMAT) != value:
        raise TestError("Device returned an invalid local date/time")
    return result


def read_clock(client):
    response = client.request("GET_TIME")
    if response.get("rtc_ready") is not True:
        raise TestError("DS3231 is unavailable")
    return local_time(response.get("datetime"))


def status_time(status):
    if status.get("rtc_valid") is not True:
        raise TestError("DS3231 time is invalid")
    return local_time(status.get("datetime"))


def read_periods(client):
    rows = []
    after = 0
    expected_total = None
    for _ in range(MAX_PERIODS):
        reply = client.request("GET_PROFILE_SCHEDULES", after_id=after)
        page = array_field(reply, "schedules")
        total = int_field(reply, "total", 0)
        if total > MAX_PERIODS or (expected_total is not None and expected_total != total):
            raise TestError("Activation records changed during discovery. Retry discovery.")
        expected_total = total
        for row in page:
            row_id = int_field(row, "id")
            if row_id <= after:
                raise TestError("Activation IDs are out of order")
            after = row_id
        rows.extend(page)
        if "next_after_id" not in reply:
            raise TestError("Activation list omitted its pagination cursor")
        if reply["next_after_id"] is None:
            if len(rows) != total:
                raise TestError("Activation records changed during discovery. Retry discovery.")
            return rows
        if not page or int_field(reply, "next_after_id") != after or len(rows) >= total:
            raise TestError("Invalid activation list cursor")
    raise TestError("Activation list exceeded its page limit")


@dataclass(frozen=True)
class TestWindow:
    default_id: int
    profile_id: int
    start: datetime
    end: datetime

    def fields(self):
        return {
            "profile_id": self.profile_id,
            "start_date": self.start.date().isoformat(),
            "start_time": self.start.strftime("%H:%M:%S"),
            "end_date": self.end.date().isoformat(),
            "end_time": self.end.strftime("%H:%M:%S"),
            "enabled": True,
        }


def check_conflicts(periods, now, end):
    for period in periods:
        enabled = period.get("enabled")
        if type(enabled) is not bool:
            raise TestError("Invalid enabled flag in activation record")
        if enabled:
            start_date = local_time(f"{period.get('start_date')}T{period.get('start_time')}")
            end_date = local_time(f"{period.get('end_date')}T{period.get('end_time')}")
            if start_date >= end_date:
                raise TestError("Invalid time interval in activation record")
            if start_date < end + END_CHECK and now < end_date:
                raise TestError(f"Activation {int_field(period, 'id')} conflicts with the test or its verification interval")


def output_risks(schedules, window, now):
    risks = []
    # A matched event may wait behind other rings. Check the maximum normal backlog
    # as well as all minutes through restoration and follow-up verification.
    first = (now - timedelta(minutes=22)).replace(second=0, microsecond=0)
    last = window.end + END_CHECK
    for bell in schedules:
        owner = int_field(bell, "profile_id")
        enabled = bell.get("enabled")
        if type(enabled) is not bool:
            raise TestError("Invalid enabled flag in bell schedule")
        if owner not in (window.default_id, window.profile_id) or not enabled:
            continue
        bell_id = int_field(bell, "id")
        clock = bell.get("time")
        if not isinstance(clock, str):
            raise TestError(f"Bell schedule {bell_id} has an invalid time")
        local_time(f"2000-01-01T{clock}:00")  # Bell schedules use HH:MM.
        weekly = bell.get("type") == "WEEKLY"
        if weekly and isinstance(bell.get("days"), list):
            days = bell["days"]
            if not days or any(type(day) is not int or not 0 <= day <= 6 for day in days):
                raise TestError(f"Bell schedule {bell_id} has invalid weekdays")
            occurrences = days
        elif bell.get("type") == "DATES" and isinstance(bell.get("dates"), list):
            dates = bell["dates"]
            if not dates:
                raise TestError(f"Bell schedule {bell_id} has no dates")
            for date in dates:
                local_time(f"{date}T00:00:00")
            occurrences = dates
        else:
            raise TestError(f"Bell schedule {bell_id} could not be evaluated safely")
        moment = first
        while moment <= last:
            calendar_key = (moment.weekday() + 1) % 7 if weekly else moment.date().isoformat()
            if moment.strftime("%H:%M") == clock and calendar_key in occurrences:
                risks.append(bell_id)
                break
            moment += timedelta(minutes=1)
    return risks


def prepare_switch(client, profile_id):
    profiles = read_startup_profiles(client)
    records = array_field(profiles, "profiles")
    if not any(int_field(profile, "id") == profile_id and profile.get("enabled") is True for profile in records):
        raise TestError(f"Test profile {profile_id} is missing or disabled")
    periods = read_periods(client)
    schedules = array_field(client.request("GET_SCHEDULES", all=True), "schedules")
    now = read_clock(client)
    status = client.request("GET_PROFILE_SCHEDULER_STATUS")
    estimate = status_time(status)
    if abs((now - estimate).total_seconds()) > 3:
        raise TestError("RTC and scheduler times disagree. Retry once the RTC is steady.")
    now = max(now, estimate)
    fallback = int_field(status, "default_profile_id")
    if (int_field(status, "active_profile_id") != fallback or status.get("source") != "DEFAULT"
            or status.get("activation_id") is not None or int_field(profiles, "active_profile_id") != fallback):
        raise TestError("Start the test while the default profile is active")
    if profile_id == fallback:
        raise TestError("Choose an enabled test profile different from the default")
    if (len(periods) != int_field(status, "count", 0) or
            not any(int_field(profile, "id") == fallback and profile.get("enabled") is True for profile in records)):
        raise TestError("The stored configuration changed during discovery")
    window = TestWindow(fallback, profile_id, now + START_DELAY, now + START_DELAY + TEST_LENGTH)
    local_time(window.end.strftime(LOCAL_FORMAT))
    check_conflicts(periods, now, window.end)
    return window, output_risks(schedules, window, now)


def verify_switch(client, window, activation_id):
    deadline = time.monotonic() + (START_DELAY + TEST_LENGTH + END_CHECK).total_seconds() + client.timeout
    phase = -1
    while time.monotonic() < deadline:
        reply = client.request("GET_PROFILE_SCHEDULER_STATUS")
        stamp = status_time(reply)
        if int_field(reply, "default_profile_id") != window.default_id:
            raise TestError("The default profile changed during the test")
        expected_phase = 0 if stamp < window.start else 1 if stamp < window.end else 2
        if expected_phase not in (phase, phase + 1):
            raise TestError("RTC moved or a verification interval was missed")
        active = expected_phase == 1
        expected_profile = window.profile_id if active else window.default_id
        if (int_field(reply, "active_profile_id") != expected_profile
                or reply.get("source") != ("SCHEDULED" if active else "DEFAULT")
                or reply.get("activation_id") != (activation_id if active else None)
                or reply.get("activation_end") != (window.end.strftime(LOCAL_FORMAT) if active else None)):
            raise TestError(f"Incorrect selection at {stamp.isoformat()}: {reply}")
        if expected_phase != phase:
            phase = expected_phase
            label = ("original profile", "scheduled profile", "default restored")[phase]
            print(f"PASS {label} {expected_profile} at {stamp.isoformat()}", flush=True)
            if phase == 2:
                return
        time.sleep(0.5)
    raise TestError("Timed out waiting for automatic profile restoration")


def cleanup(client, activation_id, fields):
    actual = client.request("GET_PROFILE_SCHEDULE", id=activation_id).get("schedule")
    if (not isinstance(actual, dict) or int_field(actual, "id") != activation_id
            or actual.get("enabled") is not True
            or any(actual.get(key) != value for key, value in fields.items())):
        raise TestError(f"Activation {activation_id} changed. It was left in place for review.")
    deleted = client.request("DELETE_PROFILE_SCHEDULE", id=activation_id)
    if int_field(deleted, "id") != activation_id:
        raise TestError(f"Device did not confirm deletion of activation {activation_id}")
    print(f"PASS removed test activation {activation_id}", flush=True)


def run_switch(client, profile_id, allow_relay):
    window, risks = prepare_switch(client, profile_id)
    if risks:
        print("Bell schedule IDs that could operate the relay: " + ", ".join(map(str, risks)), flush=True)
        if not allow_relay:
            raise TestError("Confirm physical bell output by rerunning with --allow-relay")
    fields = window.fields()
    try:
        reply = client.request("ADD_PROFILE_SCHEDULE", **fields)
        activation_id = int_field(reply, "id")
    except Rejected:
        raise
    except (TestError, OSError, KeyboardInterrupt):
        print(f"Creation was not confirmed. Inspect GET_PROFILE_SCHEDULES for {json.dumps(fields)} before cleanup.",
              file=sys.stderr)
        raise
    print(f"Created temporary activation {activation_id} from {window.start.isoformat()} to {window.end.isoformat()}",
          flush=True)
    try:
        verify_switch(client, window, activation_id)
    finally:
        try:
            cleanup(client, activation_id, fields)
        except (TestError, OSError, KeyboardInterrupt):
            print(f"Review activation {activation_id} with GET_PROFILE_SCHEDULE before deleting it manually.",
                  file=sys.stderr)
            raise
    print("PASS automatic profile switching and cleanup")


def interactive(client):
    print("Enter one JSON object per line. Ctrl-D exits.")
    for line in sys.stdin:
        if not line.strip():
            continue
        try:
            command = json.loads(line)
            if not isinstance(command, dict) or not isinstance(command.get("cmd"), str) or not command["cmd"]:
                raise ValueError("A JSON object with a nonempty cmd string is required")
            name = command.pop("cmd")
            reply = client.request(name, **command)
            print(json.dumps(reply, ensure_ascii=False), flush=True)
        except (ValueError, Rejected, RecursionError) as error:
            print(f"FAIL {error}", file=sys.stderr)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", required=True, help="Development console device, e.g. /dev/ttyUSB0")
    parser.add_argument("--baud", type=int, default=115200, help="Console baud rate (default 115200)")
    parser.add_argument("--timeout", type=float, default=5, help="Response timeout in seconds (default 5)")
    parser.add_argument("--profile-id", type=int, help="ID of an enabled alternate profile for --test-switch")
    parser.add_argument("--allow-relay", action="store_true", help="Confirm the switch test may trigger existing bells")
    modes = parser.add_mutually_exclusive_group(required=True)
    modes.add_argument("--status", action="store_true")
    modes.add_argument("--interactive", action="store_true")
    modes.add_argument("--test-switch", action="store_true")
    args = parser.parse_args()
    if args.baud <= 0 or not 0 < args.timeout < float("inf"):
        parser.error("--baud and --timeout must be positive and finite")
    if args.test_switch and (args.profile_id is None or not 1 <= args.profile_id <= 2**31 - 1):
        parser.error("--test-switch requires a positive --profile-id")
    if not args.test_switch and (args.profile_id is not None or args.allow_relay):
        parser.error("--profile-id and --allow-relay apply to --test-switch")
    try:
        import serial
    except ImportError:
        print("FAIL pyserial is required. Run python3 -m pip install pyserial in your chosen Python environment.",
              file=sys.stderr)
        return 1
    try:
        # Set the intended reset/boot-line levels before opening the port.
        port = serial.Serial(baudrate=args.baud, timeout=min(0.2, args.timeout), write_timeout=args.timeout,
                             exclusive=True)
        port.dtr = False
        port.rts = False
        port.port = args.port
        with port:
            client = SerialCommands(port, args.timeout)
            if args.status:
                profiles = array_field(read_startup_profiles(client), "profiles")
                status = client.request("GET_PROFILE_SCHEDULER_STATUS")
                print(json.dumps({"status": status, "profiles": profiles, "activations": read_periods(client)},
                                 indent=2, ensure_ascii=False))
                print("PASS read-only profile inspection")
            elif args.interactive:
                interactive(client)
            else:
                run_switch(client, args.profile_id, args.allow_relay)
    except KeyboardInterrupt:
        print("FAIL canceled", file=sys.stderr)
        return 130
    except (OSError, ValueError, TestError) as error:
        print(f"FAIL {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
