#!/usr/bin/env python3
"""Exercise the M24 terminal workflow using simulated UART responses."""

from contextlib import redirect_stderr, redirect_stdout
from datetime import datetime
import io
from itertools import chain, count
from pathlib import Path
import sys
import unittest
from unittest.mock import patch


sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
import m24_profile_scheduler_test as m24


class SimulatedDevice:
    timeout = 1

    def __init__(self):
        self.steps = iter(["2026-12-15T09:00:02", "2026-12-15T09:01:00", "2026-12-15T09:03:00"])
        self.requests = []
        self.existing = [{"id": 42, "profile_id": 1, "enabled": False, "start_date": "2026-12-15",
                          "start_time": "09:00:00", "end_date": "2026-12-15", "end_time": "09:04:00"}]
        self.bells = []
        self.temp = None
        self.drop_ack = False
        self.bad_switch = False
        self.edit_after_creation = False

    def request(self, command, **fields):
        self.requests.append((command, fields))
        if command == "GET_PROFILES":
            return {"active_profile_id": 1, "count": 2, "profiles": [{"id": 1, "enabled": True},
                                                                    {"id": 2, "enabled": True}]}
        if command == "GET_TIME":
            return {"rtc_ready": True, "datetime": "2026-12-15T09:00:00"}
        if command == "GET_SCHEDULES":
            assert fields == {"all": True}
            return {"schedules": self.bells, "count": len(self.bells)}
        if command == "GET_PROFILE_SCHEDULES":
            return {"schedules": self.existing, "count": len(self.existing), "total": len(self.existing),
                    "next_after_id": None}
        if command == "ADD_PROFILE_SCHEDULE":
            self.temp = {"id": 43, **fields}
            if self.drop_ack:
                raise m24.TestError("ADD timing out")
            return {"id": 43}
        if command == "GET_PROFILE_SCHEDULE":
            assert fields == {"id": 43}
            return {"schedule": self.temp}
        if command == "DELETE_PROFILE_SCHEDULE":
            assert fields == {"id": 43}
            self.temp = None
            return {"id": 43}
        assert command == "GET_PROFILE_SCHEDULER_STATUS"
        time = "2026-12-15T09:00:00" if self.temp is None else next(self.steps)
        active = self.temp is not None and "09:01" in time and not self.bad_switch
        if active and self.edit_after_creation:
            self.temp["enabled"] = False
        return {"rtc_valid": True, "datetime": time, "default_profile_id": 1, "active_profile_id": 2 if active else 1,
                "source": "SCHEDULED" if active else "DEFAULT", "activation_id": 43 if active else None,
                "activation_end": "2026-12-15T09:03:00" if active else None, "count": len(self.existing)}


class FakeSerial:
    def __init__(self, incoming):
        self.incoming = bytearray(incoming)
        self.written = b""

    @property
    def in_waiting(self):
        return min(11, len(self.incoming))

    def read(self, length):
        line = self.incoming[:length]
        del self.incoming[:length]
        return bytes(line)

    def write(self, data):
        self.written += data
        return len(data)

    def reset_input_buffer(self):
        self.incoming.clear()


class Cases(unittest.TestCase):
    def setUp(self):
        self.device = SimulatedDevice()
        self.output = io.StringIO()
        self.errors = io.StringIO()
        for context in (redirect_stdout(self.output), redirect_stderr(self.errors),
                        patch.object(m24.time, "sleep", return_value=None)):
            context.__enter__()
            self.addCleanup(context.__exit__, None, None, None)

    def test_uart_validates_complete_frame_and_ignores_logs(self):
        port = FakeSerial(b'I BLE: ready\r\n{}\n{broken}\n{"cmd":"OTHER","status":"success"}\n'
                          b'{"cmd":"GET_TIME","status":"success","rtc_ready":true}\r\n')
        reply = m24.SerialCommands(port, 1).request("GET_TIME")
        self.assertIs(reply["rtc_ready"], True)
        self.assertEqual(port.written, b'{"cmd":"GET_TIME"}\n')

    def test_uart_discards_overlong_and_times_out(self):
        port = FakeSerial(b"a" * (m24.MAX_LINE_BYTES + 1) + b"\n" +
                          b'{"cmd":"GET_TIME","status":"error","message":"unavailable"}\n')
        with self.assertRaisesRegex(m24.Rejected, "unavailable"):
            m24.SerialCommands(port, 1).request("GET_TIME")
        with patch.object(m24.time, "monotonic", side_effect=[0, 2]):
            with self.assertRaisesRegex(m24.TestError, "No reply"):
                m24.SerialCommands(FakeSerial(b""), 1).request("GET_TIME")

    def test_startup_retries_profiles_after_first_frame_is_lost(self):
        port = FakeSerial(b"partial boot line")
        write = port.write

        def respond_after_boot(data):
            sent = write(data)
            if port.written.count(b"\n") == 2:
                port.incoming.extend(b'{"cmd":"GET_PROFILES","status":"success","count":0,"profiles":[]}\r\n')
            return sent

        ticks = chain((0, 0, 2), (2 + step / 100 for step in count()))
        with patch.object(port, "write", side_effect=respond_after_boot), \
                patch.object(m24.time, "monotonic", side_effect=ticks):
            response = m24.read_startup_profiles(m24.SerialCommands(port, 1))
        self.assertEqual(response["profiles"], [])
        self.assertEqual(port.written, b'{"cmd":"GET_PROFILES"}\n' * 2)

    def test_startup_reports_silent_console_after_two_reads(self):
        port = FakeSerial(b"")
        with patch.object(m24.time, "monotonic", side_effect=[0, 2, 2, 4]):
            with self.assertRaisesRegex(m24.TestError, "Development UART JSON"):
                m24.read_startup_profiles(m24.SerialCommands(port, 1))
        self.assertEqual(port.written, b'{"cmd":"GET_PROFILES"}\n' * 2)

    def test_switch_confirms_three_phases_and_cleans_only_owned_record(self):
        m24.run_switch(self.device, profile_id=2, allow_relay=False)
        self.assertEqual([cmd for cmd, _ in self.device.requests if cmd.startswith(("ADD", "DELETE", "SYNC", "TEST"))],
                         ["ADD_PROFILE_SCHEDULE", "DELETE_PROFILE_SCHEDULE"])
        self.assertEqual(len(self.device.existing), 1)
        self.assertIsNone(self.device.temp)
        self.assertIn("PASS default restored 1", self.output.getvalue())
        self.assertIn("PASS automatic profile switching and cleanup", self.output.getvalue())

    def test_existing_activation_aborts_before_write(self):
        self.device.existing[0]["enabled"] = True
        with self.assertRaisesRegex(m24.TestError, "42 conflicts"):
            m24.run_switch(self.device, profile_id=2, allow_relay=False)
        self.assertIsNone(self.device.temp)

    def test_relay_confirmation_checks_weekly_and_date_bells(self):
        self.device.bells = [
            {"id": 6, "profile_id": 2, "enabled": True, "type": "WEEKLY", "days": [2], "time": "09:02"},
            {"id": 7, "profile_id": 1, "enabled": True, "type": "DATES", "dates": ["2026-12-15"], "time": "09:00"},
            {"id": 8, "profile_id": 2, "enabled": True, "type": "WEEKLY", "days": [3], "time": "09:02"},
        ]
        with self.assertRaisesRegex(m24.TestError, "--allow-relay"):
            m24.run_switch(self.device, profile_id=2, allow_relay=False)
        self.assertIn("could operate the relay: 6, 7", self.output.getvalue())
        self.assertIsNone(self.device.temp)
        m24.run_switch(self.device, profile_id=2, allow_relay=True)
        self.assertIsNone(self.device.temp)

    def test_lost_creation_ack_leaves_all_records_for_manual_inspection(self):
        self.device.drop_ack = True
        with self.assertRaisesRegex(m24.TestError, "timing out"):
            m24.run_switch(self.device, profile_id=2, allow_relay=False)
        self.assertIsNotNone(self.device.temp)
        self.assertIn("Creation was not confirmed", self.errors.getvalue())
        self.assertFalse(any(name.startswith("DELETE") for name, _ in self.device.requests))

    def test_verification_error_still_cleans_its_record(self):
        self.device.bad_switch = True
        with self.assertRaisesRegex(m24.TestError, "Incorrect selection"):
            m24.run_switch(self.device, profile_id=2, allow_relay=False)
        self.assertIsNone(self.device.temp)

    def test_cleanup_leaves_record_edited_by_another_client(self):
        self.device.edit_after_creation = True
        with self.assertRaisesRegex(m24.TestError, "Activation 43 changed"):
            m24.run_switch(self.device, profile_id=2, allow_relay=False)
        self.assertIsNotNone(self.device.temp)
        self.assertFalse(any(name.startswith("DELETE") for name, _ in self.device.requests))

    def test_validates_pagination_and_local_date_format(self):
        records = [{"id": n} for n in (3, 4, 6)]
        with patch.object(self.device, "request", side_effect=[
            {"count": 2, "total": 3, "schedules": records[:2], "next_after_id": 4},
            {"count": 1, "total": 3, "schedules": records[2:], "next_after_id": None},
        ]) as request:
            self.assertEqual(m24.read_periods(self.device), records)
            self.assertEqual(request.call_args.kwargs, {"after_id": 4})
        with self.assertRaises(m24.TestError):
            m24.local_time("2026-2-09T09:00:00")
        self.assertEqual(m24.local_time("2028-02-29T00:00:00"), datetime(2028, 2, 29))


class Result(unittest.TextTestResult):
    def startTest(self, test):
        super().startTest(test)
        print(f"CASE START {test._testMethodName}", flush=True)

    def addSuccess(self, test):
        super().addSuccess(test)
        print(f"CASE PASS {test._testMethodName}", flush=True)


if __name__ == "__main__":
    unittest.main(testRunner=unittest.TextTestRunner(resultclass=Result))
