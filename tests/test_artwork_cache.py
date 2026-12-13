import sqlite3
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import Mock, patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "backend"))
import server


class ArtworkCacheTest(unittest.TestCase):
    def test_navidrome_full_cover_is_reused_by_cache_only_requests(self):
        album = {"title": "Test album"}
        navidrome = Mock()
        navidrome.fetch_cover_art.return_value = (b"test cover payload", "image/jpeg")
        query = {"album_id": ["1"], "size": ["600"], "rev": ["test"]}
        probe = {**query, "cached": ["1"]}

        with (
            tempfile.TemporaryDirectory() as temp,
            patch.object(server, "ART_CACHE_DIR", Path(temp)),
            patch.object(server, "Image", None),
            patch.object(server, "lib_navidrome", navidrome),
            patch.object(server.lib_queries, "album_by_id", return_value=album),
            patch.object(server.lib_queries, "album_art_source", return_value="navidrome:cover-one"),
        ):
            self.assertIsNone(server.get_art_file(probe))
            navidrome.fetch_cover_art.assert_not_called()
            warmed = server.get_art_file(query, warming=True)
            self.assertEqual(warmed.read_bytes(), b"test cover payload")
            self.assertEqual(server.get_art_file(probe), warmed)
            self.assertEqual(server.get_art_file(query), warmed)
            navidrome.fetch_cover_art.assert_called_once_with("cover-one", size=600)

    def test_background_worker_continues_past_an_unavailable_cover(self):
        with tempfile.TemporaryDirectory() as temp, sqlite3.connect(":memory:") as db:
            db.row_factory = sqlite3.Row
            db.execute("CREATE TABLE albums (id INTEGER PRIMARY KEY)")
            db.executemany("INSERT INTO albums (id) VALUES (?)", [(1,), (8,), (9,)])
            fetch = Mock(side_effect=[None, Path(temp) / "eight.jpg", Path(temp) / "nine.jpg"])
            with (
                patch.object(server, "ART_CACHE_DIR", Path(temp)),
                patch.object(server, "get_connection", return_value=db),
                patch.object(server.lib_queries, "library_art_revision", return_value="test"),
                patch.object(server, "get_art_file", fetch),
                patch.object(server, "_art_warm_running", True),
                patch.object(server, "_art_warmed_revision", None),
            ):
                server._warm_album_art("test")
                self.assertFalse(server._art_warm_running)
                self.assertEqual(server._art_warmed_revision, "test")
            self.assertEqual(
                [call.args[0] for call in fetch.call_args_list],
                [{"album_id": [album], "size": ["600"], "rev": ["test"]} for album in ("1", "8", "9")],
            )


if __name__ == "__main__":
    unittest.main()
