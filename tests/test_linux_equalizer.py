"""Unit tests for the Linux MPD/ALSA 10-band graphic equalizer backend."""
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

BACKEND_DIR = str(Path(__file__).resolve().parents[1] / "backend")
if BACKEND_DIR not in sys.path:
    sys.path.insert(0, BACKEND_DIR)

import equalizer  # noqa: E402


class FakeMpd:
    def __init__(self):
        self.commands: list[str] = []
        self.enabled = {"0": True, "1": False}

    def command(self, cmd: str) -> list[str]:
        self.commands.append(cmd)
        if cmd == "outputs":
            return [
                "outputid: 0",
                "outputname: ALSA default",
                "outputplugin: alsa",
                f"outputenabled: {'1' if self.enabled['0'] else '0'}",
                "outputid: 1",
                "outputname: PiTunes Equalizer",
                "outputplugin: alsa",
                f"outputenabled: {'1' if self.enabled['1'] else '0'}",
            ]
        if cmd.startswith("disableoutput "):
            self.enabled[cmd.split()[1]] = False
            return []
        if cmd.startswith("enableoutput "):
            self.enabled[cmd.split()[1]] = True
            return []
        return []


class LinuxEqualizerTests(unittest.TestCase):
    def setUp(self):
        equalizer._state = None

    def tearDown(self):
        equalizer._state = None

    def test_db_to_alsaequal_percent_mapping(self):
        self.assertEqual(equalizer.db_to_alsaequal_percent(0.0), 66)
        self.assertEqual(equalizer.db_to_alsaequal_percent(12.0), 83)
        self.assertEqual(equalizer.db_to_alsaequal_percent(-12.0), 50)
        self.assertEqual(equalizer.db_to_alsaequal_percent(-48.0), 0)
        self.assertEqual(equalizer.db_to_alsaequal_percent(24.0), 100)

    def test_unsupported_fallback_stays_bit_direct(self):
        with patch.object(equalizer, "equalizer_supported", return_value=False):
            payload = equalizer.get_equalizer_payload()
        self.assertTrue(payload["ok"])
        self.assertFalse(payload["supported"])
        self.assertFalse(payload["enabled"])
        self.assertEqual(payload["bands"], [0.0] * 10)

    def test_toggle_switches_mpd_outputs_without_ebusy_and_persists_presets(self):
        mpd = FakeMpd()
        amixer_calls: list[list[str]] = []

        def fake_run(cmd, **kwargs):
            amixer_calls.append(cmd)

        with tempfile.TemporaryDirectory() as tmp:
            state_file = Path(tmp) / "equalizer.json"
            with patch.object(equalizer, "EQ_STATE_FILE", state_file), \
                    patch.object(equalizer, "equalizer_supported", return_value=True), \
                    patch.object(equalizer.subprocess, "run", side_effect=fake_run):
                # 1. Apply Bass Boost and enable EQ
                res = equalizer.update_equalizer({"action": "apply_preset", "presetId": "bass-boost"}, mpd)
                self.assertEqual(res["presetId"], "bass-boost")
                self.assertEqual(res["bands"][0], 6.0)

                res = equalizer.update_equalizer({"enabled": True, "persist": True}, mpd)
                self.assertTrue(res["enabled"])
                # Direct ALSA must be disabled BEFORE equalizer output is enabled to avoid ALSA EBUSY
                self.assertIn("disableoutput 0", mpd.commands)
                self.assertIn("enableoutput 1", mpd.commands)
                self.assertLess(mpd.commands.index("disableoutput 0"), mpd.commands.index("enableoutput 1"))
                self.assertEqual(len(amixer_calls), 20)  # 10 bands x 2 updates
                self.assertEqual(amixer_calls[-10], ["amixer", "-q", "-D", "pitunes_equal", "sset", "00. 31 Hz", "75"])

                # 2. Save custom preset and verify persistence across reload
                saved = equalizer.update_equalizer({"action": "save_preset", "name": "My Atom Speakers"}, mpd)
                self.assertEqual(len(saved["custom"]), 1)
                cid = saved["custom"][0]["id"]
                self.assertEqual(saved["presetId"], cid)

                equalizer._state = None
                reloaded = equalizer.get_equalizer_payload()
                self.assertTrue(reloaded["enabled"])
                self.assertEqual(reloaded["presetId"], cid)

                # 3. Turn EQ off -> disables equal output first, restores bit-direct ALSA default
                mpd.commands.clear()
                off = equalizer.update_equalizer({"enabled": False, "persist": True}, mpd)
                self.assertFalse(off["enabled"])
                self.assertLess(mpd.commands.index("disableoutput 1"), mpd.commands.index("enableoutput 0"))

                # 4. Delete custom preset
                deleted = equalizer.update_equalizer({"action": "delete_preset", "id": cid}, mpd)
                self.assertEqual(deleted["custom"], [])


if __name__ == "__main__":
    unittest.main()
