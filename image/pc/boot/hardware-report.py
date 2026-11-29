#!/usr/bin/env python3
"""Export allowlisted hardware and boot observations to the current boot disk."""
from collections import Counter
from datetime import datetime, timezone
from fnmatch import fnmatchcase
import os
from pathlib import Path
import re
import stat
import subprocess
import sys
import tempfile

BOOT = Path("/boot/efi")
UNITS = (
    "lightdm.service", "pitunes-api.service", "mpd.service",
    "NetworkManager.service", "pitunes-mount.service", "nginx.service",
)
MPD_EVENTS = {
    "audio-output-open-failed": r"failed to open (?:ALSA|audio|.*audio output|.*ALSA device)",
    "device-busy": r"device or resource busy",
    "device-missing": r"no such (?:file or directory|device)",
    "permission-denied": r"permission denied",
    "pcm-underrun": r"underrun",
}
KERNEL_EVENTS = {
    "acpi-bios-error": r"ACPI BIOS Error",
    "acpi-pci-osc-already-exists": r"AE_ALREADY_EXISTS",
    "b43-ucode15-missing": r"failed to load b43(?:-open)?/ucode15\.fw \(-2\)",
    "firmware-load-failure": r"(?:failed to load|Direct firmware load for).+\.fw",
    "graphics-error": r"(?:\bdrm\b|\bi915\b|\bnouveau\b|\bradeon\b).*\b(?:failed|error)\b",
    "audio-driver-error": r"\b(?:snd|sof)[_-]\w+.*\b(?:failed|error)\b",
    "usb-reset-disconnect": r"\busb\s+\d+-\d+.*(?:reset|disconnect)",
}


def read(path, limit=1024, tail=False):
    try:
        with open(path, "rb") as file:
            if tail:
                file.seek(max(0, os.fstat(file.fileno()).st_size - limit))
            return file.read(limit).decode("utf-8", "replace").strip()
    except OSError:
        return ""


def run(*command, timeout=5):
    try:
        return subprocess.run(command, capture_output=True, text=True, check=False,
                              errors="replace", timeout=timeout, env={**os.environ, "LC_ALL": "C"}).stdout
    except (OSError, subprocess.TimeoutExpired):
        return ""


def safe_component(text):
    return text if re.fullmatch(r"[\w .,()@+/-]{1,96}", text, re.ASCII) else "unavailable"


def flags(text, patterns):
    return Counter({name: len(re.findall(pattern, text, re.I)) for name, pattern in patterns.items()})


def boot_partition():
    if not Path("/etc/pitunes-pc-image").is_file():
        raise RuntimeError("PC image marker is missing")
    root = run("findmnt", "-n", "-o", "MAJ:MIN", "--mountpoint", "/").strip()
    esp = run("findmnt", "-n", "-o", "MAJ:MIN,FSTYPE", "--mountpoint", str(BOOT)).split()
    if len(esp) != 2 or esp[1] != "vfat" or any(not re.fullmatch(r"\d+:\d+", d) for d in (root, esp[0])):
        raise RuntimeError("The boot disk FAT partition is unavailable")
    root_dev, esp_dev = (Path("/sys/dev/block", device).resolve(strict=True) for device in (root, esp[0]))
    if root_dev == esp_dev or root_dev.parent != esp_dev.parent or not (esp_dev / "partition").exists():
        raise RuntimeError("The FAT partition is not on the current root disk")
    return BOOT


def lines_for_bus(bus):
    for path in sorted(Path("/sys/bus", bus, "devices").glob("*")):
        vendor, device = ("vendor", "device") if bus == "pci" else ("idVendor", "idProduct")
        parts = [read(path / key).removeprefix("0x").lower() for key in (vendor, device)]
        if not all(re.fullmatch(r"[0-9a-f]{4}", part) for part in parts):
            continue
        if bus == "pci":
            cls = read(path / "class").removeprefix("0x")
            if not re.fullmatch(r"(?:01|02|03|04|0c)[0-9a-f]{4}", cls):
                continue
            driver = (path / "driver").resolve().name if (path / "driver").is_symlink() else "unbound"
            yield f"PCI {cls} {':'.join(parts)} driver={safe_component(driver)}"
        else:
            speed = read(path / "speed")
            if not re.fullmatch(r"[0-9.]+", speed):
                speed = "unknown"
            yield f"USB {':'.join(parts)} link_Mbit/s={speed}"


def collect():
    yield "PiTunes Native PC hardware observations"
    yield datetime.now(timezone.utc).isoformat(timespec="seconds")
    commit = read("/opt/pitunes/config/.install-commit")
    yield "Source: " + (commit if re.fullmatch(r"[a-f0-9]{40}", commit) else "unknown")
    yield "Kernel: " + safe_component(os.uname().release)
    yield "Architecture: " + safe_component(os.uname().machine)
    yield "Boot mode: " + ("UEFI" if Path("/sys/firmware/efi").exists() else "BIOS")
    for key in ("sys_vendor", "product_name", "bios_version"):
        yield f"{key}: {safe_component(read(Path('/sys/class/dmi/id', key)))}"
    model = re.search(r"(?m)^model name\s*:\s*(.+)", read("/proc/cpuinfo", 4096))
    if model:
        yield "CPU: " + safe_component(model[1])
    policy = Path("/sys/devices/system/cpu/cpufreq/policy0")
    for name in ("scaling_driver", "scaling_governor", "scaling_available_governors",
                 "cpuinfo_min_freq", "cpuinfo_max_freq", "scaling_min_freq", "scaling_max_freq",
                 "cpuinfo_cur_freq", "scaling_cur_freq", "bios_limit"):
        value = read(policy / name)
        yield f"CPU {name}: {safe_component(value) if value else 'unavailable'}"
    memory = re.search(r"(?m)^MemTotal:\s+(\d+) kB", read("/proc/meminfo"))
    if memory:
        yield "MemTotal KiB: " + memory[1]
    uptime = read("/proc/uptime").split()
    if uptime and re.fullmatch(r"\d+\.\d+", uptime[0]):
        yield "Uptime seconds: " + uptime[0]
    analyze = run("systemd-analyze", "time").splitlines()
    for line in analyze:
        if line.startswith(("Startup finished in ", "graphical.target reached after ")) and re.fullmatch(r"[\w .()+=@-]+", line):
            yield line

    api_log = run("journalctl", "-b", "-u", "pitunes-api.service", "--no-pager", "-o", "cat", "-n", "400")
    for label in ("API ready", "startup source discovery", "first scan album commit", "scan completion"):
        timing = re.search(r"^PiTunes " + label + r" ms: ([0-9]{1,10})$", api_log, re.M)
        if timing:
            yield f"{label} ms: {timing[1]}"

    yield "\nHardware and firmware messages (classified kernel journal counts)"
    for key, count in flags(run("journalctl", "-b", "-k", "--no-pager", "-o", "cat", "-n", "2500"),
                            KERNEL_EVENTS).items():
        yield f"{key}: {count}"
    for bus in ("pci", "usb"):
        yield from lines_for_bus(bus)
    yield "wl module available for running kernel: " + str(bool(run("modinfo", "-n", "wl")))
    yield "wl loaded: " + str(Path("/sys/module/wl").exists())
    yield "b43 loaded: " + str(Path("/sys/module/b43").exists())
    yield "b43 ucode15 file present: " + str(any(Path("/lib/firmware").glob("b43*/ucode15.fw*")))
    for rfkill in sorted(Path("/sys/class/rfkill").glob("rfkill*")):
        if read(rfkill / "type") == "wlan":
            blocks = [read(rfkill / name) for name in ("soft", "hard")]
            if all(block in ("0", "1") for block in blocks):
                yield f"Wi-Fi rfkill: soft={blocks[0]} hard={blocks[1]}"
    for device in sorted(Path("/sys/class/net").glob("*")):
        if (device / "phy80211").is_dir() or (device / "wireless").is_dir():
            yield "Wi-Fi interface: " + safe_component(device.name)
    wireless = run("nmcli", "-t", "radio", "wifi").strip()
    yield "NetworkManager Wi-Fi radio: " + (wireless if wireless in ("enabled", "disabled") else "unavailable")

    yield "\nALSA playback devices and selected mixer states"
    for line in run("aplay", "-l").splitlines():
        if not re.fullmatch(r"card \d+: [\w .,\[\]()+:/-]{1,160}", line, re.ASCII):
            continue
        yield line
    for card in sorted(Path("/proc/asound").glob("card[0-9]*")):
        index = card.name.removeprefix("card")
        if not index.isdigit():
            continue
        for control in ("Master", "Speaker", "Headphone", "Auto-Mute Mode", "PCM"):
            output = run("amixer", "-c", index, "sget", control, timeout=1)
            if not output:
                continue
            values = sorted(set(re.findall(r"\[(on|off)\]|Item0: '(Enabled|Disabled)'", output)))
            observed = "/".join(a or b for a, b in values)
            yield f"Card {index}: {control} {observed or 'present'}"

    yield "\nService state"
    for unit in UNITS:
        state = run("systemctl", "show", unit, "-p", "ActiveState", "-p", "SubState",
                    "-p", "ActiveEnterTimestampMonotonic", "-p", "Result")
        for field in state.splitlines():
            if re.fullmatch(r"(?:ActiveState|SubState|Result|ActiveEnterTimestampMonotonic)=[A-Za-z0-9_-]+", field):
                yield f"{unit} {field}"
    for line in run("systemctl", "--failed", "--no-legend", "--plain").splitlines():
        fields = line.split()
        if fields and re.fullmatch(r"(?:pitunes-[a-z-]+|mpd|lightdm|NetworkManager|nginx)\.(?:service|mount)", fields[0]):
            yield "Failed unit: " + fields[0]

    yield "\nLightDM journal and Xorg (classified counts)"
    display = run("journalctl", "-b", "-u", "lightdm.service", "-n", "250", "--no-pager", "-o", "cat")
    xorg = read("/var/log/Xorg.0.log", 16384, tail=True) + read("/var/log/lightdm/x-0.log", 16384, tail=True)
    yield f"LightDM errors: {len(re.findall(r'failed|error', display, re.I))}"
    yield f"Xorg error markers: {xorg.count('(EE)')}"
    yield "Xorg driver mentions: " + ", ".join(
        name for name in ("modesetting", "libinput", "evdev", "fbdev", "vesa", "intel", "synaptics") if name in xorg
    )
    yield "\nMPD journal and recent log (classified counts)"
    mpd = run("journalctl", "-b", "-u", "mpd.service", "-n", "250", "--no-pager", "-o", "cat")
    mpd += read("/var/log/mpd/mpd.log", 32768, tail=True)
    for key, count in flags(mpd, MPD_EVENTS).items():
        yield f"{key}: {count}"


def install_b43(source, destination):
    if source.is_symlink() or not source.is_dir():
        raise RuntimeError("INSTALL-B43 must be a directory of extracted firmware.")
    if destination.exists() or destination.is_symlink():
        if (destination / "ucode15.fw").is_file():
            return "b43 firmware is already installed. Remove INSTALL-B43 from the boot partition."
        raise RuntimeError("Existing b43 firmware directory is incomplete. Preserve it and repair it from Debian Live.")

    files = sorted(
        file for file in source.iterdir()
        if not (file.name == ".DS_Store" or file.name.startswith("._"))
    )
    if not 1 <= len(files) <= 128 or not any(file.name == "ucode15.fw" for file in files):
        raise RuntimeError("INSTALL-B43 must include ucode15.fw and its matching firmware files.")
    total = 0
    for file in files:
        info = file.lstat()
        if (not stat.S_ISREG(info.st_mode) or not re.fullmatch(r"[a-z][a-z0-9_-]{0,47}\.fw", file.name)
                or not 1 <= info.st_size <= 512 * 1024):
            raise RuntimeError("INSTALL-B43 contains an invalid firmware file.")
        total += info.st_size
    if total > 4 * 1024 * 1024:
        raise RuntimeError("INSTALL-B43 exceeds the firmware size limit.")

    with tempfile.TemporaryDirectory(prefix=".pitunes-firmware-", dir=destination.parent) as temporary:
        staged = Path(temporary) / "b43"
        staged.mkdir(mode=0o755)
        for file in files:
            with file.open("rb") as stream:
                payload = stream.read(512 * 1024 + 1)
            if not 1 <= len(payload) <= 512 * 1024:
                raise RuntimeError("The firmware changed while copying.")
            target = staged / file.name
            target.write_bytes(payload)
            target.chmod(0o644)
        staged.rename(destination)
    return "b43 firmware installed. Remove INSTALL-B43 and restart PiTunes to load it."


def bcm4312_present(devices=Path("/sys/bus/pci/devices")):
    return any(read(device / "vendor") == "0x14e4" and read(device / "device") == "0x4315"
               for device in devices.iterdir())


def install_wl(source, modules, release):
    if source.parent.is_symlink() or not stat.S_ISREG(source.lstat().st_mode):
        raise RuntimeError("INSTALL-WL/wl.ko must be a regular file.")
    if not re.fullmatch(r"6\.1\.0-[0-9]+-686-pae", release) or not modules.is_dir():
        raise RuntimeError("This is not a supported PiTunes i386 kernel.")
    if not 1 <= source.stat().st_size <= 12 * 1024 * 1024:
        raise RuntimeError("The Broadcom driver file size is invalid.")
    with source.open("rb") as stream:
        payload = stream.read(12 * 1024 * 1024 + 1)
    # 32-bit little-endian relocatable ELF, e_machine = EM_386.
    if (len(payload) > 12 * 1024 * 1024 or payload[:6] != b"\x7fELF\x01\x01"
            or payload[16:20] != b"\x01\x00\x03\x00"):
        raise RuntimeError("Expected an uncompressed 32-bit x86 kernel module.")
    with tempfile.TemporaryDirectory(prefix=".pitunes-wl-", dir=modules) as temporary:
        staged = Path(temporary) / "wl.ko"
        staged.write_bytes(payload)
        staged.chmod(0o644)
        if (run("modinfo", "-F", "name", str(staged)) != "wl"
                or run("modinfo", "-F", "vermagic", str(staged)).split(maxsplit=1)[:1] != [release]
                or not any(alias.startswith("pci:") and
                           fnmatchcase("pci:v000014e4d00004315sv00000000sd00000000bc02sc80i00", alias.lower())
                           for alias in run("modinfo", "-F", "alias", str(staged)).splitlines())):
            raise RuntimeError("wl is missing the running kernel ABI or the BCM4312 PCI alias.")
        target = modules / "updates" / "pitunes" / "wl.ko"
        local = run("modinfo", "-k", release, "-n", "wl")
        if local and Path(local) != target:
            raise RuntimeError("Another wl module is already installed. The existing driver was kept.")
        target.parent.mkdir(parents=True, exist_ok=True)
        if target.exists() and target.read_bytes() != payload:
            raise RuntimeError("A different PiTunes wl module is already installed.")
        installed = not target.exists()
        if installed:
            staged.replace(target)
        try:
            subprocess.run(["depmod", "-a", release], check=True, capture_output=True, timeout=10)
        except (subprocess.CalledProcessError, subprocess.TimeoutExpired):
            if installed:
                target.unlink(missing_ok=True)
            raise RuntimeError("wl could not be indexed by depmod.") from None
    return "wl installed for " + release + ". Remove INSTALL-WL from the boot partition."


def main():
    destination = boot_partition()
    failed = False
    if sys.argv[1:] == ["--install-wl"]:
        name = "wl-install.txt"
        try:
            if not bcm4312_present():
                raise RuntimeError("This PC does not report a Broadcom BCM4312 (14e4:4315).")
            release = os.uname().release
            report = install_wl(destination / "INSTALL-WL" / "wl.ko", Path("/lib/modules") / release, release) + "\n"
        except (OSError, RuntimeError) as error:
            failed = True
            report = str(error) + "\n"
    elif sys.argv[1:] == ["--install-b43"]:
        name = "b43-install.txt"
        try:
            if not Path("/sys/module/b43").is_dir() and not bcm4312_present():
                raise RuntimeError("The b43 driver is absent. Verify the PCI ID and select the matching firmware.")
            report = install_b43(destination / "INSTALL-B43", Path("/lib/firmware/b43")) + "\n"
        except (OSError, RuntimeError) as error:
            failed = True
            report = str(error) + "\n"
    else:
        name = "pitunes-display.log" if sys.argv[1:] == ["--display-failure"] else "pitunes-hardware.txt"
        report = "\n".join(collect()) + "\n"
    temporary = None
    try:
        with tempfile.NamedTemporaryFile(mode="w", encoding="utf-8", dir=destination, prefix=".pitunes-report-",
                                         delete=False) as file:
            temporary = Path(file.name)
            file.write(report)
            file.flush()
            os.fsync(file.fileno())
        temporary.replace(destination / name)
    finally:
        if temporary:
            temporary.unlink(missing_ok=True)
    print(f"Saved {name} on the PITUNES_EFI partition.")
    if failed:
        raise RuntimeError(report.strip())


if __name__ == "__main__":
    try:
        main()
    except (OSError, RuntimeError) as error:
        sys.exit(str(error))
