"""Real-time 10-band graphic equalizer for Linux MPD/ALSA appliances via alsaequal (CAPS Eq10X2)."""
from __future__ import annotations

import json
import math
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import threading
from typing import Any

from shared import CONFIG_DIR

BAND_COUNT = 10
GAIN_MIN = -12.0
GAIN_MAX = 12.0
PREAMP_MIN = -12.0
PREAMP_MAX = 6.0
MAX_CUSTOM_PRESETS = 50

# Exact control names exposed by libasound2-plugin-equal (CAPS Eq10X2).
ALSA_BAND_CONTROLS = (
    "00. 31 Hz",
    "01. 63 Hz",
    "02. 125 Hz",
    "03. 250 Hz",
    "04. 500 Hz",
    "05. 1 kHz",
    "06. 2 kHz",
    "07. 4 kHz",
    "08. 8 kHz",
    "09. 16 kHz",
)

ALSA_CTL_DEVICE = "pitunes_equal"
MPD_DIRECT_OUTPUT_NAME = "ALSA default"
MPD_EQUAL_OUTPUT_NAME = "PiTunes Equalizer"

BUILT_IN_PRESETS: tuple[dict[str, Any], ...] = (
    {"id": "flat", "name": "Flat", "bands": [0.0] * 10, "preamp": 0.0, "builtIn": True},
    {"id": "bass-boost", "name": "Bass Boost", "bands": [6.0, 5.5, 4.5, 3.0, 1.0, 0.0, 0.0, 0.0, 0.0, 0.0], "preamp": 0.0, "builtIn": True},
    {"id": "treble-boost", "name": "Treble Boost", "bands": [0.0, 0.0, 0.0, 0.0, 0.0, 1.0, 2.5, 4.0, 5.0, 6.0], "preamp": 0.0, "builtIn": True},
    {"id": "vocal", "name": "Vocal", "bands": [-2.0, -2.0, -1.0, 0.0, 2.0, 3.5, 3.5, 2.0, 0.0, -1.0], "preamp": 0.0, "builtIn": True},
    {"id": "rock", "name": "Rock", "bands": [5.0, 4.0, 3.0, 1.0, -1.0, -1.0, 1.0, 3.0, 4.0, 4.5], "preamp": 0.0, "builtIn": True},
    {"id": "electronic", "name": "Electronic", "bands": [5.0, 4.5, 1.5, 0.0, -2.0, 1.5, 1.0, 1.5, 4.0, 5.0], "preamp": 0.0, "builtIn": True},
    {"id": "classical", "name": "Classical", "bands": [4.0, 3.0, 2.5, 2.0, -1.0, -1.0, 0.0, 2.0, 3.0, 3.5], "preamp": 0.0, "builtIn": True},
)

EQ_STATE_FILE = CONFIG_DIR / "equalizer.json"
ASOUND_CONF = Path("/etc/asound.conf")
PLUGIN_SEARCH_ROOTS = (Path("/usr/lib"), Path("/lib"))

_lock = threading.Lock()
_state: dict[str, Any] | None = None


def _round_half(val: float) -> float:
    return round(val * 2.0) / 2.0


def clamp_band(val: Any) -> float:
    try:
        f = float(val)
    except (TypeError, ValueError):
        return 0.0
    if not math.isfinite(f):
        return 0.0
    return _round_half(max(GAIN_MIN, min(GAIN_MAX, f)))


def clamp_preamp(val: Any) -> float:
    try:
        f = float(val)
    except (TypeError, ValueError):
        return 0.0
    if not math.isfinite(f):
        return 0.0
    return _round_half(max(PREAMP_MIN, min(PREAMP_MAX, f)))


def sanitize_name(name: Any) -> str:
    text = str(name or "")
    cleaned = "".join(ch for ch in text if ord(ch) >= 0x20).strip()
    return cleaned[:40]


def db_to_alsaequal_percent(gain_db: float) -> int:
    """Map dB gain (-48..+24 dB linear range in CAPS Eq10X2) to amixer 0..100 integer."""
    if abs(gain_db) < 1e-6:
        return 66
    clamped = max(-48.0, min(24.0, float(gain_db)))
    pct = int(round((clamped + 48.0) * 100.0 / 72.0))
    return max(0, min(100, pct))


def equalizer_supported() -> bool:
    """True when alsaequal plugin, amixer, and pitunes_equal ALSA config are installed."""
    if not shutil.which("amixer"):
        return False
    try:
        if not ASOUND_CONF.is_file() or f"ctl.{ALSA_CTL_DEVICE}" not in ASOUND_CONF.read_text(encoding="utf-8", errors="replace"):
            return False
    except OSError:
        return False
    for root in PLUGIN_SEARCH_ROOTS:
        if any(root.glob("**/alsa-lib/libasound_module_pcm_equal.so")):
            return True
    return False


def _default_state() -> dict[str, Any]:
    return {
        "enabled": False,
        "preamp": 0.0,
        "bands": [0.0] * BAND_COUNT,
        "presetId": "flat",
        "custom": [],
    }


def _find_preset(state: dict[str, Any], preset_id: str) -> dict[str, Any] | None:
    for p in BUILT_IN_PRESETS:
        if p["id"] == preset_id:
            return p
    for p in state.get("custom", []):
        if p.get("id") == preset_id:
            return p
    return None


def _match_preset_id(state: dict[str, Any]) -> str:
    bands = state["bands"]
    preamp = state["preamp"]
    for group in (BUILT_IN_PRESETS, state.get("custom", [])):
        for p in group:
            if abs(float(p.get("preamp", 0.0)) - preamp) < 0.01 and all(
                abs(float(a) - float(b)) < 0.01 for a, b in zip(p.get("bands", []), bands)
            ):
                return str(p["id"])
    return ""


def _normalize_state(raw: dict[str, Any]) -> dict[str, Any]:
    state = _default_state()
    state["enabled"] = bool(raw.get("enabled", False))
    state["preamp"] = clamp_preamp(raw.get("preamp", 0.0))
    raw_bands = raw.get("bands")
    if isinstance(raw_bands, list) and len(raw_bands) == BAND_COUNT:
        state["bands"] = [clamp_band(v) for v in raw_bands]
    custom_out: list[dict[str, Any]] = []
    seen_ids: set[str] = set()
    for item in raw.get("custom", []) if isinstance(raw.get("custom"), list) else []:
        if not isinstance(item, dict):
            continue
        cid = str(item.get("id") or "").strip()
        cname = sanitize_name(item.get("name"))
        cbands = item.get("bands")
        if not cid or not cname or cid in seen_ids or not isinstance(cbands, list) or len(cbands) != BAND_COUNT:
            continue
        seen_ids.add(cid)
        custom_out.append({
            "id": cid,
            "name": cname,
            "bands": [clamp_band(v) for v in cbands],
            "preamp": clamp_preamp(item.get("preamp", 0.0)),
            "builtIn": False,
        })
        if len(custom_out) >= MAX_CUSTOM_PRESETS:
            break
    state["custom"] = custom_out
    pid = str(raw.get("presetId") or "").strip()
    state["presetId"] = pid if pid and _find_preset(state, pid) else _match_preset_id(state)
    return state


def _load_state_unlocked() -> dict[str, Any]:
    global _state
    if _state is not None:
        return _state
    try:
        if EQ_STATE_FILE.is_file():
            data = json.loads(EQ_STATE_FILE.read_text(encoding="utf-8"))
            if isinstance(data, dict):
                _state = _normalize_state(data)
                return _state
    except (OSError, json.JSONDecodeError):
        pass
    _state = _default_state()
    return _state


def _save_state_unlocked(state: dict[str, Any]) -> None:
    EQ_STATE_FILE.parent.mkdir(parents=True, exist_ok=True)
    tmp_path: Path | None = None
    try:
        with tempfile.NamedTemporaryFile(
            mode="w", encoding="utf-8", dir=EQ_STATE_FILE.parent, prefix=".equalizer-", delete=False
        ) as handle:
            tmp_path = Path(handle.name)
            json.dump(state, handle, indent=2)
            handle.write("\n")
            handle.flush()
            os.fsync(handle.fileno())
        os.chmod(tmp_path, 0o644)
        tmp_path.replace(EQ_STATE_FILE)
    finally:
        if tmp_path is not None:
            tmp_path.unlink(missing_ok=True)


def _apply_alsa_bands(bands: list[float], preamp: float, enabled: bool) -> None:
    """Apply all 10 band values to alsaequal in real time (zero audio restart)."""
    # Auto-headroom prevents digital clipping on strong positive boosts.
    peak = max((b + preamp for b in bands), default=0.0)
    headroom = min(0.0, 6.0 - peak) if peak > 6.0 else 0.0
    for idx, control in enumerate(ALSA_BAND_CONTROLS):
        gain = (bands[idx] + preamp + headroom) if enabled else 0.0
        pct = db_to_alsaequal_percent(gain)
        subprocess.run(
            ["amixer", "-q", "-D", ALSA_CTL_DEVICE, "sset", control, str(pct)],
            check=False,
            capture_output=True,
            timeout=2,
            env={**os.environ, "LC_ALL": "C"},
        )


def _parse_mpd_outputs(lines: list[str]) -> list[dict[str, Any]]:
    outputs: list[dict[str, Any]] = []
    current: dict[str, Any] | None = None
    for line in lines:
        if ": " not in line:
            continue
        key, val = line.split(": ", 1)
        if key == "outputid":
            if current is not None:
                outputs.append(current)
            current = {"id": val.strip(), "name": "", "enabled": False}
        elif current is not None:
            if key == "outputname":
                current["name"] = val.strip()
            elif key == "outputenabled":
                current["enabled"] = val.strip() == "1"
    if current is not None:
        outputs.append(current)
    return outputs


def _switch_mpd_output(mpd_client: Any, enabled: bool) -> bool:
    """Switch between bit-direct ALSA default and PiTunes Equalizer without restarting MPD."""
    if mpd_client is None:
        return False
    try:
        outputs = _parse_mpd_outputs(mpd_client.command("outputs"))
    except Exception:
        return False
    direct = next((o for o in outputs if o["name"] == MPD_DIRECT_OUTPUT_NAME), None)
    equal = next((o for o in outputs if o["name"] == MPD_EQUAL_OUTPUT_NAME), None)
    if not direct or not equal:
        return False
    target = equal if enabled else direct
    other = direct if enabled else equal
    if target["enabled"] and not other["enabled"]:
        return True
    try:
        # Disable the current output BEFORE enabling the target so single-open
        # hardware ALSA devices (plughw:) never return EBUSY.
        if other["enabled"]:
            mpd_client.command(f"disableoutput {other['id']}")
        if not target["enabled"]:
            mpd_client.command(f"enableoutput {target['id']}")
        return True
    except Exception:
        # Best-effort recovery back to direct ALSA output on error.
        try:
            mpd_client.command(f"enableoutput {direct['id']}")
        except Exception:
            pass
        return False


def _payload(state: dict[str, Any], supported: bool, message: str = "") -> dict[str, Any]:
    if not supported:
        return {
            "ok": True,
            "supported": False,
            "platform": "appliance",
            "enabled": False,
            "preamp": 0.0,
            "bands": [0.0] * BAND_COUNT,
            "presetId": "flat",
            "custom": [],
            "message": message or "Real-time equalizer requires libasound2-plugin-equal; output stays bit-direct.",
        }
    return {
        "ok": True,
        "supported": True,
        "platform": "appliance",
        "enabled": bool(state["enabled"]),
        "preamp": float(state["preamp"]),
        "bands": [float(b) for b in state["bands"]],
        "presetId": str(state["presetId"]),
        "custom": list(state["custom"]),
        "message": message,
    }


def get_equalizer_payload() -> dict[str, Any]:
    supported = equalizer_supported()
    with _lock:
        state = _load_state_unlocked()
        return _payload(state, supported)


def apply_startup_equalizer(mpd_client: Any) -> None:
    """Re-apply saved EQ settings when pitunes-api starts."""
    if not equalizer_supported():
        return
    with _lock:
        state = _load_state_unlocked()
        _apply_alsa_bands(state["bands"], state["preamp"], state["enabled"])
        _switch_mpd_output(mpd_client, state["enabled"])


def update_equalizer(body: dict[str, Any], mpd_client: Any) -> dict[str, Any]:
    supported = equalizer_supported()
    with _lock:
        state = _load_state_unlocked()
        if not supported:
            return _payload(state, False)

        action = str(body.get("action") or "").strip()
        message = ""
        prev_enabled = bool(state["enabled"])

        if action == "reset":
            state["bands"] = [0.0] * BAND_COUNT
            state["preamp"] = 0.0
            state["presetId"] = "flat"
            message = "Equalizer reset to Flat."
        elif action == "apply_preset":
            pid = str(body.get("presetId") or "").strip()
            preset = _find_preset(state, pid)
            if not preset:
                raise ValueError("Equalizer preset not found.")
            state["bands"] = [clamp_band(v) for v in preset["bands"]]
            state["preamp"] = clamp_preamp(preset.get("preamp", 0.0))
            state["presetId"] = str(preset["id"])
            message = f'Applied preset "{preset["name"]}".'
        elif action == "save_preset":
            name = sanitize_name(body.get("name"))
            if not name:
                raise ValueError("Enter a preset name.")
            existing = next((p for p in state["custom"] if p["name"].lower() == name.lower()), None)
            if existing is None and len(state["custom"]) >= MAX_CUSTOM_PRESETS:
                raise ValueError("Maximum custom presets reached.")
            if existing is not None:
                existing["name"] = name
                existing["bands"] = list(state["bands"])
                existing["preamp"] = float(state["preamp"])
                saved = existing
            else:
                slug = re.sub(r"[^a-z0-9]+", "-", name.lower()).strip("-") or "preset"
                cid = f"custom-{slug}"
                suffix = 2
                existing_ids = {p["id"] for p in state["custom"]}
                while cid in existing_ids:
                    cid = f"custom-{slug}-{suffix}"
                    suffix += 1
                saved = {
                    "id": cid,
                    "name": name,
                    "bands": list(state["bands"]),
                    "preamp": float(state["preamp"]),
                    "builtIn": False,
                }
                state["custom"].append(saved)
            state["presetId"] = saved["id"]
            message = f'Saved preset "{saved["name"]}".'
        elif action == "delete_preset":
            cid = str(body.get("id") or "").strip()
            before = len(state["custom"])
            state["custom"] = [p for p in state["custom"] if p["id"] != cid]
            if len(state["custom"]) == before:
                raise ValueError("Custom preset not found.")
            if state["presetId"] == cid:
                state["presetId"] = _match_preset_id(state)
            message = "Custom preset deleted."
        else:
            if "enabled" in body:
                state["enabled"] = bool(body["enabled"])
            if isinstance(body.get("bands"), list):
                arr = body["bands"]
                for i in range(min(len(arr), BAND_COUNT)):
                    state["bands"][i] = clamp_band(arr[i])
                state["presetId"] = _match_preset_id(state)
            elif "bandIndex" in body and "gain" in body:
                idx = int(body["bandIndex"])
                if 0 <= idx < BAND_COUNT:
                    state["bands"][idx] = clamp_band(body["gain"])
                    state["presetId"] = _match_preset_id(state)
            elif "presetId" in body:
                preset = _find_preset(state, str(body["presetId"]))
                if preset:
                    state["bands"] = [clamp_band(v) for v in preset["bands"]]
                    state["preamp"] = clamp_preamp(preset.get("preamp", 0.0))
                    state["presetId"] = str(preset["id"])
            if "preamp" in body:
                state["preamp"] = clamp_preamp(body["preamp"])
                state["presetId"] = _match_preset_id(state)

        _apply_alsa_bands(state["bands"], state["preamp"], state["enabled"])
        if state["enabled"] != prev_enabled or state["enabled"]:
            _switch_mpd_output(mpd_client, state["enabled"])

        persist = bool(body.get("persist", True))
        if persist:
            _save_state_unlocked(state)
        return _payload(state, True, message)
