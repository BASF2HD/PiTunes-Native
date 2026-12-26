#!/usr/bin/env python3
"""Resolve the automatic PC output before MPD starts."""
import os
from pathlib import Path
import re
import tempfile

from audio_output import AUTO_DEVICE, _proc_pcm_devices

DEVICE = re.compile(r"plughw:(?:CARD=[A-Za-z0-9_]+,DEV=\d+|\d+,\d+)")
AUTO_EQ_SLAVE = re.compile(r'(# PiTunes automatic equal slave\n\s*slave\.pcm\s+)"[^"]+"')


def preferred_pcm(devices):
    """Prefer a built-in analogue PCM, leaving arbitrary USB/HDMI routing alone."""
    for device in devices:
        description = device["device_desc"].lower()
        card = device["card_id"].lower()
        if "analog" not in description or "usb" in description or "usb" in card:
            continue
        short = device["short_name"]
        pcm = f"plughw:CARD={short},DEV={device['device']}"
        if not DEVICE.fullmatch(pcm):
            pcm = f"plughw:{device['card']},{device['device']}"
        return pcm
    return "default"


def _atomic_replace(path: Path, text: str) -> None:
    with tempfile.NamedTemporaryFile(mode="w", dir=path.parent, delete=False) as output:
        try:
            temp = Path(output.name)
            output.write(text)
            output.flush()
            os.fchmod(output.fileno(), path.stat().st_mode & 0o777)
            temp.replace(path)
        finally:
            temp.unlink(missing_ok=True)


def select_default(config=Path("/etc/mpd.conf"), asound=Path("/etc/asound.conf")):
    old = config.read_text()
    if not AUTO_DEVICE.search(old):
        return
    pcm = preferred_pcm(_proc_pcm_devices())
    new = AUTO_DEVICE.sub(lambda m: m[1] + f'"{pcm}"', old, count=1)
    if new != old:
        _atomic_replace(config, new)
    if asound.is_file():
        old_asound = asound.read_text()
        if AUTO_EQ_SLAVE.search(old_asound):
            new_asound = AUTO_EQ_SLAVE.sub(lambda m: m[1] + f'"{pcm}"', old_asound, count=1)
            if new_asound != old_asound:
                _atomic_replace(asound, new_asound)
    if new != old:
        print(f"MPD automatic PCM: {pcm}")


if __name__ == "__main__":
    select_default()
