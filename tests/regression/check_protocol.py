#!/usr/bin/env python3
"""Check firmware command inventory against Arduino and the reviewed app contract."""

import json
import os
from pathlib import Path
import re
import unittest


ROOT = Path(__file__).resolve().parents[2]
CONTRACT = json.loads((ROOT / "tests/fixtures/flutter_contract.json").read_text())
VERB = r"(?:GET|ADD|UPDATE|DELETE|SET|SYNC|TEST|CHANGE|STOP|CLEAR|ENABLE)_[A-Z_]+"


def names(text, quote):
    return set(re.findall(rf"{quote}({VERB}){quote}", text))


class Inventory(unittest.TestCase):
    def test_command_names_match_reference(self):
        arduino = ROOT / "reference_arduino"
        reference = set().union(*(names((arduino / path).read_text(), '"')
                                  for path in ("BellCommands.cpp", "BellManagement.cpp", "BellSecurity.cpp")))
        native = names((ROOT / "firmware/components/bell_commands/bell_commands.c").read_text(), '"')
        app = set().union(*map(set, CONTRACT["command_sources"].values()))
        self.assertEqual(len(app), 18)
        self.assertEqual(len(native), 21)
        self.assertEqual(native, reference)
        self.assertEqual(native - app, set(CONTRACT["firmware_only"]))
        self.assertTrue(app <= native)

    def test_profile_scheduler_commands_are_additive(self):
        commands = ROOT / "firmware/components/bell_commands"
        original = names((commands / "bell_commands.c").read_text(), '"')
        added = names((commands / "profile_scheduler_commands.c").read_text(), '"')
        self.assertEqual(added, {
            "SET_DEFAULT_PROFILE", "GET_DEFAULT_PROFILE", "ADD_PROFILE_SCHEDULE",
            "GET_PROFILE_SCHEDULES", "GET_PROFILE_SCHEDULE", "UPDATE_PROFILE_SCHEDULE",
            "ENABLE_PROFILE_SCHEDULE", "DELETE_PROFILE_SCHEDULE", "GET_PROFILE_SCHEDULER_STATUS",
        })
        self.assertFalse(added & original)

    def test_reviewed_app_transport(self):
        source = os.environ.get("SMARTBELL_FLUTTER_SOURCE")
        if source is None:
            self.skipTest("set SMARTBELL_FLUTTER_SOURCE to the reviewed app checkout for source comparison")
        root = Path(source)
        for path, expected in CONTRACT["command_sources"].items():
            self.assertEqual(names((root / path).read_text(), "'"), set(expected))
        app_profile = (root / "lib/ble/ble_profile.dart").read_text()
        app_controller = (root / "lib/ble/ble_controller.dart").read_text()
        recent_store = (root / "lib/ble/recent_device_store.dart").read_text()
        native = (ROOT / "firmware/components/bell_ble/bell_ble.c").read_text()
        config_dir = ROOT / "firmware/components/bell_config"
        config = (config_dir / "Kconfig.projbuild").read_text()
        legacy = re.search(r'config SMARTBELL_BLE_LEGACY_NAME\s+string[^\n]+\n\s+default "([^"]+)"', config)
        self.assertIsNotNone(legacy)
        self.assertEqual(legacy[1], CONTRACT["device_name"])
        self.assertIn(CONTRACT["device_name"], app_profile)
        self.assertIn("device.serviceUuids.contains(serviceUuid)", app_profile)
        self.assertIn("withServices: const []", app_controller)
        self.assertIn("_devices[device.id] = device", app_controller)
        self.assertIn("seenIds.add(device.id)", recent_store)
        self.assertIn("bell_identity_get_ble_name()", native)
        uuids = re.findall(r"[a-f0-9]{8}(?:-[a-f0-9]{4}){3}-[a-f0-9]{12}", app_profile)
        self.assertEqual(uuids[0], CONTRACT["service_uuid"])
        self.assertEqual(len(uuids), 4)
        for label, uuid in zip(("service", "status", "rx", "tx"), uuids):
            match = re.search(rf"{label}_uuid\[\]\s*=\s*\{{([^}}]+)\}}", native)
            self.assertIsNotNone(match)
            little_endian = bytes(int(part, 16) for part in re.findall(r"0x[\da-f]{2}", match[1]))
            self.assertEqual(little_endian, bytes.fromhex(uuid.replace("-", ""))[::-1])
        unfold = (root / "lib/ble/ble_command_request.dart").read_text() + (root / "lib/ble/ble_reply_decoder.dart").read_text()
        firmware = (ROOT / "firmware/components/bell_ble/bell_ble_transfer.c").read_text()
        for control in CONTRACT["controls"]:
            self.assertIn(control, unfold)
            self.assertIn(control, firmware)

    def test_reviewed_app_scopes_schedule_editor(self):
        source = os.environ.get("SMARTBELL_FLUTTER_SOURCE")
        if source is None:
            self.skipTest("set SMARTBELL_FLUTTER_SOURCE to the reviewed app checkout for source comparison")
        root = Path(source)
        connection = (root / "lib/ui/ble_connection_screen.dart").read_text()
        editor = (root / "lib/ui/add_schedule_screen.dart").read_text()
        schedule = (root / "lib/schedules/bell_schedule.dart").read_text()
        self.assertIn("selectedProfileId: _selectedProfileId", connection)
        self.assertIn("_profileId = schedule?.profileId ?? widget.selectedProfileId", editor)
        self.assertIn("profileId: _profileId", editor)
        self.assertRegex(schedule, r"""if \(profileId != null\) 'profile_id': profileId""")


class CaseResult(unittest.TextTestResult):
    def startTest(self, test):
        super().startTest(test)
        print(f"CASE START {test._testMethodName}", flush=True)

    def addSuccess(self, test):
        super().addSuccess(test)
        print(f"CASE PASS {test._testMethodName}", flush=True)

    def addSkip(self, test, reason):
        super().addSkip(test, reason)
        print(f"CASE SKIP {test._testMethodName} {reason}", flush=True)


if __name__ == "__main__":
    unittest.main(testRunner=unittest.TextTestRunner(resultclass=CaseResult))
