"""Unit tests for Linux rclone Google Drive, OneDrive, and SMB NAS music sources."""
from pathlib import Path
import json
import sys
import tempfile
import time
import unittest
from unittest.mock import patch

BACKEND_DIR = str(Path(__file__).resolve().parents[1] / "backend")
if BACKEND_DIR not in sys.path:
    sys.path.insert(0, BACKEND_DIR)

import cloud_sources  # noqa: E402


class CloudSourcesTests(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.root = Path(self._tmp.name)
        self.cfg_dir = self.root / "config" / "sources"
        self.remotes_file = self.cfg_dir / "remotes.json"
        self.storage_dir = self.root / "storage"
        self._patches = [
            patch.object(cloud_sources, "SOURCES_CONFIG_DIR", self.cfg_dir),
            patch.object(cloud_sources, "REMOTES_FILE", self.remotes_file),
            patch.object(cloud_sources, "STORAGE_DIR", self.storage_dir),
        ]
        for p in self._patches:
            p.start()
        cloud_sources._jobs.clear()
        cloud_sources._mounts.clear()
        cloud_sources._pending_oauth.clear()

    def tearDown(self):
        for p in self._patches:
            p.stop()
        self._tmp.cleanup()

    def test_validation_rejects_traversal_and_bad_identifiers(self):
        with self.assertRaises(cloud_sources.CloudSourceError):
            cloud_sources._remote_path("../secret")
        with self.assertRaises(cloud_sources.CloudSourceError):
            cloud_sources._remote_path("/absolute/path")
        with self.assertRaises(cloud_sources.CloudSourceError):
            cloud_sources._identifier("bad/id")
        self.assertEqual(cloud_sources._remote_path("Music/Albums/"), "Music/Albums")
        self.assertTrue(cloud_sources.is_music_file("track.FLAC"))
        self.assertFalse(cloud_sources.is_music_file("notes.txt"))

    def test_smb_nas_obscures_password_probes_and_browses(self):
        calls: list[list[str]] = []

        def fake_rclone(args, *, input_text=None, timeout=120):
            calls.append(args)
            if args[:2] == ["obscure", "-"]:
                self.assertEqual(input_text, "topsecret\n")
                return "OBSCURED_VALUE\n"
            if "lsjson" in args and "--dirs-only" in args:
                return "[]"
            if "lsjson" in args:
                return json.dumps([
                    {"Name": "Jazz", "IsDir": True},
                    {"Name": "01 Song.flac", "IsDir": False, "Size": 12345},
                    {"Name": "readme.txt", "IsDir": False, "Size": 10},
                ])
            return ""

        with patch.object(cloud_sources, "rclone_binary", return_value="/usr/bin/rclone"), \
                patch.object(cloud_sources, "_run_rclone", side_effect=fake_rclone):
            res = cloud_sources.connect_smb_nas({
                "host": "192.168.1.50",
                "user": "musicuser",
                "password": "topsecret",
                "domain": "WORKGROUP",
            })
            self.assertTrue(res["ok"])
            sid = res["source"]["id"]
            self.assertNotIn("topsecret", json.dumps(res))
            conf_text = (self.cfg_dir / f"{sid}.conf").read_text(encoding="utf-8")
            self.assertIn("pass = OBSCURED_VALUE", conf_text)
            self.assertNotIn("topsecret", conf_text)

            listing = cloud_sources.list_remote_contents(sid, "Share")
            self.assertEqual(listing["directories"], ["Jazz"])
            self.assertEqual(listing["musicCount"], 1)
            self.assertEqual(listing["music"][0]["name"], "01 Song.flac")

    def test_onedrive_token_selects_main_drive_and_deduplicates_account(self):
        token = json.dumps({"access_token": "tok-1", "refresh_token": "ref-1"})
        with patch.object(cloud_sources, "_select_main_onedrive", return_value=("drv-123", "personal")):
            first = cloud_sources.connect_cloud_token({"provider": "onedrive", "token": token})
            second = cloud_sources.connect_cloud_token({"provider": "onedrive", "token": token, "name": "My OneDrive"})
        self.assertEqual(first["source"]["id"], second["source"]["id"])
        conf_text = (self.cfg_dir / f"{first['source']['id']}.conf").read_text(encoding="utf-8")
        self.assertIn("drive_id = drv-123", conf_text)
        self.assertIn("drive_type = personal", conf_text)

    def test_activate_streams_by_default_and_removes_cleanly(self):
        token = json.dumps({"access_token": "tok-g", "refresh_token": "ref-g"})
        created = cloud_sources.connect_cloud_token({"provider": "drive", "token": token})
        sid = created["source"]["id"]
        mounted_calls: list[tuple[str, str]] = []
        ready_paths: list[Path] = []
        restored = []

        def fake_mount(entry, folder):
            mounted_calls.append((entry["id"], folder))

        with patch.object(cloud_sources, "mount_remote", side_effect=fake_mount), \
                patch.object(cloud_sources, "unmount_remote"):
            act = cloud_sources.activate_source(
                {"id": sid, "folder": "MyMusic", "copyToLocal": False},
                on_ready=lambda p: ready_paths.append(p),
            )
            self.assertEqual(act["status"], "running")
            for _ in range(40):
                if cloud_sources._jobs[sid]["status"] != "running":
                    break
                time.sleep(0.05)
            self.assertEqual(cloud_sources._jobs[sid]["status"], "complete")
            self.assertEqual(mounted_calls, [(sid, "MyMusic")])
            self.assertEqual(len(ready_paths), 1)

            rem = cloud_sources.remove_source(
                {"id": sid},
                active_music_dir=str(ready_paths[0]),
                on_restore_local=lambda: restored.append(True),
            )
            self.assertTrue(rem["removed"])
            self.assertEqual(restored, [True])
            self.assertFalse((self.cfg_dir / f"{sid}.conf").exists())

    def test_install_script_includes_rclone_and_fuse3(self):
        install_sh = (Path(__file__).resolve().parents[1] / "install.sh").read_text(encoding="utf-8")
        self.assertIn("rclone fuse3", install_sh)
        self.assertIn("user_allow_other", install_sh)


if __name__ == "__main__":
    unittest.main()
