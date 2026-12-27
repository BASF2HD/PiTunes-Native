"""Read-only Google Drive, OneDrive, and SMB NAS music sources powered by rclone.

Follows NaviGlassPlayer's rclone source model:
- Stream directly by default via read-only rclone FUSE mount (zero local copy).
- Optional "Copy to local storage" mode via rclone copy with live progress.
- Never modifies or deletes remote files; configs are stored mode 0600.
"""
from __future__ import annotations

import base64
import hashlib
import json
import os
from pathlib import Path
import re
import secrets
import shutil
import subprocess
import tempfile
import threading
import time
from typing import Any, Callable
from urllib.error import HTTPError, URLError
from urllib.parse import urlencode
from urllib.request import Request, urlopen

from shared import CONFIG_DIR

MUSIC_EXTENSIONS = frozenset({
    "mp3", "m4a", "aac", "flac", "wav", "alac", "ogg", "opus",
    "wma", "aiff", "aif", "ape", "dsf", "dff", "ac3", "mka", "mpc", "mp4", "wv",
})
MUSIC_FILTERS = [arg for ext in sorted(MUSIC_EXTENSIONS) for arg in ("--include", f"*.{ext}")]
EXTRA_COPY_FILTERS = [
    "--include", "cover.*",
    "--include", "folder.jpg",
    "--include", "front.jpg",
    "--include", "*.lrc",
    "--include", "*.cue",
    "--include", "*.m3u",
    "--include", "*.m3u8",
]

PROVIDERS = {
    "drive": {
        "label": "Google Drive",
        "authorize": "https://accounts.google.com/o/oauth2/v2/auth",
        "token": "https://oauth2.googleapis.com/token",
        "scope": "https://www.googleapis.com/auth/drive.readonly",
    },
    "onedrive": {
        "label": "OneDrive",
        "authorize": "https://login.microsoftonline.com/common/oauth2/v2.0/authorize",
        "token": "https://login.microsoftonline.com/common/oauth2/v2.0/token",
        "scope": "Files.Read offline_access",
    },
}

SOURCES_CONFIG_DIR = CONFIG_DIR / "sources"
REMOTES_FILE = SOURCES_CONFIG_DIR / "remotes.json"
STORAGE_DIR = Path("/var/lib/pitunes/sources")

_ID_RE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9_-]{0,99}$")
_HOST_RE = re.compile(r"^[A-Za-z0-9._:\[\]-]{1,255}$")
_GOOGLE_CLIENT_RE = re.compile(r"^[a-z0-9_.-]+\.apps\.googleusercontent\.com$", re.I)
_MS_CLIENT_RE = re.compile(r"^[0-9a-f]{8}(?:-[0-9a-f]{4}){3}-[0-9a-f]{12}$", re.I)

_lock = threading.Lock()
_jobs: dict[str, dict[str, Any]] = {}
_mounts: dict[str, subprocess.Popen] = {}
_pending_oauth: dict[str, dict[str, Any]] = {}
_local_oauth: dict[str, dict[str, Any]] = {}


class CloudSourceError(Exception):
    def __init__(self, message: str, status: int = 400):
        super().__init__(message)
        self.message = message
        self.status = status


def _required(value: Any, label: str, max_len: int = 512, trim: bool = True) -> str:
    if not isinstance(value, str):
        raise CloudSourceError(f"Invalid {label}.", 400)
    if len(value) > max_len or any(ch in value for ch in ("\r", "\n", "\0")):
        raise CloudSourceError(f"Invalid {label}.", 400)
    cleaned = value.strip() if trim else value
    if not cleaned:
        raise CloudSourceError(f"Enter a valid {label}.", 400)
    return cleaned


def _identifier(value: Any) -> str:
    if not isinstance(value, str) or not _ID_RE.fullmatch(value):
        raise CloudSourceError("Invalid source identifier.", 400)
    return value


def _remote_path(value: Any = "") -> str:
    if value is None:
        return ""
    if not isinstance(value, str) or len(value) > 2048 or value.startswith("/") or any(ch in value for ch in ("\r", "\n", "\0")):
        raise CloudSourceError("Invalid remote folder path.", 400)
    parts = [p for p in value.split("/") if p]
    if ".." in parts:
        raise CloudSourceError("Invalid remote folder path.", 400)
    return "/".join(parts)


def is_music_file(name: str) -> bool:
    return "." in name and name.rsplit(".", 1)[1].lower() in MUSIC_EXTENSIONS


def rclone_binary() -> str:
    return shutil.which("rclone") or ""


def fuse_mount_available() -> bool:
    if not rclone_binary():
        return False
    return bool(shutil.which("fusermount3") or shutil.which("fusermount")) and Path("/dev/fuse").exists()


def _fuse_allow_other_enabled() -> bool:
    try:
        text = Path("/etc/fuse.conf").read_text(encoding="utf-8", errors="replace")
        return any(line.strip() == "user_allow_other" for line in text.splitlines())
    except OSError:
        return False


def _ensure_dirs() -> None:
    SOURCES_CONFIG_DIR.mkdir(parents=True, exist_ok=True)
    try:
        os.chmod(SOURCES_CONFIG_DIR, 0o700)
    except OSError:
        pass
    STORAGE_DIR.mkdir(parents=True, exist_ok=True)


def _atomic_write_text(path: Path, text: str, mode: int = 0o600) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp_path: Path | None = None
    try:
        with tempfile.NamedTemporaryFile(mode="w", encoding="utf-8", dir=path.parent, prefix=".tmp-", delete=False) as fh:
            tmp_path = Path(fh.name)
            fh.write(text)
            fh.flush()
            os.fsync(fh.fileno())
        os.chmod(tmp_path, mode)
        tmp_path.replace(path)
    finally:
        if tmp_path is not None:
            tmp_path.unlink(missing_ok=True)


def _read_remotes() -> dict[str, dict[str, Any]]:
    try:
        data = json.loads(REMOTES_FILE.read_text(encoding="utf-8"))
        return data if isinstance(data, dict) else {}
    except (OSError, json.JSONDecodeError):
        return {}


def _write_remotes(remotes: dict[str, dict[str, Any]]) -> None:
    _ensure_dirs()
    _atomic_write_text(REMOTES_FILE, json.dumps(remotes, indent=2, sort_keys=True) + "\n", mode=0o600)


def _update_remote(source_id: str, changes: dict[str, Any]) -> dict[str, Any]:
    with _lock:
        remotes = _read_remotes()
        merged = {**remotes.get(source_id, {}), **changes}
        remotes[source_id] = merged
        _write_remotes(remotes)
        return dict(merged)


def _config_path(entry: dict[str, Any]) -> Path:
    cid = _identifier(str(entry.get("configId") or entry["id"]))
    return SOURCES_CONFIG_DIR / f"{cid}.conf"


def _run_rclone(args: list[str], *, input_text: str | None = None, timeout: int = 120) -> str:
    binary = rclone_binary()
    if not binary:
        raise CloudSourceError("rclone is not installed on this device.", 503)
    try:
        proc = subprocess.run(
            [binary, *args],
            input=input_text,
            capture_output=True,
            text=True,
            timeout=timeout,
            check=False,
            env={**os.environ, "LC_ALL": "C"},
        )
    except subprocess.TimeoutExpired as exc:
        raise CloudSourceError("Cloud or NAS operation timed out. Check network connectivity.", 504) from exc
    except OSError as exc:
        raise CloudSourceError(f"Could not start rclone: {exc}", 503) from exc
    if proc.returncode != 0:
        detail = (proc.stderr or proc.stdout or "").strip().splitlines()
        last = detail[-1][:240] if detail else f"exit code {proc.returncode}"
        raise CloudSourceError(f"Source operation failed: {last}", 502)
    return proc.stdout


def _fetch_json(url: str, *, headers: dict[str, str] | None = None, form_data: dict[str, str] | None = None, timeout: int = 20) -> dict[str, Any]:
    data = urlencode(form_data).encode("utf-8") if form_data is not None else None
    req = Request(url, data=data, headers=headers or {}, method="POST" if data is not None else "GET")
    try:
        with urlopen(req, timeout=timeout) as resp:
            raw = resp.read().decode("utf-8", "replace")
            return json.loads(raw) if raw else {}
    except HTTPError as exc:
        raise CloudSourceError(f"Cloud provider rejected the request (HTTP {exc.code}).", 401 if exc.code == 401 else 502) from exc
    except (URLError, OSError, json.JSONDecodeError) as exc:
        raise CloudSourceError("Could not reach the cloud provider. Check internet connection.", 502) from exc


def _onedrive_account_key(drive_id: str) -> str:
    return hashlib.sha256(f"onedrive:{drive_id}".encode("utf-8")).hexdigest()


def _select_main_onedrive(access_token: str) -> tuple[str, str]:
    drive = _fetch_json(
        "https://graph.microsoft.com/v1.0/me/drive?$select=id,driveType",
        headers={"Authorization": f"Bearer {access_token}"},
    )
    drive_id = _required(drive.get("id"), "OneDrive identifier")
    drive_type = _required(drive.get("driveType"), "OneDrive type")
    return drive_id, drive_type


def _save_rclone_conf(source_id: str, config: dict[str, str]) -> Path:
    _ensure_dirs()
    lines = ["[music]"]
    for key, val in config.items():
        cleaned = _required(val, key, max_len=16384)
        lines.append(f"{key} = {cleaned}")
    path = SOURCES_CONFIG_DIR / f"{source_id}.conf"
    _atomic_write_text(path, "\n".join(lines) + "\n", mode=0o600)
    return path


def _count_local_audio(root: Path) -> int:
    if not root.is_dir():
        return 0
    count = 0
    for _, dirs, files in os.walk(root):
        dirs[:] = [d for d in dirs if not d.startswith(".")]
        count += sum(1 for name in files if is_music_file(name))
    return count


def _is_mounted(path: Path) -> bool:
    if not path.is_dir():
        return False
    try:
        if os.path.ismount(path):
            return True
    except OSError:
        pass
    if not shutil.which("findmnt"):
        return False
    try:
        proc = subprocess.run(["findmnt", "-n", "--target", str(path)], capture_output=True, text=True, check=False)
    except OSError:
        return False
    return proc.returncode == 0 and bool((proc.stdout or "").strip())


def unmount_remote(entry: dict[str, Any]) -> None:
    sid = str(entry.get("id") or "")
    with _lock:
        proc = _mounts.pop(sid, None)
    if proc is not None and proc.poll() is None:
        proc.terminate()
        try:
            proc.wait(timeout=4)
        except subprocess.TimeoutExpired:
            proc.kill()
    local_path = Path(str(entry.get("localPath") or ""))
    if local_path.is_dir():
        for cmd in (["fusermount3", "-u", str(local_path)], ["fusermount", "-u", str(local_path)], ["umount", str(local_path)]):
            if shutil.which(cmd[0]):
                res = subprocess.run(cmd, capture_output=True, text=True, timeout=5, check=False)
                if res.returncode == 0:
                    break


def mount_remote(entry: dict[str, Any], folder: str) -> None:
    binary = rclone_binary()
    if not binary:
        raise CloudSourceError("Cloud streaming component is unavailable on this device.", 503)
    unmount_remote(entry)
    local_path = Path(str(entry["localPath"]))
    local_path.mkdir(parents=True, exist_ok=True)
    args = [
        binary,
        "--config", str(_config_path(entry)),
        "mount", f"music:{folder}", str(local_path),
        "--read-only",
        "--vfs-cache-mode", "minimal",
        "--dir-cache-time", "5m",
        "--allow-non-empty",
    ]
    if _fuse_allow_other_enabled():
        args.append("--allow-other")
    proc = subprocess.Popen(args, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
    with _lock:
        _mounts[str(entry["id"])] = proc
    for _ in range(40):
        if proc.poll() is not None:
            err = (proc.stderr.read() if proc.stderr else "").strip().splitlines()
            detail = err[-1] if err else f"exit {proc.returncode}"
            with _lock:
                if _mounts.get(str(entry["id"])) is proc:
                    _mounts.pop(str(entry["id"]), None)
            raise CloudSourceError(f"Unable to stream remote folder ({detail}).", 502)
        if _is_mounted(local_path):
            return
        try:
            if any(local_path.iterdir()):
                return
        except OSError:
            pass
        time.sleep(0.25)


def _public_entry(entry: dict[str, Any], active_music_dir: str = "") -> dict[str, Any]:
    sid = str(entry.get("id") or "")
    local_path = str(entry.get("localPath") or "")
    with _lock:
        job = dict(_jobs.get(sid) or {})
        proc = _mounts.get(sid)
    mounted = bool((proc is not None and proc.poll() is None) or (local_path and _is_mounted(Path(local_path))))
    return {
        "id": sid,
        "name": str(entry.get("name") or sid),
        "provider": str(entry.get("provider") or ""),
        "folder": str(entry.get("folder") or "") if entry.get("folder") is not None else "",
        "hasFolder": entry.get("folder") is not None,
        "localPath": local_path,
        "status": str(job.get("status") or entry.get("status") or "ready"),
        "stage": str(job.get("stage") or ""),
        "mounted": mounted,
        "active": bool(active_music_dir and local_path and os.path.normpath(active_music_dir) == os.path.normpath(local_path)),
        "error": str(job.get("message") or entry.get("error") or ""),
    }


def list_sources(active_music_dir: str = "") -> dict[str, Any]:
    remotes = _read_remotes()
    entries = [
        _public_entry(entry, active_music_dir)
        for entry in remotes.values()
        if not entry.get("removed")
    ]
    entries.sort(key=lambda item: (item["provider"], item["name"].lower(), item["id"]))
    return {
        "ok": True,
        "rcloneAvailable": bool(rclone_binary()),
        "mountSupported": fuse_mount_available(),
        "localBrowserAuth": bool(rclone_binary()),
        "sources": entries,
    }


def _register_source(record: dict[str, Any], config: dict[str, str]) -> dict[str, Any]:
    account_key = record.get("accountKey")
    if account_key:
        remotes = _read_remotes()
        for existing in remotes.values():
            if not existing.get("removed") and existing.get("accountKey") == account_key:
                cid = str(existing.get("configId") or existing["id"])
                _save_rclone_conf(cid, config)
                return _update_remote(existing["id"], {"name": record.get("name") or existing["name"], "error": ""})
    source_id = secrets.token_hex(12)
    _save_rclone_conf(source_id, config)
    local_path = STORAGE_DIR / source_id
    local_path.mkdir(parents=True, exist_ok=True)
    return _update_remote(source_id, {
        **record,
        "id": source_id,
        "localPath": str(local_path),
        "status": "ready",
        "error": "",
    })


def connect_smb_nas(body: dict[str, Any]) -> dict[str, Any]:
    if not rclone_binary():
        raise CloudSourceError("Cloud streaming component is unavailable on this device.", 503)
    host = _required(body.get("host"), "NAS host or IP address", max_len=255)
    if not _HOST_RE.fullmatch(host):
        raise CloudSourceError("Enter a valid NAS hostname or IP address.", 400)
    user = _required(body.get("user"), "NAS username", max_len=128)
    password = _required(body.get("password"), "NAS password", max_len=512, trim=False)
    domain = str(body.get("domain") or "").strip()
    if domain and (len(domain) > 128 or any(ch in domain for ch in ("\r", "\n", "\0"))):
        raise CloudSourceError("Invalid NAS domain.", 400)
    name = str(body.get("name") or "").strip() or f"NAS ({host})"

    obscured = _run_rclone(["obscure", "-"], input_text=password + "\n", timeout=15).strip()
    config: dict[str, str] = {"type": "smb", "host": host, "user": user, "pass": obscured}
    if domain:
        config["domain"] = domain

    # Validate connection before persisting so bad credentials fail immediately.
    _ensure_dirs()
    probe_id = "probe-" + secrets.token_hex(6)
    probe_path = _save_rclone_conf(probe_id, config)
    try:
        _run_rclone(["--config", str(probe_path), "lsjson", "music:", "--dirs-only"], timeout=25)
    finally:
        probe_path.unlink(missing_ok=True)

    entry = _register_source({"name": name, "provider": "smb", "host": host}, config)
    return {"ok": True, "source": _public_entry(entry), "message": f'Connected to NAS "{name}".'}


def _finalize_oauth_token(provider: str, name: str, token_obj: dict[str, Any]) -> dict[str, Any]:
    config: dict[str, str] = {"type": provider, "token": json.dumps(token_obj, separators=(",", ":"))}
    record: dict[str, Any] = {"name": name, "provider": provider}
    if provider == "drive":
        config["scope"] = "drive.readonly"
    else:
        drive_id, drive_type = _select_main_onedrive(str(token_obj["access_token"]))
        config["drive_id"] = drive_id
        config["drive_type"] = drive_type
        config["access_scopes"] = PROVIDERS["onedrive"]["scope"]
        record["accountKey"] = _onedrive_account_key(drive_id)
        record["mainDriveVerified"] = True
    return _register_source(record, config)


def oauth_status(oauth_id: str) -> dict[str, Any]:
    oid = _identifier(oauth_id)
    with _lock:
        sess = _local_oauth.get(oid)
        if not sess:
            raise CloudSourceError("Unknown sign-in session.", 404)
        return {
            "ok": True,
            "id": oid,
            "status": sess["status"],
            "url": sess.get("url", ""),
            "sourceId": sess.get("sourceId", ""),
            "message": sess.get("error", ""),
        }


def cancel_oauth(oauth_id: str) -> dict[str, Any]:
    oid = _identifier(oauth_id)
    proc = None
    with _lock:
        sess = _local_oauth.get(oid)
        if not sess:
            raise CloudSourceError("Unknown sign-in session.", 404)
        sess["cancelled"] = True
        sess["status"] = "cancelled"
        proc = sess.get("proc")
    if proc is not None and proc.poll() is None:
        proc.terminate()
    return {"ok": True, "status": "cancelled"}


def start_oauth(body: dict[str, Any], host_origin: str = "") -> dict[str, Any]:
    provider = str(body.get("provider") or "").strip().lower()
    if provider not in PROVIDERS:
        raise CloudSourceError("Select Google Drive or OneDrive.", 400)
    mode = str(body.get("mode") or "local").strip().lower()
    name = str(body.get("name") or "").strip() or PROVIDERS[provider]["label"]

    if mode != "advanced":
        binary = rclone_binary()
        if not binary:
            raise CloudSourceError("Cloud streaming component is unavailable on this device.", 503)
        with _lock:
            if any(s.get("status") == "running" for s in _local_oauth.values()):
                raise CloudSourceError("Complete or cancel the current cloud sign-in first.", 409)
        _ensure_dirs()
        oid = secrets.token_hex(12)
        conf_path = SOURCES_CONFIG_DIR / f"oauth-{oid}.conf"
        env = dict(os.environ)
        if provider == "drive":
            env["RCLONE_DRIVE_SCOPE"] = "drive.readonly"
        else:
            env["RCLONE_ONEDRIVE_ACCESS_SCOPES"] = "Files.Read offline_access"
            env["RCLONE_ONEDRIVE_AUTH_URL"] = "https://login.microsoftonline.com/common/oauth2/v2.0/authorize?prompt=select_account"
        args = [binary, "--config", str(conf_path), "authorize", provider, "--auth-no-open-browser"]
        proc = subprocess.Popen(
            args, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, env=env
        )
        sess: dict[str, Any] = {
            "id": oid,
            "status": "running",
            "url": "",
            "sourceId": "",
            "error": "",
            "cancelled": False,
            "proc": proc,
        }
        with _lock:
            _local_oauth[oid] = sess

        def watch_oauth() -> None:
            recent = ""
            stdout_text = ""
            try:
                if proc.stderr is not None:
                    for line in proc.stderr:
                        recent = (recent + line)[-4096:]
                        m = re.search(r"http://127\.0\.0\.1:53682/auth\?state=[A-Za-z0-9_-]+", recent)
                        if m:
                            with _lock:
                                sess["url"] = m.group(0)
                stdout_text = proc.stdout.read() if proc.stdout is not None else ""
                code = proc.wait(timeout=600)
            except subprocess.TimeoutExpired:
                proc.kill()
                code = -1
            except Exception:
                code = -1

            try:
                with _lock:
                    cancelled = bool(sess.get("cancelled"))
                if cancelled or code != 0:
                    with _lock:
                        sess["status"] = "cancelled" if cancelled else "failed"
                        if not cancelled and not sess["error"]:
                            sess["error"] = "Cloud sign-in did not complete."
                    return
                token_obj = None
                for raw_line in stdout_text.splitlines():
                    line = raw_line.strip()
                    if not (line.startswith("{") and line.endswith("}")):
                        continue
                    try:
                        parsed = json.loads(line)
                    except json.JSONDecodeError:
                        continue
                    if isinstance(parsed, dict) and parsed.get("access_token"):
                        token_obj = parsed
                        break
                if not token_obj:
                    with _lock:
                        sess["status"] = "failed"
                        sess["error"] = "No authorization token was received from sign-in."
                    return
                entry = _finalize_oauth_token(provider, name, token_obj)
                with _lock:
                    sess["sourceId"] = entry["id"]
                    sess["status"] = "complete"
                    sess["url"] = ""
            except Exception as exc:
                msg = exc.message if isinstance(exc, CloudSourceError) else "Cloud sign-in failed."
                with _lock:
                    sess["status"] = "failed"
                    sess["error"] = msg
            finally:
                conf_path.unlink(missing_ok=True)
                with _lock:
                    sess["proc"] = None

        threading.Thread(target=watch_oauth, name=f"cloud-oauth-{oid[:8]}", daemon=True).start()
        return {"ok": True, "local": True, "id": oid, "message": "Complete sign-in in your browser…"}

    client_id = _required(body.get("clientId"), "application client ID")
    client_secret = _required(body.get("clientSecret"), "application client secret")
    if provider == "drive" and not _GOOGLE_CLIENT_RE.fullmatch(client_id):
        raise CloudSourceError("Enter a valid Google OAuth client ID (*.apps.googleusercontent.com).", 400)
    if provider == "onedrive" and not _MS_CLIENT_RE.fullmatch(client_id):
        raise CloudSourceError("Enter a valid Microsoft application (client) ID UUID.", 400)
    origin = str(body.get("redirectOrigin") or host_origin or "").strip().rstrip("/")
    if not origin.startswith(("http://", "https://")):
        raise CloudSourceError("Enter a valid server URL for the OAuth redirect.", 400)
    redirect_uri = f"{origin}/api/sources/oauth/callback"

    state = secrets.token_hex(24)
    verifier = base64.urlsafe_b64encode(secrets.token_bytes(36)).rstrip(b"=").decode("ascii")
    challenge = base64.urlsafe_b64encode(hashlib.sha256(verifier.encode("ascii")).digest()).rstrip(b"=").decode("ascii")
    now = time.time()
    with _lock:
        for k in [k for k, v in _pending_oauth.items() if v["expires"] < now]:
            _pending_oauth.pop(k, None)
        _pending_oauth[state] = {
            "provider": provider,
            "clientId": client_id,
            "clientSecret": client_secret,
            "redirectUri": redirect_uri,
            "verifier": verifier,
            "name": str(body.get("name") or "").strip() or PROVIDERS[provider]["label"],
            "expires": now + 600,
        }
    params: dict[str, str] = {
        "client_id": client_id,
        "redirect_uri": redirect_uri,
        "response_type": "code",
        "scope": PROVIDERS[provider]["scope"],
        "state": state,
        "code_challenge": challenge,
        "code_challenge_method": "S256",
    }
    if provider == "drive":
        params["access_type"] = "offline"
        params["prompt"] = "consent"
    else:
        params["prompt"] = "select_account"
    return {
        "ok": True,
        "url": PROVIDERS[provider]["authorize"] + "?" + urlencode(params),
        "redirect": redirect_uri,
    }


def finish_oauth_callback(query: dict[str, list[str]]) -> dict[str, Any]:
    state = (query.get("state") or [""])[0]
    if query.get("error"):
        raise CloudSourceError("Cloud authorization was cancelled.", 400)
    code = _required((query.get("code") or [""])[0], "authorization code", max_len=4096)
    with _lock:
        pending = _pending_oauth.pop(state, None)
    if not pending or pending["expires"] < time.time():
        raise CloudSourceError("Cloud authorization expired. Start sign-in again.", 403)

    provider = pending["provider"]
    creds = _fetch_json(
        PROVIDERS[provider]["token"],
        form_data={
            "client_id": pending["clientId"],
            "client_secret": pending["clientSecret"],
            "redirect_uri": pending["redirectUri"],
            "code": code,
            "code_verifier": pending["verifier"],
            "grant_type": "authorization_code",
        },
    )
    if not creds.get("refresh_token") or not creds.get("access_token"):
        raise CloudSourceError("Cloud provider did not grant persistent offline access.", 400)
    expiry = time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime(time.time() + int(creds.get("expires_in", 3600))))
    token_json = json.dumps({
        "access_token": creds["access_token"],
        "token_type": creds.get("token_type", "Bearer"),
        "refresh_token": creds["refresh_token"],
        "expiry": expiry,
    }, separators=(",", ":"))
    config = {
        "type": provider,
        "client_id": pending["clientId"],
        "client_secret": pending["clientSecret"],
        "token": token_json,
    }
    record: dict[str, Any] = {"name": pending["name"], "provider": provider}
    if provider == "drive":
        config["scope"] = "drive.readonly"
    else:
        drive_id, drive_type = _select_main_onedrive(str(creds["access_token"]))
        config["drive_id"] = drive_id
        config["drive_type"] = drive_type
        config["access_scopes"] = PROVIDERS["onedrive"]["scope"]
        record["accountKey"] = _onedrive_account_key(drive_id)
        record["mainDriveVerified"] = True
    entry = _register_source(record, config)
    return {"ok": True, "source": _public_entry(entry)}


def list_remote_contents(source_id: str, path: str = "") -> dict[str, Any]:
    sid = _identifier(source_id)
    folder = _remote_path(path)
    entry = _read_remotes().get(sid)
    if not entry or entry.get("removed"):
        raise CloudSourceError("Unknown music source.", 404)
    raw = _run_rclone([
        "--config", str(_config_path(entry)),
        "lsjson", f"music:{folder}",
        "--no-modtime", "--no-mimetype",
    ], timeout=60)
    try:
        items = json.loads(raw) if raw.strip() else []
    except json.JSONDecodeError as exc:
        raise CloudSourceError("Could not parse folder listing from source.", 502) from exc
    directories = sorted([str(i["Name"]) for i in items if isinstance(i, dict) and i.get("IsDir") and i.get("Name")], key=str.lower)
    music = [
        {"name": str(i["Name"]), "size": int(i.get("Size") or 0)}
        for i in items
        if isinstance(i, dict) and not i.get("IsDir") and i.get("Name") and is_music_file(str(i["Name"]))
    ]
    return {
        "ok": True,
        "id": sid,
        "path": folder,
        "directories": directories,
        "musicCount": len(music),
        "music": music[:50],
    }


def activate_source(
    body: dict[str, Any],
    *,
    on_ready: Callable[[Path], None] | None = None,
) -> dict[str, Any]:
    sid = _identifier(body.get("id"))
    folder = _remote_path(body.get("folder", ""))
    remotes = _read_remotes()
    entry = remotes.get(sid)
    if not entry or entry.get("removed"):
        raise CloudSourceError("Unknown music source.", 404)
    with _lock:
        if (_jobs.get(sid) or {}).get("status") == "running":
            raise CloudSourceError("This music source is already connecting.", 409)
        job: dict[str, Any] = {
            "status": "running",
            "stage": "mounting",
            "message": "",
        }
        _jobs[sid] = job

    entry = _update_remote(sid, {
        "folder": folder,
        "status": "running",
        "error": "",
    })

    def worker() -> None:
        local_path = Path(str(entry["localPath"]))
        try:
            job["stage"] = "mounting"
            mount_remote(entry, folder)
            job["stage"] = "indexing"
            if on_ready:
                on_ready(local_path)
            job["status"] = "complete"
            _update_remote(sid, {"status": "complete", "error": ""})
        except Exception as exc:
            msg = exc.message if isinstance(exc, CloudSourceError) else f"Source activation failed: {exc}"
            job["status"] = "failed"
            job["message"] = msg
            _update_remote(sid, {"status": "failed", "error": msg})

    threading.Thread(target=worker, name=f"cloud-source-{sid[:8]}", daemon=True).start()
    return {
        "ok": True,
        "id": sid,
        "status": "running",
        "message": "Connecting read-only cloud music stream…",
    }


def remove_source(body: dict[str, Any], *, active_music_dir: str = "", on_restore_local: Callable[[], None] | None = None) -> dict[str, Any]:
    sid = _identifier(body.get("id"))
    remotes = _read_remotes()
    entry = remotes.get(sid)
    if not entry:
        raise CloudSourceError("Unknown music source.", 404)
    with _lock:
        if (_jobs.get(sid) or {}).get("status") == "running":
            raise CloudSourceError("Wait for the current sync to finish before removing this source.", 409)
    unmount_remote(entry)
    local_path = str(entry.get("localPath") or "")
    was_active = bool(active_music_dir and local_path and os.path.normpath(active_music_dir) == os.path.normpath(local_path))
    _update_remote(sid, {"removed": True, "status": "removed"})
    try:
        _config_path(entry).unlink(missing_ok=True)
    except OSError:
        pass
    if was_active and on_restore_local:
        on_restore_local()
    return {"ok": True, "removed": True, "message": "Music source removed."}


def restore_active_mounts(active_music_dir: str) -> None:
    """Re-mount an active streaming source on pitunes-api startup."""
    if not active_music_dir or not fuse_mount_available():
        return
    norm_active = os.path.normpath(active_music_dir)
    for entry in _read_remotes().values():
        if entry.get("removed") or entry.get("folder") is None:
            continue
        local_path = str(entry.get("localPath") or "")
        if local_path and os.path.normpath(local_path) == norm_active:
            try:
                mount_remote(entry, str(entry.get("folder") or ""))
            except Exception as exc:
                print(f"Cloud source startup remount skipped ({entry.get('id')}): {exc}", flush=True)
            break
