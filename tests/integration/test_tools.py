#!/usr/bin/env python3
"""Exercise the operator tools with files, pipes and local pseudo-terminals."""

import errno
import json
import os
from pathlib import Path
import pty
import select
import subprocess
import sys
import tempfile
import time
import unittest


ROOT = Path(__file__).resolve().parents[2]
TOOLS = ROOT / "tools"
REPLIES = {
    "GET_TIME": {"rtc_ready": True, "datetime": "2026-12-16T10:00:00"},
    "GET_SCHEDULES": {"active_profile_id": 1, "profile_id": 1, "schedules": [], "count": 0},
    "GET_PROFILES": {"active_profile_id": 1, "profiles": [{"id": 1, "enabled": True}], "count": 1},
    "GET_HOLIDAYS": {"holidays": [], "count": 0},
}


class ToolTests(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory(prefix="smartbell-tools-")
        self.addCleanup(work.cleanup)
        self.work = Path(work.name)

    def command(self, name, *args):
        return [sys.executable, str(TOOLS / name), *map(str, args), "--output-dir", str(self.work)]

    def report(self, prefix):
        return json.loads(next(self.work.glob(prefix + "-*.json")).read_text())

    def run_uart(self, mode, count):
        master, slave = pty.openpty()
        port = os.ttyname(slave)
        os.close(slave)
        requests = []
        argv = self.command("uart_stress_test.py", "--port", port, "--iterations", count, "--interval", "0.1", "--timeout", "1")
        pending = bytearray()
        try:
            with subprocess.Popen(argv, stdout=subprocess.PIPE, stderr=subprocess.PIPE) as child:
                try:
                    deadline = time.monotonic() + 8
                    while child.poll() is None and time.monotonic() < deadline:
                        if master is None or not select.select([master], [], [], 0.05)[0]:
                            time.sleep(0.01)
                            continue
                        try:
                            data = os.read(master, 4096)
                        except OSError as error:
                            if error.errno != errno.EIO:
                                raise
                            time.sleep(0.01)
                            continue
                        pending.extend(data)
                        while b"\n" in pending:
                            line, _, pending = pending.partition(b"\n")
                            item = json.loads(line)
                            command = item["cmd"]
                            self.assertEqual(item, {"cmd": command})
                            self.assertIn(command, REPLIES)
                            requests.append(command)
                            if mode == "disconnect":
                                os.close(master)
                                master = None
                                break
                            if mode == "timeout":
                                continue
                            if mode == "malformed":
                                os.write(master, b"{broken}\r\n")
                            reply = json.dumps({"status": "success", "cmd": command, **REPLIES[command]}).encode()
                            os.write(master, b"[CONFIG] SmartBell | Development\r\n"
                                     b"[IDENTITY] SmartBell-AB1234\r\nI (...) harmless diagnostic\r\n" + reply[:10])
                            os.write(master, reply[10:] + b"\r\n")
                    stdout, stderr = child.communicate(timeout=1)
                    self.assertFalse(stderr, stderr.decode())
                    self.assertTrue(stdout, "tool did not produce a report summary")
                    return child.returncode, requests, self.report("uart")
                finally:
                    if child.poll() is None:
                        child.kill()
        finally:
            if master is not None:
                os.close(master)

    def test_uart_serial_allowlist_roundtrip(self):
        code, requests, report = self.run_uart("success", 4)
        self.assertEqual(code, 0, report)
        self.assertEqual(requests, list(REPLIES))
        self.assertEqual(report["statuses"], {"success": 4})
        self.assertGreaterEqual(report["response_latency_ms"]["median"], 0)
        self.assertEqual(report["malformed"], 0)

    def test_uart_malformed_reply_is_counted(self):
        code, requests, report = self.run_uart("malformed", 1)
        self.assertEqual(code, 1)
        self.assertEqual(requests, ["GET_TIME"])
        self.assertEqual(report["statuses"], {"success": 1})
        self.assertEqual(report["malformed"], 1)

    def test_uart_timeout_ends_the_run(self):
        code, requests, report = self.run_uart("timeout", 4)
        self.assertEqual(code, 1)
        self.assertEqual(requests, ["GET_TIME"])
        self.assertEqual(report["statuses"], {"timeout": 1})
        self.assertEqual(report["unattempted"], 3)

    def test_uart_disconnect_ends_the_run(self):
        code, requests, report = self.run_uart("disconnect", 2)
        self.assertEqual(code, 1)
        self.assertEqual(requests, ["GET_TIME"])
        self.assertIn("disconnected", report["statuses"])

    def test_busy_port_and_reset_gate(self):
        master, slave = pty.openpty()
        try:
            result = subprocess.run(self.command("uart_stress_test.py", "--port", os.ttyname(slave)),
                                    capture_output=True, check=False, timeout=6)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("in use", self.report("uart")["error"])
        finally:
            os.close(slave)
            os.close(master)
        result = subprocess.run(self.command("reliability_monitor.py", "--port", "/dev/null"),
                                capture_output=True, check=False, timeout=6)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("DTR and RTS", self.report("reliability")["ended_early"])

    def test_offline_monitor_classifies_logs(self):
        fixture = ROOT / "tests/fixtures/reliability_sample.log"
        result = subprocess.run(self.command("reliability_monitor.py", "--input", fixture, "--duration", "72h"),
                                capture_output=True, check=False, timeout=6)
        self.assertEqual(result.returncode, 1)
        report = self.report("reliability")
        self.assertIsNone(report["live_observed_seconds"])
        self.assertFalse(report["completed_requested_window"])
        for label in ("watchdog", "panic", "stack_overflow", "announced_reboot", "unexpected_reboot", "ble_error",
                      "rtc_error", "i2c_error", "nvs_error", "bell_start", "bell_stop"):
            self.assertEqual(report["events"][label], 1, label)
        self.assertEqual(report["heap"]["free_heap_bytes"]["min"], 74000)
        self.assertEqual(report["heap"]["minimum_free_heap_bytes"]["min"], 65000)
        self.assertEqual(report["heap"]["largest_available_block_bytes"]["last"], 32000)
        self.assertEqual(report["task_stack_minimum_free_bytes"], {"BLE": 1800, "SCHEDULER": 1700})

    def test_monitor_measures_live_pipe_duration(self):
        args = self.command("reliability_monitor.py", "--stdin", "--duration", "1s")
        with subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE) as child:
            try:
                child.stdin.write(b"I (...) BELL_OUTPUT: Bell started\nI (...) BELL_OUTPUT: Bell stopped\n")
                child.stdin.flush()
                self.assertEqual(child.wait(timeout=6), 0)
            finally:
                if child.poll() is None:
                    child.kill()
        report = self.report("reliability")
        self.assertTrue(report["completed_requested_window"])
        self.assertGreaterEqual(report["live_observed_seconds"], 1)
        self.assertEqual(report["starts_without_observed_stop"], 0)

    def test_markdown_report_generation(self):
        source = self.work / "source.json"
        target = self.work / "report.md"
        source.write_text(json.dumps({"timestamp_utc": "2026-12-16T00:00:00Z", "totals": {"pass": 1, "fail": 1, "skipped": 0},
                                      "cases": [{"suite": "example", "name": "fault", "status": "FAIL"}],
                                      "runs": [{"name": "stress", "seconds": 2.5, "metrics": [{"iterations": 1000}]}]}))
        subprocess.run([sys.executable, str(TOOLS / "generate_test_report.py"), str(source), "--output", str(target)],
                       check=True, capture_output=True, timeout=6)
        text = target.read_text()
        self.assertIn("1 passed, 1 failed, 0 skipped", text)
        self.assertIn("| example | fault | FAIL |", text)
        self.assertIn("iterations=1000", text)


class CaseResult(unittest.TextTestResult):
    def startTest(self, test):
        super().startTest(test)
        print(f"CASE START {test._testMethodName}", flush=True)

    def addSuccess(self, test):
        super().addSuccess(test)
        print(f"CASE PASS {test._testMethodName}", flush=True)


if __name__ == "__main__":
    unittest.main(testRunner=unittest.TextTestRunner(resultclass=CaseResult))
