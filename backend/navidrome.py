import hashlib
import json
import os
import secrets
import threading
import time
from pathlib import Path
from typing import Any
from urllib.error import HTTPError, URLError
from urllib.parse import urlencode, urlparse
from urllib.request import Request, urlopen

try:
    from .library.db import get_connection, init_db
    from .library import userdata as lib_userdata
    from .shared import CONFIG_DIR
except ImportError:
    from library.db import get_connection, init_db
    from library import userdata as lib_userdata
    from shared import CONFIG_DIR

SUBSONIC_API_VERSION = "1.16.1"
SUBSONIC_CLIENT_NAME = "PiTunes"
MAX_ART_BYTES = 8 * 1024 * 1024
VALID_SOURCE_MODES = ("all", "local", "navidrome")


class NavidromeError(Exception):
    def __init__(self, message: str, status: int = 502):
        super().__init__(message)
        self.message = message
        self.status = status


_state_lock = threading.Lock()
_sync_lock = threading.Lock()
_fav_sync_lock = threading.Lock()
_runtime_state: dict[str, Any] = {
    "connected": False,
    "syncing": False,
    "lastSync": 0,
    "error": "",
    "serverVersion": "",
}
_sync_generation = 0
_db_album_to_nav_ids: dict[str, list[str]] = {}
_last_fav_sync_at = 0.0
_FAV_SYNC_TTL_SEC = 5.0
_pending_track_favs: dict[str, bool] = {}
_pending_album_favs: dict[str, bool] = {}
_pending_push_threads: set[threading.Thread] = set()
_ALBUM_ID_MAP_KEY = "navidrome_album_id_map"


def config_path() -> Path:
    base = Path(os.environ.get("PITUNES_CONFIG_DIR", str(CONFIG_DIR)))
    return base / "navidrome.json"


def normalize_server_url(raw_url: str) -> str:
    value = str(raw_url or "").strip().rstrip("/")
    if not value:
        return ""
    parsed = urlparse(value)
    if parsed.scheme not in ("http", "https") or not parsed.netloc:
        raise NavidromeError("Navidrome URL must start with http:// or https:// and include a host.", 400)
    return value


def normalize_source_mode(raw_mode: str) -> str:
    mode = str(raw_mode or "all").strip().lower()
    return mode if mode in VALID_SOURCE_MODES else "all"


def load_config() -> dict[str, Any]:
    path = config_path()
    try:
        if path.is_file():
            data = json.loads(path.read_text(encoding="utf-8"))
            if isinstance(data, dict):
                return {
                    "url": str(data.get("url") or "").strip().rstrip("/"),
                    "username": str(data.get("username") or "").strip(),
                    "password": str(data.get("password") or ""),
                    "source_mode": normalize_source_mode(data.get("source_mode") or "all"),
                }
    except Exception:
        pass
    return {"url": "", "username": "", "password": "", "source_mode": "all"}


def save_config(cfg: dict[str, Any]) -> None:
    path = config_path()
    path.parent.mkdir(parents=True, exist_ok=True)
    payload = {
        "url": str(cfg.get("url") or "").strip().rstrip("/"),
        "username": str(cfg.get("username") or "").strip(),
        "password": str(cfg.get("password") or ""),
        "source_mode": normalize_source_mode(cfg.get("source_mode") or "all"),
    }
    tmp = path.with_suffix(".json.tmp")
    tmp.write_text(json.dumps(payload, indent=2), encoding="utf-8")
    try:
        os.chmod(tmp, 0o600)
    except OSError:
        pass
    tmp.replace(path)
    try:
        os.chmod(path, 0o600)
    except OSError:
        pass


def get_source_mode() -> str:
    return load_config().get("source_mode", "all")


def set_source_mode(mode: str) -> dict[str, Any]:
    normalized = normalize_source_mode(mode)
    cfg = load_config()
    cfg["source_mode"] = normalized
    save_config(cfg)
    return get_status()


def _auth_params(username: str, password: str) -> dict[str, str]:
    salt = secrets.token_hex(6)
    token = hashlib.md5((password + salt).encode("utf-8")).hexdigest()
    return {
        "u": username,
        "t": token,
        "s": salt,
        "v": SUBSONIC_API_VERSION,
        "c": SUBSONIC_CLIENT_NAME,
        "f": "json",
    }


def _build_url(base_url: str, endpoint: str, username: str, password: str, extra: dict[str, Any] | None = None) -> str:
    params = _auth_params(username, password)
    if extra:
        for k, v in extra.items():
            if v is not None and v != "":
                params[str(k)] = str(v)
    return f"{base_url.rstrip('/')}/rest/{endpoint.lstrip('/')}?{urlencode(params)}"


def subsonic_request(
    base_url: str,
    username: str,
    password: str,
    endpoint: str,
    extra: dict[str, Any] | None = None,
    timeout: int = 15,
) -> dict[str, Any]:
    url = _build_url(base_url, endpoint, username, password, extra)
    req = Request(url, headers={"User-Agent": "PiTunes-Native/1.0", "Accept": "application/json"})
    try:
        with urlopen(req, timeout=timeout) as resp:
            raw = resp.read(16 * 1024 * 1024)
    except HTTPError as exc:
        raise NavidromeError(f"Navidrome server returned HTTP {exc.code}.", 502) from exc
    except URLError as exc:
        raise NavidromeError(f"Could not reach Navidrome server: {exc.reason}", 502) from exc
    except Exception as exc:
        raise NavidromeError(f"Navidrome request failed: {exc}", 502) from exc

    try:
        payload = json.loads(raw.decode("utf-8"))
    except Exception as exc:
        raise NavidromeError("Navidrome returned an invalid JSON response.", 502) from exc

    sub = payload.get("subsonic-response") if isinstance(payload, dict) else None
    if not isinstance(sub, dict):
        raise NavidromeError("Server did not return a valid Subsonic response.", 502)
    if sub.get("status") != "ok":
        err = sub.get("error") or {}
        msg = err.get("message") or "Navidrome authentication or API error."
        code = int(err.get("code") or 0)
        raise NavidromeError(str(msg), 401 if code == 40 else 502)
    return sub


def ping(base_url: str, username: str, password: str) -> dict[str, Any]:
    clean_url = normalize_server_url(base_url)
    if not clean_url:
        raise NavidromeError("Navidrome URL is required.", 400)
    if not username:
        raise NavidromeError("Username is required.", 400)
    if not password:
        raise NavidromeError("Password is required.", 400)
    sub = subsonic_request(clean_url, username, password, "ping", timeout=10)
    return {
        "ok": True,
        "serverVersion": str(sub.get("serverVersion") or sub.get("version") or ""),
        "type": str(sub.get("type") or "navidrome"),
    }


def build_stream_url(song_id: str) -> str:
    cfg = load_config()
    if not cfg["url"] or not cfg["username"] or not cfg["password"]:
        raise NavidromeError("Navidrome is not configured.", 503)
    clean_id = str(song_id or "").strip()
    if not clean_id:
        raise NavidromeError("Song ID is required.", 400)
    return _build_url(cfg["url"], "stream", cfg["username"], cfg["password"], {"id": clean_id})


def fetch_cover_art(cover_art_id: str, size: int = 420) -> tuple[bytes, str] | None:
    cfg = load_config()
    if not cfg["url"] or not cfg["username"] or not cfg["password"]:
        return None
    clean_id = str(cover_art_id or "").strip()
    if not clean_id:
        return None
    extra: dict[str, Any] = {"id": clean_id}
    if size and int(size) > 0:
        extra["size"] = str(int(size))
    url = _build_url(cfg["url"], "getCoverArt", cfg["username"], cfg["password"], extra)
    req = Request(url, headers={"User-Agent": "PiTunes-Native/1.0"})
    try:
        with urlopen(req, timeout=10) as resp:
            content_type = resp.headers.get("Content-Type", "image/jpeg").split(";")[0].strip().lower()
            data = resp.read(MAX_ART_BYTES + 1)
            if not data or len(data) > MAX_ART_BYTES or not content_type.startswith("image/"):
                return None
            return data, content_type
    except Exception:
        return None


def _get_or_create_artist(conn, name: str) -> int:
    clean = str(name or "").strip() or "Unknown Artist"
    row = conn.execute("SELECT id FROM artists WHERE name = ? COLLATE NOCASE", (clean,)).fetchone()
    if row:
        return int(row["id"])
    cur = conn.execute("INSERT INTO artists(name, sort_name) VALUES (?, ?)", (clean, clean.casefold()))
    return int(cur.lastrowid)


def _rebuild_search_fts(conn) -> None:
    conn.execute("DELETE FROM search_fts")
    conn.execute(
        """
        INSERT INTO search_fts(album_title, artist_name, track_title, album_id)
        SELECT a.title, COALESCE(ar.name, ''), COALESCE(t.title, ''), a.id
        FROM albums a
        LEFT JOIN artists ar ON ar.id = a.artist_id
        LEFT JOIN tracks t ON t.album_id = a.id
        """
    )


def _sync_worker(generation: int) -> None:
    cfg = load_config()
    if not cfg["url"] or not cfg["username"] or not cfg["password"]:
        with _state_lock:
            _runtime_state["syncing"] = False
            _runtime_state["connected"] = False
        return

    with _sync_lock:
        try:
            init_db()
            albums_remote: list[dict[str, Any]] = []
            offset = 0
            page_size = 500
            while True:
                if generation != _sync_generation:
                    return
                sub = subsonic_request(
                    cfg["url"],
                    cfg["username"],
                    cfg["password"],
                    "getAlbumList2",
                    {"type": "alphabeticalByName", "size": page_size, "offset": offset},
                    timeout=20,
                )
                batch = (sub.get("albumList2") or {}).get("album") or []
                if isinstance(batch, dict):
                    batch = [batch]
                if not batch:
                    break
                albums_remote.extend(batch)
                if len(batch) < page_size:
                    break
                offset += len(batch)

            now = int(time.time())
            conn = get_connection()
            seen_album_ids: set[str] = set()
            seen_track_files: set[str] = set()

            grouped: dict[str, dict[str, Any]] = {}
            group_order: list[str] = []

            for album_summary in albums_remote:
                if generation != _sync_generation:
                    return
                nav_album_id = str(album_summary.get("id") or "").strip()
                if not nav_album_id:
                    continue
                try:
                    detail_sub = subsonic_request(
                        cfg["url"],
                        cfg["username"],
                        cfg["password"],
                        "getAlbum",
                        {"id": nav_album_id},
                        timeout=15,
                    )
                    album_obj = detail_sub.get("album") or album_summary
                except Exception:
                    album_obj = album_summary

                songs = album_obj.get("song") or []
                if isinstance(songs, dict):
                    songs = [songs]
                if not songs:
                    continue

                title = str(album_obj.get("name") or album_obj.get("title") or "Unknown Album").strip()
                artist_name = str(album_obj.get("artist") or "Unknown Artist").strip()
                year_val = album_obj.get("year")
                try:
                    year = int(year_val) if year_val not in (None, "", 0, "0") else None
                except (TypeError, ValueError):
                    year = None
                genre = str(album_obj.get("genre") or "").strip()
                cover_art = str(album_obj.get("coverArt") or nav_album_id).strip()

                norm_title = title.casefold().strip()
                if norm_title and norm_title != "unknown album":
                    remote_key = f"grp:{norm_title}|{year or 0}"
                else:
                    remote_key = nav_album_id

                if remote_key not in grouped:
                    grouped[remote_key] = {
                        "remote_id": remote_key,
                        "title": title,
                        "artist": artist_name,
                        "artists": {artist_name.casefold()},
                        "nav_album_ids": [nav_album_id],
                        "year": year,
                        "genre": genre,
                        "cover_art": cover_art,
                        "songs": list(songs),
                    }
                    group_order.append(remote_key)
                else:
                    entry = grouped[remote_key]
                    entry["artists"].add(artist_name.casefold())
                    if nav_album_id not in entry["nav_album_ids"]:
                        entry["nav_album_ids"].append(nav_album_id)
                    if len(entry["artists"]) > 1:
                        entry["artist"] = "Various Artists"
                    if not entry["genre"] and genre:
                        entry["genre"] = genre
                    if not entry["cover_art"] and cover_art:
                        entry["cover_art"] = cover_art
                    entry["songs"].extend(songs)

            nav_album_to_db_id: dict[str, str] = {}
            new_db_to_nav_ids: dict[str, list[str]] = {}

            for remote_key in group_order:
                if generation != _sync_generation:
                    return
                entry = grouped[remote_key]
                title = entry["title"]
                artist_name = entry["artist"]
                year = entry["year"]
                genre = entry["genre"]
                cover_art = entry["cover_art"]
                songs = entry["songs"]
                art_path = f"navidrome:{cover_art}" if cover_art else ""
                seen_album_ids.add(remote_key)

                artist_id = _get_or_create_artist(conn, artist_name)
                existing_album = conn.execute(
                    "SELECT id FROM albums WHERE source = 'navidrome' AND remote_id = ?",
                    (remote_key,),
                ).fetchone()

                total_duration = 0.0
                for s in songs:
                    try:
                        total_duration += float(s.get("duration") or 0)
                    except (TypeError, ValueError):
                        pass

                if existing_album:
                    db_album_id = int(existing_album["id"])
                    conn.execute(
                        """
                        UPDATE albums
                        SET title = ?, artist_id = ?, album_artist_id = ?, year = ?, genre = ?,
                            track_count = ?, duration_sec = ?, art_path = ?, updated_at = ?
                        WHERE id = ?
                        """,
                        (title, artist_id, artist_id, year, genre, len(songs), total_duration, art_path, now, db_album_id),
                    )
                else:
                    cur = conn.execute(
                        """
                        INSERT INTO albums(
                            title, artist_id, album_artist_id, year, genre, rating,
                            track_count, duration_sec, art_path, art_mtime, updated_at, source, remote_id
                        ) VALUES (?, ?, ?, ?, ?, 0, ?, ?, ?, ?, ?, 'navidrome', ?)
                        """,
                        (title, artist_id, artist_id, year, genre, len(songs), total_duration, art_path, now, now, remote_key),
                    )
                    db_album_id = int(cur.lastrowid)

                for nid in entry["nav_album_ids"]:
                    nav_album_to_db_id[nid] = str(db_album_id)
                new_db_to_nav_ids[str(db_album_id)] = list(entry["nav_album_ids"])

                for idx, song in enumerate(songs, start=1):
                    nav_song_id = str(song.get("id") or "").strip()
                    if not nav_song_id:
                        continue
                    file_uri = f"navidrome:{nav_song_id}"
                    seen_track_files.add(file_uri)
                    track_title = str(song.get("title") or "Unknown Track").strip()
                    track_artist = str(song.get("artist") or artist_name).strip()
                    track_no = song.get("track")
                    try:
                        track_no = int(track_no) if track_no is not None else idx
                    except (TypeError, ValueError):
                        track_no = idx
                    disc_no = song.get("discNumber")
                    try:
                        disc_no = int(disc_no) if disc_no is not None else 1
                    except (TypeError, ValueError):
                        disc_no = 1
                    try:
                        duration = float(song.get("duration") or 0)
                    except (TypeError, ValueError):
                        duration = 0.0
                    try:
                        file_size = int(song.get("size") or 0)
                    except (TypeError, ValueError):
                        file_size = 0

                    conn.execute(
                        """
                        INSERT INTO tracks(
                            album_id, file_path, title, artist, composer, track_number, disc_number,
                            duration_sec, rating, mtime, file_size, source, remote_id
                        ) VALUES (?, ?, ?, ?, '', ?, ?, ?, 0, ?, ?, 'navidrome', ?)
                        ON CONFLICT(file_path) DO UPDATE SET
                            album_id = excluded.album_id,
                            title = excluded.title,
                            artist = excluded.artist,
                            track_number = excluded.track_number,
                            disc_number = excluded.disc_number,
                            duration_sec = excluded.duration_sec,
                            mtime = excluded.mtime,
                            file_size = excluded.file_size,
                            source = 'navidrome',
                            remote_id = excluded.remote_id
                        """,
                        (db_album_id, file_uri, track_title, track_artist, track_no, disc_no, duration, now, file_size, nav_song_id),
                    )

                conn.commit()

            # Remove stale Navidrome rows that no longer exist on the server
            existing_nav_tracks = conn.execute(
                "SELECT file_path FROM tracks WHERE source = 'navidrome'"
            ).fetchall()
            for row in existing_nav_tracks:
                if row["file_path"] not in seen_track_files:
                    conn.execute("DELETE FROM tracks WHERE file_path = ?", (row["file_path"],))

            existing_nav_albums = conn.execute(
                "SELECT id, remote_id FROM albums WHERE source = 'navidrome'"
            ).fetchall()
            for row in existing_nav_albums:
                if row["remote_id"] not in seen_album_ids:
                    conn.execute("DELETE FROM albums WHERE id = ?", (row["id"],))

            conn.execute(
                "DELETE FROM artists WHERE id NOT IN (SELECT artist_id FROM albums WHERE artist_id IS NOT NULL)"
            )
            _rebuild_search_fts(conn)
            conn.execute(
                "INSERT OR REPLACE INTO app_settings(key, value, updated_at) VALUES ('library_revision', ?, ?)",
                (str(now), now),
            )
            _save_album_id_map(conn, new_db_to_nav_ids, now)
            conn.commit()

            with _state_lock:
                _db_album_to_nav_ids.clear()
                _db_album_to_nav_ids.update(new_db_to_nav_ids)

            # Sync favourites (getStarred2), playlists (getPlaylists/getPlaylist), and radio (getInternetRadioStations)
            fav_albums: set[str] = set()
            fav_tracks: set[str] = set()
            nav_playlists: list[dict[str, Any]] = []
            nav_stations: list[dict[str, Any]] = []
            try:
                star_sub = subsonic_request(cfg["url"], cfg["username"], cfg["password"], "getStarred2", timeout=15)
                starred = star_sub.get("starred2") or {}
                s_albums = starred.get("album") or []
                if isinstance(s_albums, dict):
                    s_albums = [s_albums]
                for item in s_albums:
                    nid = str(item.get("id") or "").strip()
                    if nid and nid in nav_album_to_db_id:
                        fav_albums.add(nav_album_to_db_id[nid])
                s_songs = starred.get("song") or []
                if isinstance(s_songs, dict):
                    s_songs = [s_songs]
                for item in s_songs:
                    sid = str(item.get("id") or "").strip()
                    if sid:
                        fav_tracks.add(f"navidrome:{sid}")
            except Exception:
                pass

            try:
                pl_sub = subsonic_request(cfg["url"], cfg["username"], cfg["password"], "getPlaylists", timeout=15)
                pls = (pl_sub.get("playlists") or {}).get("playlist") or []
                if isinstance(pls, dict):
                    pls = [pls]
                for pl in pls:
                    if generation != _sync_generation:
                        return
                    pid = str(pl.get("id") or "").strip()
                    pname = str(pl.get("name") or "").strip()
                    if not pid or not pname:
                        continue
                    try:
                        detail = subsonic_request(
                            cfg["url"], cfg["username"], cfg["password"], "getPlaylist", {"id": pid}, timeout=15
                        )
                    except Exception:
                        continue
                    entries = (detail.get("playlist") or {}).get("entry") or []
                    if isinstance(entries, dict):
                        entries = [entries]
                    track_ids = [f"navidrome:{str(e.get('id') or '').strip()}" for e in entries if str(e.get("id") or "").strip()]
                    nav_playlists.append({
                        "id": f"navidrome:{pid}",
                        "name": pname,
                        "trackIds": track_ids,
                        "source": "navidrome",
                    })
            except Exception:
                pass

            try:
                r_sub = subsonic_request(cfg["url"], cfg["username"], cfg["password"], "getInternetRadioStations", timeout=15)
                stations = (r_sub.get("internetRadioStations") or {}).get("internetRadioStation") or []
                if isinstance(stations, dict):
                    stations = [stations]
                for st in stations:
                    sid = str(st.get("id") or "").strip()
                    sname = str(st.get("name") or "").strip()
                    surl = str(st.get("streamUrl") or "").strip()
                    if not sid or not sname or not surl.startswith(("http://", "https://")):
                        continue
                    nav_stations.append({
                        "id": f"navidrome:{sid}",
                        "name": sname,
                        "url": surl,
                        "homepage": str(st.get("homePageUrl") or "").strip(),
                        "source": "navidrome",
                    })
            except Exception:
                pass

            try:
                lib_userdata.sync_navidrome_userdata(
                    fav_albums=fav_albums,
                    fav_tracks=fav_tracks,
                    nav_album_ids=set(new_db_to_nav_ids.keys()),
                    playlists=nav_playlists,
                    radio_stations=nav_stations,
                )
            except Exception:
                pass

            with _state_lock:
                _runtime_state["connected"] = True
                _runtime_state["syncing"] = False
                _runtime_state["lastSync"] = now
                _runtime_state["error"] = ""
        except Exception as exc:
            msg = exc.message if isinstance(exc, NavidromeError) else str(exc)
            with _state_lock:
                _runtime_state["syncing"] = False
                _runtime_state["error"] = msg


def start_sync(blocking: bool = False) -> dict[str, Any]:
    global _sync_generation
    cfg = load_config()
    if not cfg["url"] or not cfg["username"] or not cfg["password"]:
        raise NavidromeError("Navidrome is not configured.", 400)
    with _state_lock:
        _sync_generation += 1
        gen = _sync_generation
        _runtime_state["syncing"] = True
        _runtime_state["error"] = ""
    if blocking:
        _sync_worker(gen)
    else:
        thread = threading.Thread(target=_sync_worker, args=(gen,), daemon=True, name="pitunes-navidrome-sync")
        thread.start()
    return get_status()


def connect_server(url: str, username: str, password: str = "", source_mode: str | None = None, blocking_sync: bool = False) -> dict[str, Any]:
    cfg = load_config()
    clean_url = normalize_server_url(url)
    clean_user = str(username or "").strip()
    effective_password = password if password else (cfg["password"] if cfg["url"] == clean_url and cfg["username"] == clean_user else "")
    info = ping(clean_url, clean_user, effective_password)
    cfg["url"] = clean_url
    cfg["username"] = clean_user
    cfg["password"] = effective_password
    if source_mode is not None:
        cfg["source_mode"] = normalize_source_mode(source_mode)
    save_config(cfg)
    with _state_lock:
        _runtime_state["connected"] = True
        _runtime_state["serverVersion"] = info.get("serverVersion", "")
        _runtime_state["error"] = ""
    start_sync(blocking=blocking_sync)
    status = get_status()
    status["message"] = "Connected to Navidrome. Syncing library…" if not blocking_sync else "Connected to Navidrome."
    return status


def disconnect_server() -> dict[str, Any]:
    global _sync_generation
    with _state_lock:
        _sync_generation += 1
        _runtime_state["connected"] = False
        _runtime_state["syncing"] = False
        _runtime_state["error"] = ""
        _runtime_state["lastSync"] = 0
        _runtime_state["serverVersion"] = ""

    cfg = load_config()
    cfg["url"] = ""
    cfg["username"] = ""
    cfg["password"] = ""
    if cfg.get("source_mode") == "navidrome":
        cfg["source_mode"] = "all"
    save_config(cfg)

    with _sync_lock:
        init_db()
        conn = get_connection()
        nav_ids = {str(r["id"]) for r in conn.execute("SELECT id FROM albums WHERE source = 'navidrome'").fetchall()}
        conn.execute("DELETE FROM tracks WHERE source = 'navidrome'")
        conn.execute("DELETE FROM albums WHERE source = 'navidrome'")
        conn.execute(
            "DELETE FROM artists WHERE id NOT IN (SELECT artist_id FROM albums WHERE artist_id IS NOT NULL)"
        )
        _rebuild_search_fts(conn)
        now = int(time.time())
        conn.execute(
            "INSERT OR REPLACE INTO app_settings(key, value, updated_at) VALUES ('library_revision', ?, ?)",
            (str(now), now),
        )
        conn.execute("DELETE FROM app_settings WHERE key = ?", (_ALBUM_ID_MAP_KEY,))
        conn.commit()
        with _state_lock:
            _db_album_to_nav_ids.clear()
            _pending_track_favs.clear()
            _pending_album_favs.clear()
        try:
            lib_userdata.sync_navidrome_userdata(set(), set(), nav_ids, [], [])
        except Exception:
            pass

    status = get_status()
    status["message"] = "Disconnected from Navidrome."
    return status


def get_status() -> dict[str, Any]:
    cfg = load_config()
    configured = bool(cfg["url"] and cfg["username"] and cfg["password"])
    album_cnt = 0
    track_cnt = 0
    try:
        init_db()
        conn = get_connection()
        album_cnt = int(conn.execute("SELECT COUNT(*) AS c FROM albums WHERE source = 'navidrome'").fetchone()["c"])
        track_cnt = int(conn.execute("SELECT COUNT(*) AS c FROM tracks WHERE source = 'navidrome'").fetchone()["c"])
    except Exception:
        pass
    with _state_lock:
        state = dict(_runtime_state)
    return {
        "ok": True,
        "configured": configured,
        "connected": bool(configured and (state["connected"] or album_cnt > 0)),
        "syncing": bool(state["syncing"]),
        "url": cfg["url"],
        "username": cfg["username"],
        "hasPassword": bool(cfg["password"]),
        "sourceMode": cfg["source_mode"],
        "albumCount": album_cnt,
        "trackCount": track_cnt,
        "lastSync": int(state["lastSync"] or 0),
        "serverVersion": state.get("serverVersion", ""),
        "error": state.get("error", ""),
    }


def _save_album_id_map(conn, mapping: dict[str, list[str]], now: int | None = None) -> None:
    ts = int(now if now is not None else time.time())
    try:
        conn.execute(
            "INSERT OR REPLACE INTO app_settings(key, value, updated_at) VALUES (?, ?, ?)",
            (_ALBUM_ID_MAP_KEY, json.dumps(mapping, separators=(",", ":")), ts),
        )
    except Exception:
        pass


def _load_album_id_map(conn=None) -> dict[str, list[str]]:
    with _state_lock:
        if _db_album_to_nav_ids:
            return {k: list(v) for k, v in _db_album_to_nav_ids.items()}
    try:
        init_db()
        db = conn or get_connection()
        row = db.execute("SELECT value FROM app_settings WHERE key = ?", (_ALBUM_ID_MAP_KEY,)).fetchone()
        if row and row["value"]:
            parsed = json.loads(row["value"])
            if isinstance(parsed, dict):
                cleaned = {
                    str(k): [str(x) for x in v if str(x).strip()]
                    for k, v in parsed.items()
                    if isinstance(v, list)
                }
                with _state_lock:
                    if not _db_album_to_nav_ids:
                        _db_album_to_nav_ids.update(cleaned)
                return cleaned
    except Exception:
        pass
    return {}


def _resolve_nav_album_ids(album_id: str, cfg: dict[str, Any]) -> list[str]:
    db_id = str(album_id or "").strip()
    if not db_id:
        return []
    mapping = _load_album_id_map()
    nav_ids = list(mapping.get(db_id) or [])
    if nav_ids:
        return nav_ids
    try:
        init_db()
        conn = get_connection()
        row = conn.execute(
            "SELECT remote_id FROM albums WHERE id = ? AND source = 'navidrome'",
            (int(db_id) if db_id.isdigit() else db_id,),
        ).fetchone()
        if not row:
            return []
        remote_id = str(row["remote_id"] or "").strip()
        if remote_id and not remote_id.startswith("grp:"):
            return [remote_id]
        tr = conn.execute(
            "SELECT file_path FROM tracks WHERE album_id = ? AND source = 'navidrome' LIMIT 1",
            (int(db_id) if db_id.isdigit() else db_id,),
        ).fetchone()
        if tr and str(tr["file_path"]).startswith("navidrome:"):
            song_id = str(tr["file_path"])[len("navidrome:"):].strip()
            if song_id:
                sub = subsonic_request(cfg["url"], cfg["username"], cfg["password"], "getSong", {"id": song_id}, timeout=8)
                aid = str((sub.get("song") or {}).get("albumId") or "").strip()
                if aid:
                    return [aid]
    except Exception:
        pass
    return []


def _wait_for_pending_pushes(timeout: float = 4.0) -> None:
    deadline = time.monotonic() + max(0.1, timeout)
    while True:
        with _state_lock:
            threads = [t for t in _pending_push_threads if t.is_alive()]
        if not threads:
            return
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            return
        threads[0].join(timeout=min(0.25, remaining))


def _ensure_starred_songs_in_db(conn, songs: list[dict[str, Any]], now: int) -> None:
    if not songs:
        return
    uris = [f"navidrome:{str(s.get('id') or '').strip()}" for s in songs if str(s.get("id") or "").strip()]
    if not uris:
        return
    existing: set[str] = set()
    for start in range(0, len(uris), 500):
        chunk = uris[start:start + 500]
        placeholders = ",".join("?" for _ in chunk)
        for row in conn.execute(
            f"SELECT file_path FROM tracks WHERE file_path IN ({placeholders})",
            chunk,
        ).fetchall():
            existing.add(str(row["file_path"]))
    missing = [s for s in songs if str(s.get("id") or "").strip() and f"navidrome:{str(s.get('id') or '').strip()}" not in existing]
    if not missing:
        return
    db_map = _load_album_id_map(conn)
    nav_to_db: dict[str, int] = {}
    for db_aid, nids in db_map.items():
        if str(db_aid).isdigit():
            for nid in nids:
                nav_to_db[str(nid)] = int(db_aid)
    changed = False
    for song in missing:
        nav_song_id = str(song.get("id") or "").strip()
        if not nav_song_id:
            continue
        nav_album_id = str(song.get("albumId") or song.get("parent") or "").strip()
        title = str(song.get("album") or song.get("title") or "Unknown Album").strip()
        artist = str(song.get("albumArtist") or song.get("artist") or "Unknown Artist").strip()
        year_val = song.get("year")
        try:
            year = int(year_val) if year_val not in (None, "", 0, "0") else None
        except (TypeError, ValueError):
            year = None
        genre = str(song.get("genre") or "").strip()
        cover_art = str(song.get("coverArt") or nav_album_id).strip()
        art_path = f"navidrome:{cover_art}" if cover_art else ""
        norm_title = title.casefold().strip()
        remote_key = f"grp:{norm_title}|{year or 0}" if (norm_title and norm_title != "unknown album") else (nav_album_id or f"song:{nav_song_id}")
        db_album_id = nav_to_db.get(nav_album_id)
        if not db_album_id:
            row = conn.execute(
                "SELECT id FROM albums WHERE source = 'navidrome' AND remote_id = ?",
                (remote_key,),
            ).fetchone()
            if row:
                db_album_id = int(row["id"])
            else:
                artist_id = _get_or_create_artist(conn, artist)
                cur = conn.execute(
                    """
                    INSERT INTO albums(
                        title, artist_id, album_artist_id, year, genre, rating,
                        track_count, duration_sec, art_path, art_mtime, updated_at, source, remote_id
                    ) VALUES (?, ?, ?, ?, ?, 0, 1, ?, ?, ?, ?, 'navidrome', ?)
                    """,
                    (title, artist_id, artist_id, year, genre, float(song.get("duration") or 0), art_path, now, now, remote_key),
                )
                db_album_id = int(cur.lastrowid)
            if nav_album_id:
                nav_to_db[nav_album_id] = db_album_id

        file_uri = f"navidrome:{nav_song_id}"
        track_title = str(song.get("title") or "Unknown Track").strip()
        track_artist = str(song.get("artist") or artist).strip()
        try:
            track_no = int(song.get("track")) if song.get("track") is not None else 1
        except (TypeError, ValueError):
            track_no = 1
        try:
            disc_no = int(song.get("discNumber")) if song.get("discNumber") is not None else 1
        except (TypeError, ValueError):
            disc_no = 1
        try:
            duration = float(song.get("duration") or 0)
        except (TypeError, ValueError):
            duration = 0.0
        try:
            file_size = int(song.get("size") or 0)
        except (TypeError, ValueError):
            file_size = 0
        conn.execute(
            """
            INSERT INTO tracks(
                album_id, file_path, title, artist, composer, track_number, disc_number,
                duration_sec, rating, mtime, file_size, source, remote_id
            ) VALUES (?, ?, ?, ?, '', ?, ?, ?, 0, ?, ?, 'navidrome', ?)
            ON CONFLICT(file_path) DO UPDATE SET
                album_id = excluded.album_id,
                title = excluded.title,
                artist = excluded.artist,
                track_number = excluded.track_number,
                disc_number = excluded.disc_number,
                duration_sec = excluded.duration_sec,
                mtime = excluded.mtime,
                file_size = excluded.file_size,
                source = 'navidrome',
                remote_id = excluded.remote_id
            """,
            (db_album_id, file_uri, track_title, track_artist, track_no, disc_no, duration, now, file_size, nav_song_id),
        )
        changed = True
    if changed:
        conn.commit()


def sync_favourites(force: bool = False) -> bool:
    """Pull live starred tracks/albums from Navidrome via getStarred2 without waiting for a full library sync."""
    global _last_fav_sync_at
    cfg = load_config()
    if not cfg["url"] or not cfg["username"] or not cfg["password"]:
        return False
    requested_at = time.monotonic()
    min_interval = 1.5 if force else _FAV_SYNC_TTL_SEC
    if _last_fav_sync_at and (requested_at - _last_fav_sync_at) < min_interval:
        return False
    _wait_for_pending_pushes(timeout=3.0)
    if not _fav_sync_lock.acquire(timeout=4.5):
        return False
    try:
        now_mono = time.monotonic()
        if _last_fav_sync_at >= requested_at:
            return True
        if _last_fav_sync_at and (now_mono - _last_fav_sync_at) < min_interval:
            return False
        try:
            star_sub = subsonic_request(cfg["url"], cfg["username"], cfg["password"], "getStarred2", timeout=4)
        except Exception:
            return False
        starred = star_sub.get("starred2") or {}
        s_albums = starred.get("album") or []
        if isinstance(s_albums, dict):
            s_albums = [s_albums]
        s_songs = starred.get("song") or []
        if isinstance(s_songs, dict):
            s_songs = [s_songs]

        init_db()
        conn = get_connection()
        now_ts = int(time.time())
        db_map = _load_album_id_map(conn)
        nav_album_to_db_id: dict[str, str] = {}
        for db_aid, nids in db_map.items():
            for nid in nids:
                nav_album_to_db_id[str(nid)] = str(db_aid)
        remote_to_db: dict[str, str] = {}
        all_nav_db_album_ids: set[str] = set()
        for row in conn.execute("SELECT id, remote_id FROM albums WHERE source = 'navidrome'").fetchall():
            db_aid = str(row["id"])
            all_nav_db_album_ids.add(db_aid)
            if row["remote_id"]:
                remote_to_db[str(row["remote_id"])] = db_aid

        fav_albums: set[str] = set()
        for item in s_albums:
            nid = str(item.get("id") or "").strip()
            db_aid = nav_album_to_db_id.get(nid)
            if not db_aid and nid:
                db_aid = remote_to_db.get(nid)
            if not db_aid:
                title = str(item.get("name") or item.get("title") or "").strip().casefold()
                year_val = item.get("year")
                try:
                    year = int(year_val) if year_val not in (None, "", 0, "0") else 0
                except (TypeError, ValueError):
                    year = 0
                if title and title != "unknown album":
                    db_aid = remote_to_db.get(f"grp:{title}|{year}")
            if db_aid:
                fav_albums.add(db_aid)

        fav_tracks: set[str] = set()
        for item in s_songs:
            sid = str(item.get("id") or "").strip()
            if sid:
                fav_tracks.add(f"navidrome:{sid}")

        try:
            _ensure_starred_songs_in_db(conn, s_songs, now_ts)
        except Exception:
            pass

        with _state_lock:
            for tid, want in _pending_track_favs.items():
                if want:
                    fav_tracks.add(tid)
                else:
                    fav_tracks.discard(tid)
            for aid, want in _pending_album_favs.items():
                if want:
                    fav_albums.add(aid)
                else:
                    fav_albums.discard(aid)

        try:
            lib_userdata.sync_navidrome_favourites(
                fav_albums=fav_albums,
                fav_tracks=fav_tracks,
                nav_album_ids=all_nav_db_album_ids,
            )
            _last_fav_sync_at = time.monotonic()
            return True
        except Exception:
            return False
    finally:
        _fav_sync_lock.release()


def _run_bg(fn) -> None:
    t: threading.Thread

    def wrapped() -> None:
        try:
            fn()
        finally:
            with _state_lock:
                _pending_push_threads.discard(t)

    t = threading.Thread(target=wrapped, daemon=True, name="pitunes-navidrome-push")
    with _state_lock:
        _pending_push_threads.add(t)
    t.start()


def push_favourite(album_id: str = "", track_id: str = "", starred: bool = True) -> None:
    global _last_fav_sync_at
    cfg = load_config()
    if not cfg["url"] or not cfg["username"] or not cfg["password"]:
        return
    endpoint = "star" if starred else "unstar"
    _last_fav_sync_at = 0.0
    if track_id and str(track_id).startswith("navidrome:"):
        full_tid = str(track_id).strip()
        song_id = full_tid[len("navidrome:"):].strip()
        if song_id:
            with _state_lock:
                _pending_track_favs[full_tid] = bool(starred)

            def _push_track() -> None:
                try:
                    _safe_push(cfg, endpoint, {"id": song_id})
                finally:
                    with _state_lock:
                        if _pending_track_favs.get(full_tid) == bool(starred):
                            _pending_track_favs.pop(full_tid, None)

            _run_bg(_push_track)
    elif album_id:
        aid = str(album_id).strip()
        with _state_lock:
            _pending_album_favs[aid] = bool(starred)

        def _push_albums() -> None:
            try:
                nav_ids = _resolve_nav_album_ids(aid, cfg)
                for nid in nav_ids:
                    _safe_push(cfg, endpoint, {"albumId": nid})
            finally:
                with _state_lock:
                    if _pending_album_favs.get(aid) == bool(starred):
                        _pending_album_favs.pop(aid, None)

        _run_bg(_push_albums)


def push_playlist_track(playlist_id: str, track_id: str) -> None:
    cfg = load_config()
    if not cfg["url"] or not cfg["username"] or not cfg["password"]:
        return
    if str(playlist_id).startswith("navidrome:") and str(track_id).startswith("navidrome:"):
        pid = str(playlist_id)[len("navidrome:"):].strip()
        sid = str(track_id)[len("navidrome:"):].strip()
        if pid and sid:
            _run_bg(lambda: _safe_push(cfg, "updatePlaylist", {"playlistId": pid, "songIdToAdd": sid}))


def push_radio_station(name: str, stream_url: str, homepage: str = "") -> None:
    cfg = load_config()
    if not cfg["url"] or not cfg["username"] or not cfg["password"]:
        return
    if name and stream_url.startswith(("http://", "https://")):
        _run_bg(lambda: _safe_push(cfg, "createInternetRadioStation", {
            "streamUrl": stream_url, "name": name, "homepageUrl": homepage or "",
        }))


def _safe_push(cfg: dict[str, Any], endpoint: str, params: dict[str, Any]) -> None:
    try:
        subsonic_request(cfg["url"], cfg["username"], cfg["password"], endpoint, params, timeout=10)
    except Exception:
        pass
