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
        import library.userdata as userdata
        import navidrome

        db._db_path = None
        if getattr(db._local, "conn", None) is not None:
            db._local.conn.close()
            db._local.conn = None
        self._orig_userdata_file = userdata._USERDATA_FILE
        userdata._USERDATA_FILE = Path(self.tmpdir.name) / "userdata.json"

        self.db = db
        self.queries = queries
        self.scanner = scanner
        self.userdata = userdata
        self.navidrome = navidrome
        self.db.init_db()

    def tearDown(self):
        self.userdata._USERDATA_FILE = self._orig_userdata_file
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
            if endpoint == "getStarred2":
                return {"status": "ok", "starred2": {}}
            if endpoint == "getPlaylists":
                return {"status": "ok", "playlists": {}}
            if endpoint == "getInternetRadioStations":
                return {"status": "ok", "internetRadioStations": {}}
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
            if endpoint == "getStarred2":
                return {"status": "ok", "starred2": {}}
            if endpoint == "getPlaylists":
                return {"status": "ok", "playlists": {}}
            if endpoint == "getInternetRadioStations":
                return {"status": "ok", "internetRadioStations": {}}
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

    def test_syncs_navidrome_favourites_playlists_and_radio_preserving_local_userdata(self):
        local_id = self._seed_local_album()
        self.userdata.set_favourite_album(str(local_id), True)
        self.userdata.set_favourite_track("Local Band/Local Record/01.flac", True)
        self.userdata.create_playlist("Local Mix", ["Local Band/Local Record/01.flac"])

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
                        "album": [{"id": "nav-alb-9", "name": "Starred Album", "artist": "Remote Artist", "year": 2023}]
                    },
                }
            if endpoint == "getAlbum":
                return {
                    "status": "ok",
                    "album": {
                        "id": "nav-alb-9", "name": "Starred Album", "artist": "Remote Artist", "year": 2023,
                        "song": [{"id": "nav-s-9", "title": "Starred Song", "artist": "Remote Artist", "track": 1, "duration": 200}],
                    },
                }
            if endpoint == "getStarred2":
                return {
                    "status": "ok",
                    "starred2": {
                        "album": [{"id": "nav-alb-9"}],
                        "song": [{"id": "nav-s-9"}],
                    },
                }
            if endpoint == "getPlaylists":
                return {"status": "ok", "playlists": {"playlist": [{"id": "pl-7", "name": "Road Trip"}]}}
            if endpoint == "getPlaylist":
                return {"status": "ok", "playlist": {"id": "pl-7", "name": "Road Trip", "entry": [{"id": "nav-s-9"}]}}
            if endpoint == "getInternetRadioStations":
                return {
                    "status": "ok",
                    "internetRadioStations": {
                        "internetRadioStation": [
                            {"id": "rad-1", "name": "Navidrome Jazz FM", "streamUrl": "https://stream.example.test/nav-jazz", "homePageUrl": "https://example.test"}
                        ]
                    },
                }
            raise AssertionError(f"Unexpected endpoint {endpoint}")

        with mock.patch.object(self.navidrome, "subsonic_request", side_effect=fake_subsonic):
            self.navidrome.connect_server(
                "http://127.0.0.1:4533/", "alice", "secret", source_mode="all", blocking_sync=True
            )

        fav_albums = self.userdata.favourite_albums()
        fav_tracks = self.userdata.favourite_tracks()
        self.assertIn(str(local_id), fav_albums)
        self.assertEqual(len(fav_albums), 2)
        self.assertIn("Local Band/Local Record/01.flac", fav_tracks)
        self.assertIn("navidrome:nav-s-9", fav_tracks)

        playlists = self.userdata.list_playlists()
        pl_names = {p["name"] for p in playlists}
        self.assertEqual(pl_names, {"Local Mix", "Road Trip"})
        nav_pl = [p for p in playlists if p["id"] == "navidrome:pl-7"][0]
        self.assertEqual(nav_pl["trackIds"], ["navidrome:nav-s-9"])

        stations = self.userdata.list_radio_stations("all")
        self.assertTrue(any(s["id"] == "navidrome:rad-1" and s["name"] == "Navidrome Jazz FM" for s in stations))

        # Disconnect removes only Navidrome favourites, playlists, and radio stations
        self.navidrome.disconnect_server()
        self.assertEqual(self.userdata.favourite_albums(), {str(local_id)})
        self.assertEqual(self.userdata.favourite_tracks(), {"Local Band/Local Record/01.flac"})
        self.assertEqual({p["name"] for p in self.userdata.list_playlists()}, {"Local Mix"})
        self.assertFalse(any(s["id"] == "navidrome:rad-1" for s in self.userdata.list_radio_stations("all")))

    def test_sync_favourites_pulls_live_starred_tracks_and_upserts_missing_tracks(self):
        local_id = self._seed_local_album()
        self.userdata.set_favourite_track("Local Band/Local Record/01.flac", True)
        self.navidrome.save_config({
            "url": "http://127.0.0.1:4533",
            "username": "alice",
            "password": "secret",
            "source_mode": "all",
        })

        def fake_subsonic(base_url, username, password, endpoint, extra=None, timeout=15):
            if endpoint == "getStarred2":
                return {
                    "status": "ok",
                    "starred2": {
                        "album": [],
                        "song": [
                            {
                                "id": "en-kaadhal-thee",
                                "title": "En Kaadhal Thee",
                                "artist": "S.P.Balasubramaniam",
                                "album": "Irandaam Ulagam",
                                "albumId": "alb-irandaam",
                                "year": 2013,
                                "track": 5,
                                "duration": 303,
                                "coverArt": "al-irandaam",
                            }
                        ],
                    },
                }
            raise AssertionError(f"Unexpected endpoint {endpoint}")

        with mock.patch.object(self.navidrome, "subsonic_request", side_effect=fake_subsonic):
            synced = self.navidrome.sync_favourites(force=True)

        self.assertTrue(synced)
        favs = self.userdata.favourite_tracks()
        self.assertIn("Local Band/Local Record/01.flac", favs)
        self.assertIn("navidrome:en-kaadhal-thee", favs)
        starred = self.queries.list_starred_tracks(sorted(favs))["tracks"]
        titles = {t["title"] for t in starred}
        self.assertIn("En Kaadhal Thee", titles)
        self.assertEqual(len(starred), 2)

    def test_album_favourite_push_survives_memory_restart(self):
        self.navidrome.save_config({
            "url": "http://127.0.0.1:4533",
            "username": "alice",
            "password": "secret",
            "source_mode": "navidrome",
        })
        conn = self.db.get_connection()
        self.navidrome._save_album_id_map(conn, {"77": ["nav-a1", "nav-a2"]}, 1700000000)
        conn.commit()
        self.navidrome._db_album_to_nav_ids.clear()

        pushed = []

        def fake_subsonic(base_url, username, password, endpoint, extra=None, timeout=15):
            pushed.append((endpoint, dict(extra or {})))
            return {"status": "ok"}

        with mock.patch.object(self.navidrome, "subsonic_request", side_effect=fake_subsonic):
            self.navidrome.push_favourite(album_id="77", starred=True)
            self.navidrome._wait_for_pending_pushes(timeout=3.0)

        self.assertEqual(pushed, [("star", {"albumId": "nav-a1"}), ("star", {"albumId": "nav-a2"})])

    def test_mpd_add_uri_resolves_navidrome_tracks_to_loopback_proxy(self):
        import playback

        sent = []
        with mock.patch.object(playback.mpd, "command", side_effect=lambda cmd: sent.append(cmd)):
            added = playback.mpd_add_uri("navidrome:song-42", listen_port=8080)
        self.assertEqual(added, "http://127.0.0.1:8080/api/navidrome/stream?id=song-42")
        self.assertEqual(sent, ['add "http://127.0.0.1:8080/api/navidrome/stream?id=song-42"'])


if __name__ == "__main__":
    unittest.main()
