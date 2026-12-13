#!/usr/bin/env python3
"""Capture a desktop screenshot with a small, public-safe synthetic library."""

import html
import json
import os
import subprocess
import sys
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs, urlsplit


ALBUMS = [
    ("Soft Horizon", "Glass District", "#85bed4", "#172e57"),
    ("Signal Drift", "Harbour Lights", "#df905b", "#402239"),
    ("Tidal Forms", "Iris Field", "#65cab0", "#15383a"),
    ("Blue Transit", "North Meridian", "#7f9fdc", "#34245e"),
    ("Between Stations", "Analog Coast", "#f1b67d", "#472e67"),
    ("Lunar Index", "Paper Satellites", "#a499de", "#302049"),
    ("Night Geometry", "Soft Arrays", "#dc7296", "#301f57"),
    ("Low Water", "Current Maps", "#81b596", "#163b4e"),
    ("Amber Current", "Afterimage", "#e3ad60", "#42221d"),
]


def artwork(index):
    title, artist, light, dark = ALBUMS[index]
    lines = "".join(
        f'<ellipse cx="300" cy="{306 + 9 * row}" rx="{74 + 13 * row}" ry="{9 + row * 2}" '
        f'fill="none" stroke="{light}" stroke-opacity="{1 - row / 17:.2f}" stroke-width="2"/>'
        for row in range(13)
    )
    return f'''<svg xmlns="http://www.w3.org/2000/svg" width="600" height="600" viewBox="0 0 600 600">
    <defs><linearGradient id="ground" x2="1" y2="1"><stop stop-color="{dark}"/>
      <stop offset="1" stop-color="#060a16"/></linearGradient></defs>
    <rect width="600" height="600" fill="url(#ground)"/>
    <circle cx="{275 + 7 * index}" cy="270" r="120" fill="{light}" opacity=".88"/>
    <path d="M0 380L134 266L250 380L403 210L600 375V600H0Z" fill="{dark}"/>
    {lines}
    <text x="38" y="70" fill="white" font-size="32" font-family="sans-serif">{html.escape(title)}</text>
    <text x="39" y="106" fill="{light}" font-size="21" font-family="sans-serif">{html.escape(artist)}</text>
    </svg>'''.encode()


class Fixture(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_GET(self):
        url = urlsplit(self.path)
        query = parse_qs(url.query)
        kind = "application/json"
        response = {}
        if url.path == "/api/library/albums":
            rows = [
                {"id": str(i + 1), "title": row[0], "artist": row[1], "year": str(2020 + i % 6),
                 "artUrl": f"/api/art?album_id={i + 1}"}
                for i, row in enumerate(ALBUMS)
            ]
            response = {"albums": rows[int(query.get("offset", ["0"])[0]):], "total": len(rows)}
        elif url.path == "/api/player/state":
            response = {"status": {"state": "pause", "elapsed": 87, "duration": 248, "playlistlength": 3, "volume": 65},
                        "song": {"file": "example/quiet-orbit.flac", "title": "Quiet Orbit",
                                 "artist": "Analog Coast", "album": "Between Stations", "albumId": "5", "year": "2024"}}
        elif url.path == "/api/art":
            kind = "image/svg+xml"
            response = artwork(int(query.get("album_id", ["5"])[0]) - 1)
            self.server.artwork_requests += 1
        data = response if isinstance(response, bytes) else json.dumps(response).encode()
        self.send_response(200)
        self.send_header("Content-Type", kind)
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)


def main():
    executable, destination = map(Path, sys.argv[1:3])
    destination.mkdir(parents=True, exist_ok=True)
    screenshot = (destination / "desktop-preview.png").resolve()
    with ThreadingHTTPServer(("127.0.0.1", 0), Fixture) as server:
        server.artwork_requests = 0
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            platform = "cocoa" if sys.platform == "darwin" else "offscreen"
            env = dict(os.environ, QT_QPA_PLATFORM=platform)
            env.pop("QT_PLUGIN_PATH", None)
            subprocess.run(
                [str(executable.resolve()), "--api", f"http://127.0.0.1:{server.server_port}",
                 "--software", "--window-size", "1280x720", "--screenshot", str(screenshot)],
                env=env, check=True, timeout=20,
            )
            if server.artwork_requests < 3 or not screenshot.is_file() or screenshot.stat().st_size < 10_000:
                raise RuntimeError("Desktop artwork screenshot did not render")
        finally:
            server.shutdown()
            thread.join()


if __name__ == "__main__":
    main()
