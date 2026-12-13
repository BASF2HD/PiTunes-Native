import importlib.util
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
INSTALLER_PATH = ROOT / "image" / "pc" / "boot" / "install-to-disk.py"


def _load_installer():
    spec = importlib.util.spec_from_file_location("pitunes_install_to_disk", INSTALLER_PATH)
    module = importlib.util.module_from_spec(spec)
    assert spec and spec.loader
    spec.loader.exec_module(module)
    return module


class DiskInstallerSafetyTest(unittest.TestCase):
    def setUp(self):
        self.mod = _load_installer()

    def test_excludes_live_usb_mounted_disks_usb_music_and_tiny_disks(self):
        gib = 1024 ** 3
        lsblk = {
            "blockdevices": [
                # Live boot USB -> must be excluded
                {"name": "sdb", "path": "/dev/sdb", "type": "disk", "tran": "usb", "rm": True, "ro": False, "size": 32 * gib, "model": "Boot USB"},
                # Removable USB music drive -> must be excluded
                {"name": "sdc", "path": "/dev/sdc", "type": "disk", "tran": "usb", "rm": True, "ro": False, "size": 128 * gib, "model": "Music USB"},
                # Internal SATA disk with a mounted partition -> must be excluded
                {
                    "name": "sdd", "path": "/dev/sdd", "type": "disk", "tran": "sata", "rm": False, "ro": False, "size": 500 * gib, "model": "Mounted Disk",
                    "children": [{"name": "sdd1", "size": 500 * gib, "fstype": "ext4", "mountpoint": "/mnt/data"}],
                },
                # Read-only disk -> must be excluded
                {"name": "sde", "path": "/dev/sde", "type": "disk", "tran": "sata", "rm": False, "ro": True, "size": 250 * gib, "model": "RO Disk"},
                # Too small (< 4 GiB) -> must be excluded
                {"name": "sdf", "path": "/dev/sdf", "type": "disk", "tran": "sata", "rm": False, "ro": False, "size": 2 * gib, "model": "Tiny DOM"},
                # Eligible internal NVMe SSD
                {
                    "name": "nvme0n1", "path": "/dev/nvme0n1", "type": "disk", "tran": "nvme", "rm": False, "ro": False, "size": 256 * gib, "model": "Intel NUC NVMe",
                    "children": [{"name": "nvme0n1p1", "size": 256 * gib, "fstype": "ntfs", "label": "Windows", "mountpoint": None}],
                },
                # Eligible internal SATA SSD
                {"name": "sda", "path": "/dev/sda", "type": "disk", "tran": "sata", "rm": False, "ro": False, "size": 120 * gib, "model": "Kingston SSD"},
            ]
        }
        eligible = self.mod.eligible_target_disks(lsblk, live_boot_disk="sdb")
        self.assertEqual([d["name"] for d in eligible], ["nvme0n1", "sda"])
        self.assertEqual(eligible[0]["model"], "Intel NUC NVMe")
        self.assertEqual(eligible[0]["partitions"], ["nvme0n1p1: 256.0 GiB ntfs [Windows]"])

    def test_confirmation_requires_exact_target_token(self):
        self.assertTrue(self.mod.verify_confirmation("INSTALL nvme0n1", "nvme0n1"))
        self.assertTrue(self.mod.verify_confirmation("  INSTALL sda  ", "/dev/sda"))
        self.assertFalse(self.mod.verify_confirmation("sda", "sda"))
        self.assertFalse(self.mod.verify_confirmation("INSTALL sdb", "sda"))
        self.assertFalse(self.mod.verify_confirmation("yes", "sda"))
        self.assertFalse(self.mod.verify_confirmation("", "sda"))

    def test_partition_paths_handle_sata_and_nvme_naming(self):
        self.assertEqual(self.mod.partition_paths("/dev/sda"), ("/dev/sda1", "/dev/sda2"))
        self.assertEqual(self.mod.partition_paths("/dev/nvme0n1"), ("/dev/nvme0n1p1", "/dev/nvme0n1p2"))
        self.assertEqual(self.mod.partition_paths("/dev/mmcblk0"), ("/dev/mmcblk0p1", "/dev/mmcblk0p2"))

    def test_installer_systemd_unit_never_conflicts_out_normal_boot_display(self):
        unit = (ROOT / "image" / "pc" / "boot" / "install-to-disk.service").read_text(encoding="utf-8")
        lightdm = (ROOT / "image" / "pc" / "boot" / "lightdm.conf").read_text(encoding="utf-8")
        mount_svc = (ROOT / "image" / "pc" / "boot" / "mount-music.service").read_text(encoding="utf-8")
        configure = (ROOT / "image" / "pc" / "boot" / "configure.sh").read_text(encoding="utf-8")
        # Conflicts= in a multi-user.target unit cancels LightDM/getty even when ConditionKernelCommandLine is false!
        self.assertNotIn("Conflicts=", unit)
        self.assertIn("ConditionKernelCommandLine=pitunes.install=1", unit)
        self.assertIn("ConditionKernelCommandLine=!pitunes.install=1", lightdm)
        self.assertIn("ConditionKernelCommandLine=!pitunes.install=1", mount_svc)
        self.assertIn("blacklist pcspkr", configure)


if __name__ == "__main__":
    unittest.main()
