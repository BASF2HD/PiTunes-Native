# PiTunes Native

![PiTunes Native Cover Flow with a sample music library](https://basf2hd.github.io/PiTunes-Native/assets/pitunes-native-desktop.png)

[Open the full-size screenshot](https://basf2hd.github.io/PiTunes-Native/assets/pitunes-native-desktop.png)

A native C++17 / Qt 5 Widgets evolution of
[PiTunes](https://github.com/BASF2HD/PiTunes), preserving its MPD/ALSA audio engine,
Python API, SQLite library, remote web interface and classic CoverFlow identity.
The local application uses QPainter raster graphics. No embedded browser or
mandatory OpenGL renderer is used.

**Development status:** first native client; full feature parity and hardware
acceptance are in progress. All four development images have built; both PC
images passed BIOS/UEFI QEMU smoke tests. Physical hardware acceptance and native OTA remain unavailable.
Original PiTunes releases are not native images.

## Desktop preview

[PiTunes Native project page](https://basf2hd.github.io/PiTunes-Native/) ·
[Desktop downloads, release notes and SHA-256 checksums](https://github.com/BASF2HD/PiTunes-Native/releases/tag/desktop-v0.1.0)

The standalone preview is available for Windows x86 and x64, and for Intel and
Apple silicon Macs. Add a music folder in **Settings → Library** or connect
your server in **Settings → Navidrome**.

## Run on macOS

```sh
brew install cmake ninja qt@5 python@3.12
cmake --preset debug -DCMAKE_PREFIX_PATH="$(brew --prefix qt@5)"
cmake --build --preset debug
ctest --preset debug
python3.12 tools/mock-server.py
# In another terminal, from this repository:
build/debug/pitunes-native --api http://127.0.0.1:8095
```

The inherited mock API supplies demonstration artwork/playback state; it produces
no audio. For an explicitly offline visual demo use
`build/debug/pitunes-native --demo`. API failure is shown as an error and retried;
it never silently substitutes demo playback. Use `--fullscreen`, F11, or
`--reduced-motion`. Python >=3.10 is required; system Python 3.9 is insufficient.

For real local music or Navidrome playback, build the standalone Mac player and
launch it without a mock API:

```sh
cmake -S . -B build/standalone -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_PREFIX_PATH="$(brew --prefix qt@5)" -DPITUNES_LOCAL_BACKEND=ON
cmake --build build/standalone --target pitunes-native
build/standalone/pitunes-native
```

Use **Settings → Navidrome** to connect a server or `--music-folder` to select a
local folder. The standalone Mac build uses Core Audio for M4A decoding and
outputs through the Mac's default sound device.

## What runs on each platform

| Platform | Player | Library and services |
| --- | --- | --- |
| Windows and macOS desktop | Native C++ and Qt Widgets with the platform's audio APIs | SQLite and the standalone C++ backend in the same app process |
| Raspberry Pi and Atom appliance | Native C++ and Qt Widgets, with MPD decoding and ALSA output | Python API for scanning, SQLite, artwork, playlists and device settings |
| Remote browser | JavaScript for the optional web interface served by nginx | The same appliance API |

The desktop packages run without Python or a browser. The appliance starts its
Qt interface and uses the local API. A remote browser runs the JavaScript only
when someone opens the web interface. GitHub's language bar measures repository
source bytes, including the web interface and maintenance code.

The client includes album paging/search, QPainter CoverFlow with perspective and
cached reflections, mouse/wheel/keyboard/touch navigation, track lists, basic
transport/seek/volume/repeat/shuffle, browse filters, favourites, playlist creation,
radio playback, and initial appliance settings. Read the
[parity tracker](docs/FEATURE_PARITY.md) for limitations; a visible control is not
physical hardware validation.

## Targets

| Image | Base | Validation |
|---|---|---|
| i386 | Debian 12 minimal, BIOS / IA32 UEFI | Built; 1 GiB BIOS/IA32 UEFI VM smoke passed |
| amd64 | Debian 13 minimal, BIOS / x64 UEFI | Built; 1 GiB BIOS/x64 UEFI VM smoke passed |
| armhf | Raspberry Pi OS Lite Bookworm, Zero 2 W / Pi 3 | Built; physical Pi boot untested |
| arm64 | Raspberry Pi OS Lite Bookworm, Pi 4 / Pi 5 | Built; physical Pi boot untested |

macOS development builds run on the Mac only. Linux packages and disk images
must be built for their own architecture. Image builds are manual development
artifacts, never automatically published stable releases.
[Development artifact links and exact source/test evidence](docs/PROGRESS.md)
are recorded separately from the newer application package fixes. No physical
native boots or target performance improvements are claimed.

## Engineering knowledge

Start with [AGENTS.md](AGENTS.md), [project context](docs/PROJECT_CONTEXT.md),
[architecture audit](docs/ARCHITECTURE_AUDIT.md), [decisions](docs/ARCHITECTURE_DECISIONS.md),
[known issues](docs/KNOWN_ISSUES.md) and [progress](docs/PROGRESS.md).
[The full transfer](PITUNES_KNOWLEDGE_TRANSFER.md) pins the original engineering
reference to `dd34c4635a523b8dabc40e976f2d7b11abf88885`.
The original repository is strictly read-only. No unpublished source was imported.

MIT for PiTunes source; see [LICENSE](LICENSE) and
[third-party notices](THIRD_PARTY_NOTICES.md). Qt retains its applicable license
and distribution/source/relinking obligations.
