#!/usr/bin/env python3
"""Interactive PiTunes-Native internal-disk installer.

Safety invariants (AGENTS.md & docs/ATOM_HARDWARE.md):
- Never runs automatically or non-interactively; requires an interactive TTY.
- Excludes the live boot disk, any disk with mounted partitions, read-only
  disks, removable USB media (including music USB drives), and disks < 4 GiB.
- Displays model, capacity, transport, firmware boot mode, and existing
  partitions before prompting.
- Requires typing the exact confirmation string "INSTALL <disk_name>".
- Re-verifies target identity and zero mounted partitions immediately before
  writing.
"""

from __future__ import annotations

import json
import os
import shutil
import subprocess
import sys
from pathlib import Path
from typing import Any

MIN_DISK_BYTES = 4 * 1024 * 1024 * 1024  # 4 GiB minimum
EXCLUDED_TRANSPORTS = {"usb", "loop", "zram"}
INSTALL_MOUNT = Path("/mnt/pitunes-install")


def _has_mounted_descendant(device: dict[str, Any]) -> bool:
    if device.get("mountpoint"):
        return True
    mountpoints = device.get("mountpoints") or []
    if any(mp for mp in mountpoints if mp):
        return True
    for child in device.get("children") or []:
        if _has_mounted_descendant(child):
            return True
    return False


def _partition_summary(device: dict[str, Any]) -> list[str]:
    summary: list[str] = []
    for child in device.get("children") or []:
        name = str(child.get("name") or "")
        size_gb = float(child.get("size") or 0) / (1024.0 ** 3)
        fstype = str(child.get("fstype") or "unformatted")
        label = str(child.get("label") or "").strip()
        label_part = f" [{label}]" if label else ""
        summary.append(f"{name}: {size_gb:.1f} GiB {fstype}{label_part}")
    return summary


def eligible_target_disks(
    lsblk_data: dict[str, Any],
    live_boot_disk: str,
) -> list[dict[str, Any]]:
    """Filter lsblk JSON output to safe, eligible internal target disks."""
    live_norm = str(live_boot_disk or "").strip().removeprefix("/dev/")
    eligible: list[dict[str, Any]] = []
    for dev in lsblk_data.get("blockdevices") or []:
        if str(dev.get("type") or "").lower() != "disk":
            continue
        name = str(dev.get("name") or "").strip()
        path = str(dev.get("path") or f"/dev/{name}").strip()
        if not name or name == live_norm:
            continue
        if bool(dev.get("ro")):
            continue
        if bool(dev.get("rm")):
            continue
        tran = str(dev.get("tran") or "").strip().lower()
        if tran in EXCLUDED_TRANSPORTS:
            continue
        size = int(dev.get("size") or 0)
        if size < MIN_DISK_BYTES:
            continue
        if _has_mounted_descendant(dev):
            continue
        eligible.append({
            "name": name,
            "path": path,
            "size": size,
            "size_gib": round(size / (1024.0 ** 3), 1),
            "model": str(dev.get("model") or "Unknown model").strip(),
            "tran": tran or "internal",
            "partitions": _partition_summary(dev),
        })
    return eligible


def expected_confirmation(disk_name: str) -> str:
    clean = str(disk_name or "").strip().removeprefix("/dev/")
    return f"INSTALL {clean}"


def verify_confirmation(typed: str, disk_name: str) -> bool:
    clean = str(disk_name or "").strip().removeprefix("/dev/")
    if not clean:
        return False
    return str(typed or "").strip() == expected_confirmation(clean)


def partition_paths(disk_path: str) -> tuple[str, str]:
    """Return (efi_part, root_part) for SATA (/dev/sda1) or NVMe/MMC (/dev/nvme0n1p1)."""
    suffix = "p" if disk_path[-1].isdigit() else ""
    return f"{disk_path}{suffix}1", f"{disk_path}{suffix}2"


def detect_live_boot_disk() -> str:
    root_src = subprocess.check_output(
        ["findmnt", "-no", "SOURCE", "/"], text=True
    ).strip()
    if not root_src:
        raise RuntimeError("Could not determine live root device.")
    pkname = subprocess.check_output(
        ["lsblk", "-no", "PKNAME", root_src], text=True
    ).strip()
    return pkname or root_src.removeprefix("/dev/")


def query_lsblk() -> dict[str, Any]:
    raw = subprocess.check_output(
        [
            "lsblk", "-J", "-b", "-o",
            "NAME,PATH,TYPE,TRAN,RM,RO,SIZE,MODEL,MOUNTPOINT,FSTYPE,LABEL",
        ],
        text=True,
    )
    return json.loads(raw)


def _run(cmd: list[str], *, input_text: str | None = None) -> None:
    subprocess.run(cmd, input=input_text, text=True, check=True)


def install_to_target(disk: dict[str, Any], live_boot_disk: str) -> None:
    disk_path = disk["path"]
    disk_name = disk["name"]

    # Re-verify target eligibility immediately before destructive write
    refreshed = eligible_target_disks(query_lsblk(), live_boot_disk)
    if not any(d["name"] == disk_name and d["size"] == disk["size"] for d in refreshed):
        raise RuntimeError(
            f"Target disk {disk_path} changed state or is no longer eligible; aborting safely."
        )

    arch = Path("/etc/pitunes-pc-image").read_text(encoding="utf-8").strip()
    efi_target = "x86_64-efi" if arch == "amd64" else "i386-efi"
    efi_part, root_part = partition_paths(disk_path)

    print(f"\n[1/6] Partitioning {disk_path} (128 MiB EFI + full-disk ext4 root)...")
    layout = "label: dos\nunit: sectors\n2048,262144,0c,*\n264192,,83\n"
    _run(["sfdisk", "--wipe", "always", disk_path], input_text=layout)
    _run(["udevadm", "settle"])

    print(f"[2/6] Formatting {efi_part} (FAT32) and {root_part} (ext4)...")
    _run(["mkfs.vfat", "-F", "32", "-n", "PITUNES_EFI", efi_part])
    _run(["mkfs.ext4", "-F", "-L", "PITUNES_ROOT", root_part])
    _run(["udevadm", "settle"])

    efi_uuid = subprocess.check_output(["blkid", "-s", "UUID", "-o", "value", efi_part], text=True).strip()
    root_uuid = subprocess.check_output(["blkid", "-s", "UUID", "-o", "value", root_part], text=True).strip()
    if not efi_uuid or not root_uuid:
        raise RuntimeError("Failed to read new filesystem UUIDs.")

    INSTALL_MOUNT.mkdir(parents=True, exist_ok=True)
    mounted_binds: list[Path] = []
    efi_mounted = False
    root_mounted = False
    try:
        _run(["mount", root_part, str(INSTALL_MOUNT)])
        root_mounted = True
        efi_dir = INSTALL_MOUNT / "boot/efi"
        efi_dir.mkdir(parents=True, exist_ok=True)
        _run(["mount", efi_part, str(efi_dir)])
        efi_mounted = True

        print("[3/6] Copying PiTunes-Native system to internal disk...")
        _run([
            "rsync", "-aAX", "--info=progress2",
            "--exclude=/dev/*", "--exclude=/proc/*", "--exclude=/sys/*",
            "--exclude=/tmp/*", "--exclude=/run/*", "--exclude=/mnt/*",
            "--exclude=/media/*", "--exclude=/lost+found",
            "--exclude=/boot/efi/*", "--exclude=/var/cache/pitunes/*",
            "/", f"{INSTALL_MOUNT}/",
        ])

        print("[4/6] Writing /etc/fstab with new partition UUIDs...")
        fstab = (
            f"UUID={root_uuid} / ext4 defaults,noatime 0 1\n"
            f"UUID={efi_uuid} /boot/efi vfat umask=0077,nofail,x-systemd.device-timeout=5s 0 2\n"
        )
        (INSTALL_MOUNT / "etc/fstab").write_text(fstab, encoding="utf-8")

        build_txt = Path("/boot/efi/PITUNES-BUILD.txt")
        if build_txt.is_file():
            shutil.copy2(build_txt, efi_dir / "PITUNES-BUILD.txt")

        print(f"[5/6] Installing GRUB bootloader (BIOS + {efi_target})...")
        for sub in ("dev", "dev/pts", "proc", "sys", "run"):
            target_sub = INSTALL_MOUNT / sub
            target_sub.mkdir(parents=True, exist_ok=True)
            _run(["mount", "--bind", f"/{sub}", str(target_sub)])
            mounted_binds.append(target_sub)

        _run([
            "chroot", str(INSTALL_MOUNT),
            "grub-install", "--target=i386-pc", "--recheck", disk_path,
        ])
        early = INSTALL_MOUNT / "tmp/pitunes-grub-install.cfg"
        early.write_text(
            f"search.fs_uuid {root_uuid} root\nset prefix=($root)/boot/grub\n",
            encoding="utf-8",
        )
        _run([
            "chroot", str(INSTALL_MOUNT),
            "grub-mkimage", "-O", "i386-pc", "-d", "/usr/lib/grub/i386-pc",
            "-o", "/boot/grub/i386-pc/core.img", "-p", "/boot/grub",
            "-c", "/tmp/pitunes-grub-install.cfg",
            "biosdisk", "part_msdos", "ext2", "search_fs_uuid", "normal",
        ])
        _run([
            "chroot", str(INSTALL_MOUNT),
            "/usr/lib/grub/i386-pc/grub-bios-setup",
            "-d", "/usr/lib/grub/i386-pc", disk_path,
        ])
        early.unlink(missing_ok=True)
        _run([
            "chroot", str(INSTALL_MOUNT),
            "grub-install", f"--target={efi_target}",
            "--efi-directory=/boot/efi", "--removable", "--no-nvram",
        ])
        custom_cfg = INSTALL_MOUNT / "boot/grub/custom.cfg"
        custom_cfg.write_text(
            f"menuentry 'PiTunes (compatible graphics)' {{\n"
            f"    search --no-floppy --fs-uuid --set=root {root_uuid}\n"
            f"    linux /vmlinuz root=UUID={root_uuid} ro quiet net.ifnames=0 nomodeset pitunes.safe-graphics=1\n"
            f"    initrd /initrd.img\n"
            f"}}\n",
            encoding="utf-8",
        )
        _run(["chroot", str(INSTALL_MOUNT), "update-grub"])

        print("[6/6] Syncing disk buffers...")
        _run(["sync"])
    finally:
        for path in reversed(mounted_binds):
            subprocess.run(["umount", "-l", str(path)], check=False)
        if efi_mounted:
            subprocess.run(["umount", str(INSTALL_MOUNT / "boot/efi")], check=False)
        if root_mounted:
            subprocess.run(["umount", str(INSTALL_MOUNT)], check=False)


def main() -> int:
    if os.geteuid() != 0:
        print("ERROR: PiTunes disk installer must run as root.", file=sys.stderr)
        return 1
    if not Path("/etc/pitunes-pc-image").is_file():
        print("ERROR: This installer is only supported on PiTunes-Native PC images.", file=sys.stderr)
        return 1
    if not sys.stdin.isatty():
        print("ERROR: Refusing non-interactive execution. Interactive TTY required.", file=sys.stderr)
        return 1

    # Silence kernel console logs and PC speaker bell before showing interactive prompt.
    subprocess.run(["dmesg", "-n", "1"], check=False, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    subprocess.run(["setterm", "--blength", "0"], check=False, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    sys.stdout.write("\033[2J\033[H")
    sys.stdout.flush()

    boot_mode = "UEFI" if Path("/sys/firmware/efi").is_dir() else "Legacy BIOS"
    live_disk = detect_live_boot_disk()
    candidates = eligible_target_disks(query_lsblk(), live_disk)

    print("\n============================================================")
    print("  PiTunes-Native Internal Disk Installer (Interactive)")
    print("============================================================")
    print(f"  Firmware mode : {boot_mode}")
    print(f"  Live boot USB : /dev/{live_disk} (excluded)")
    print("------------------------------------------------------------")

    if not candidates:
        print("No eligible internal disks found.")
        print("(Removable USB drives, mounted disks, and disks < 4 GiB are excluded.)")
        input("\nPress Enter to reboot...")
        subprocess.run(["systemctl", "reboot"], check=False)
        return 1

    for idx, disk in enumerate(candidates, start=1):
        print(f"  [{idx}] {disk['path']}  —  {disk['model']}  ({disk['size_gib']} GiB, {disk['tran']})")
        if disk["partitions"]:
            for part in disk["partitions"]:
                print(f"        existing: {part}")
        else:
            print("        existing: (no partitions)")

    print("------------------------------------------------------------")
    choice = input("Select target disk number to ERASE and install PiTunes (or 'q' to cancel): ").strip()
    if choice.lower() in ("q", "quit", ""):
        print("Installation cancelled. No disks were modified.")
        input("Press Enter to reboot...")
        subprocess.run(["systemctl", "reboot"], check=False)
        return 0

    if not choice.isdigit() or not (1 <= int(choice) <= len(candidates)):
        print("Invalid selection. No disks were modified.")
        input("Press Enter to reboot...")
        subprocess.run(["systemctl", "reboot"], check=False)
        return 1

    target = candidates[int(choice) - 1]
    confirm_token = expected_confirmation(target["name"])
    print("\nWARNING: ALL DATA ON THE SELECTED DISK WILL BE PERMANENTLY ERASED!")
    print(f"  Target : {target['path']} ({target['model']}, {target['size_gib']} GiB)")
    typed = input(f"\nType '{confirm_token}' exactly to proceed: ").strip()
    if not verify_confirmation(typed, target["name"]):
        print("\nConfirmation did not match. Installation aborted; no disks were modified.")
        input("Press Enter to reboot...")
        subprocess.run(["systemctl", "reboot"], check=False)
        return 1

    try:
        install_to_target(target, live_disk)
    except Exception as exc:
        print(f"\nINSTALLATION FAILED: {exc}", file=sys.stderr)
        input("Press Enter to reboot...")
        subprocess.run(["systemctl", "reboot"], check=False)
        return 1

    print("\n============================================================")
    print("  PiTunes-Native installed successfully!")
    print("  Remove the USB drive now, then press Enter to reboot.")
    print("============================================================")
    input()
    subprocess.run(["systemctl", "reboot"], check=False)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
