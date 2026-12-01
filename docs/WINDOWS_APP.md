# PiTunes Windows App

The Windows build uses the same C++17 application, Qt Widgets, QPainter,
CoverFlow, artwork cache, controls, models and assets. Install via
`PiTunes-Setup-x86.exe` or `PiTunes-Setup-x64.exe` (or run `PiTunes.exe`
directly from the portable ZIP), choose a folder in **Settings → Library →
Browse…**, then select **Save source**. Albums group by folder, using file
tags when available. It plays MP3, FLAC, PCM WAV, and M4A (AAC/ALAC via Windows
Media Foundation). It reads common folder cover images as well as embedded
artwork (ID3v2 APIC in MP3/WAV, FLAC PICTURE blocks, and MP4 `covr` atoms in
M4A) and captures artist, album, title, year, duration and track number using
TagLib. The Windows file picker accepts local folders, attached drives and
Windows-managed shares. **F11** switches window mode; **F12** toggles the
performance overlay. **Settings → Audio** selects the default Windows device or
a detected endpoint by its Windows name, including HDMI and USB DAC outputs.
Disabled and disconnected endpoints are visible with their current state.
Connect or enable the device in Windows Sound, then use **Refresh outputs**.
Choose Shared or Exclusive WASAPI and PiTunes software volume, hardware
volume when the device reports it, or no PiTunes volume adjustment.
Windows sign-in startup is opt-in.

## Architecture and scope

`native/networking/ApiClient` dispatches the same request contracts in-process
when built with `PITUNES_LOCAL_BACKEND=ON` (`native/backend/Backend`). No HTTP
listener, Python, MPD, browser, additional service, or development environment
is needed for local playback. The Windows app holds its QSettings and SQLite
index in normal per-user storage, independently of the install or ZIP location.
Metadata scans run off the UI thread within the index limit. miniaudio decodes
MP3, FLAC, and WAV locally and defaults to WASAPI shared mode. Windows Media Foundation
handles M4A decoding and seeking. WAV and FLAC do not undergo lossy re-encoding.
Shared mode uses the Windows mix format. Exclusive mode bypasses shared
mixing when the endpoint and its driver accept the request. The player can
still convert samples to the endpoint format. Bit-perfect output is
unverified.

Pass `--music-folder <path>` to open a particular library, or use
`--api <url>` for explicitly selecting an existing appliance HTTP backend.
The Linux and Raspberry Pi builds still default to their existing API,
scanner, MPD and ALSA. Their images have no local backend dependency.

The Windows app supports local albums, songs, artist browsing, artwork and
playback. It stores favourites, ordered regular playlists and saved stations
in the standalone SQLite database. The scanner keeps those tables during
rescans. More → Find internet radio uses the HTTPS Radio Browser directory.
Supported HTTP(S) streams decode on a Media Foundation worker and play
through the selected WASAPI output. Windows 7 directory TLS and live station
codec compatibility still require physical tests.

Smart playlist rules and import, full collection editing and appliance-only
features remain parity work. The monitor reports Windows CPU,
physical RAM, process working set, uptime and actual CoverFlow frame timing.
Windows-specific temperature, per-core and disk metrics are not supplied.

## Installer, portable build, and legacy compatibility

The workflow builds **PiTunes-Setup-x86.exe** / **PiTunes-Setup-x64.exe**
(Inno Setup installer with Start Menu/Desktop shortcuts and Add/Remove Programs
uninstaller) and portable **PiTunes-Windows-x86.zip** /
**PiTunes-Windows-x64.zip** packages using the archived Qt 5.15.2 MinGW 8.1
packages and matching compilers/runtimes. The x86 target sets i686/SSE2 and
excludes AVX and AVX2. WASAPI code targets the Win32 6.1 API baseline. Both
distributions include Qt platform and SQLite plugins, compiler runtime DLLs,
high-resolution application icons (`native/app/pitunes.ico`), and licence
material. The package smoke runs the extracted executable with the SDK excluded
from PATH. A modern runner can validate a portable package and x86 execution
under WOW64. Windows 7 SP1 and audio driver compatibility need a real legacy
boot test.

Use Windows 7 only offline or on an isolated network. Microsoft ended Windows
7 support in January 2020. The pinned legacy Qt distribution also has a
different maintenance status from modern supported builds. Use the Windows
version's filesystem credentials for a trusted network share on supported
machines.
[Microsoft Windows 7 support FAQ](https://learn.microsoft.com/en-us/troubleshoot/windows-client/windows-7-eos-faq/windows-7-end-support-faq-general)
[Qt 5.15.2 distribution records](https://download.qt.io/online/qtsdkrepository/windows_x86/desktop/qt5_5152/)
[WASAPI architecture](https://learn.microsoft.com/en-us/windows/win32/coreaudio/wasapi)

## Same-hardware comparison

Use the physical N280/1 GB PC at 1024×600 and 60 Hz. Use the same music
library, artwork, track order and storage medium for the Windows app,
native Linux and original Chromium PiTunes wherever possible. If Windows
boots from the internal disk and Linux from USB, note both devices and keep
boot and library timings distinct. Run cold and warm library opens separately.
Measure the host's idle baseline before starting the player, then take
60-second steady idle and playback samples and a repeatable sequence of
adjacent-cover moves at the same requested frame limit. Record total available
RAM, process working set or RSS, CPU, dropped frames, paint time, and time
from launch to first cover. Record software or accelerated rendering in
each run. Measure monitor overhead in separate rounds with the monitor off,
then on. Repeat in reverse order to reduce cache and warm-up effects.

The 100 MB application working-set target and the Linux-versus-Windows
comparison remain open until measured on the real Atom.


## Direct3D Cover Flow

Windows uses the shared fixed-function Direct3D 9Ex renderer for album, song
and radio cover shelves, with Direct3D 9 and QPainter fallback. The detailed
performance monitor identifies the adapter, driver, active renderer, texture
allocation and draw calls. GPU utilization is reported as unavailable.
The `--software` option forces QPainter for comparison. Rendering stops at rest.

Cover textures retain their decoded source pixels and pad to legacy
power-of-two allocation sizes. UV coordinates exclude the padding. Caption
textures use device-resolution antialiased text. Windows icons render vector
paths at the requested pixel size, and application text uses Segoe UI.
