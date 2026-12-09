import hashlib
import os
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT / "backend") not in sys.path:
    sys.path.insert(0, str(ROOT / "backend"))


class NavidromeBackendTest(unittest.TestCase):
    def setUp(self):
        self.tmpdir = tempfile.TemporaryDirectory()
        self.env_patch = mock.patch.dict(
            os.environ,
            {
                "PITUNES_CONFIG_DIR": self.tmpdir.name,
                "PITUNES_CACHE_DIR": self.tmpdir.name,
                "PITUNES_LIBRARY_DB": str(Path(self.tmpdir.name) / "library.db"),
            },
        )
        self.env_patch.start()

        import library.db as db
        import library.queries as queries
        import library.scanner as scanner
        import navidrome

        db._db_path = None
        if getattr(db._local, "conn", None) is not None:
            db._local.conn.close()
            db._local.conn = None

        self.db = db
        self.queries = queries
        self.scanner = scanner
        self.navidrome = navidrome
        self.db.init_db()

    def tearDown(self):
        if getattr(self.db._local, "conn", None) is not None:
            self.db._local.conn.close()
            self.db._local.conn = None
        self.db._db_path = None
        self.env_patch.stop()
        self.tmpdir.cleanup()

    def _seed_local_album(self) -> int:
        conn = self.db.get_connection()
        cur = conn.execute("INSERT INTO artists(name, sort_name) VALUES ('Local Band', 'local band')")
        artist_id = int(cur.lastrowid)
        cur = conn.execute(
            """
            INSERT INTO albums(title, artist_id, album_artist_id, year, genre, rating, track_count, duration_sec, updated_at, source, remote_id)
            VALUES ('Local Record', ?, ?, 2020, 'Rock', 0, 1, 210.0, 1000, 'local', '')
            """,
            (artist_id, artist_id),
        )
        album_id = int(cur.lastrowid)
        conn.execute(
            """
            INSERT INTO tracks(album_id, file_path, title, artist, composer, track_number, disc_number, duration_sec, rating, mtime, file_size, source, remote_id)
            VALUES (?, 'Local Band/Local Record/01.flac', 'Local Song', 'Local Band', '', 1, 1, 210.0, 0, 1000, 1024, 'local', '')
            """,
            (album_id,),
        )
        conn.commit()
        return album_id

    def test_subsonic_auth_params_use_salted_md5(self):
        params = self.navidrome._auth_params("alice", "s3cr3t")
        self.assertEqual(params["u"], "alice")
        self.assertEqual(params["v"], "1.16.1")
        self.assertEqual(params["c"], "PiTunes")
        self.assertEqual(params["f"], "json")
        expected_token = hashlib.md5(("s3cr3t" + params["s"]).encode("utf-8")).hexdigest()
        self.assertEqual(params["t"], expected_token)

    def test_unified_sync_source_switching_and_disconnect_preserve_local_ids(self):
        local_id = self._seed_local_album()

        def fake_subsonic(base_url, username, password, endpoint, extra=None, timeout=15):
            if endpoint == "ping":
                return {"status": "ok", "serverVersion": "0.53.0", "type": "navidrome"}
            if endpoint == "getAlbumList2":
                offset = int((extra or {}).get("offset", 0))
                if offset > 0:
                    return {"status": "ok", "albumList2": {"album": []}}
                return {
                    "status": "ok",
                    "albumList2": {
                        "album": [
                            {"id": "nav-alb-1", "name": "Remote Horizon", "artist": "Synth Artist", "year": 2024, "coverArt": "al-1"}
                        ]
                    },
                }
            if endpoint == "getAlbum":
                return {
                    "status": "ok",
                    "album": {
                        "id": "nav-alb-1",
                        "name": "Remote Horizon",
                        "artist": "Synth Artist",
                        "year": 2024,
                        "genre": "Electronic",
                        "coverArt": "al-1",
                        "song": [
                            {"id": "nav-trk-1", "title": "Night Drive", "artist": "Synth Artist", "track": 1, "duration": 245, "size": 5000000}
                        ],
                    },
                }
            raise AssertionError(f"Unexpected endpoint {endpoint}")

        with mock.patch.object(self.navidrome, "subsonic_request", side_effect=fake_subsonic):
            st = self.navidrome.connect_server(
                "http://127.0.0.1:4533/", "alice", "secret-pass", source_mode="all", blocking_sync=True
            )

        self.assertTrue(st["configured"])
        self.assertTrue(st["connected"])
        self.assertTrue(st["hasPassword"])
        self.assertNotIn("password", st)
        self.assertEqual(st["albumCount"], 1)
        self.assertEqual(st["trackCount"], 1)

        # Unified view includes both local and Navidrome albums
        unified = self.queries.list_albums(0, 50)
        self.assertEqual(unified["total"], 2)
        titles = {a["title"] for a in unified["albums"]}
        self.assertEqual(titles, {"Local Record", "Remote Horizon"})

        # Local-only view
        self.navidrome.set_source_mode("local")
        local_only = self.queries.list_albums(0, 50)
        self.assertEqual(local_only["total"], 1)
        self.assertEqual(local_only["albums"][0]["id"], str(local_id))
        self.assertEqual(local_only["albums"][0]["source"], "local")

        # Navidrome-only view
        self.navidrome.set_source_mode("navidrome")
        nav_only = self.queries.list_albums(0, 50)
        self.assertEqual(nav_only["total"], 1)
        self.assertEqual(nav_only["albums"][0]["title"], "Remote Horizon")
        self.assertEqual(nav_only["albums"][0]["source"], "navidrome")

        # Disconnect removes only Navidrome items and preserves local album ID
        disc = self.navidrome.disconnect_server()
        self.assertFalse(disc["configured"])
        self.assertEqual(disc["albumCount"], 0)
        self.assertEqual(disc["sourceMode"], "all")

        after = self.queries.list_albums(0, 50)
        self.assertEqual(after["total"], 1)
        self.assertEqual(after["albums"][0]["id"], str(local_id))

    def test_multi_singer_soundtrack_merges_into_single_album_preserving_track_singers(self):
        def fake_subsonic(base_url, username, password, endpoint, extra=None, timeout=15):
            if endpoint == "ping":
                return {"status": "ok", "serverVersion": "0.53.0", "type": "navidrome"}
            if endpoint == "getAlbumList2":
                offset = int((extra or {}).get("offset", 0))
                if offset > 0:
                    return {"status": "ok", "albumList2": {"album": []}}
                return {
                    "status": "ok",
                    "albumList2": {
                        "album": [
                            {"id": "nav-1", "name": "Uyirodu Uyiraga", "artist": "Nandini Srikar", "year": 1998, "coverArt": "c-1"},
                            {"id": "nav-2", "name": "Uyirodu Uyiraga", "artist": "Hariharan", "year": 1998, "coverArt": "c-2"},
                        ]
                    },
                }
            if endpoint == "getAlbum":
                aid = (extra or {}).get("id")
                if aid == "nav-1":
                    return {
                        "status": "ok",
                        "album": {
                            "id": "nav-1", "name": "Uyirodu Uyiraga", "artist": "Nandini Srikar", "year": 1998, "coverArt": "c-1",
                            "song": [{"id": "s-1", "title": "Song One", "artist": "Nandini Srikar", "track": 1, "duration": 240}],
                        },
                    }
                return {
                    "status": "ok",
                    "album": {
                        "id": "nav-2", "name": "Uyirodu Uyiraga", "artist": "Hariharan", "year": 1998, "coverArt": "c-2",
                        "song": [{"id": "s-2", "title": "Song Two", "artist": "Hariharan", "track": 2, "duration": 260}],
                    },
                }
            raise AssertionError(f"Unexpected endpoint {endpoint}")

        with mock.patch.object(self.navidrome, "subsonic_request", side_effect=fake_subsonic):
            st = self.navidrome.connect_server(
                "http://127.0.0.1:4533/", "alice", "secret-pass", source_mode="navidrome", blocking_sync=True
            )

        self.assertEqual(st["albumCount"], 1)
        self.assertEqual(st["trackCount"], 2)
        albums = self.queries.list_albums(0, 50)
        self.assertEqual(albums["total"], 1)
        self.assertEqual(albums["albums"][0]["title"], "Uyirodu Uyiraga")
        self.assertEqual(albums["albums"][0]["artist"], "Various Artists")
        tracks = self.queries.album_tracks(int(albums["albums"][0]["id"]))["tracks"]
        self.assertEqual([t["artist"] for t in tracks], ["Nandini Srikar", "Hariharan"])

    def test_mpd_add_uri_resolves_navidrome_tracks_to_loopback_proxy(self):
        import playback

        sent = []
        with mock.patch.object(playback.mpd, "command", side_effect=lambda cmd: sent.append(cmd)):
            added = playback.mpd_add_uri("navidrome:song-42", listen_port=8080)
        self.assertEqual(added, "http://127.0.0.1:8080/api/navidrome/stream?id=song-42")
        self.assertEqual(sent, ['add "http://127.0.0.1:8080/api/navidrome/stream?id=song-42"'])


if __name__ == "__main__":
    unittest.main()
