# PiTunes Cover Flow Lab for Windows x86

Extract the ZIP and run `PiTunes-CoverFlow-Lab.exe` on Windows 7 SP1 32-bit.
Use the arrow keys or wheel to move, F11 for fullscreen and F9 to record a
12-second benchmark. The CSV is saved on the desktop. Esc closes the lab.
The lab uses generated artwork and the player's geometry and timing functions.
It runs independently of the library and audio engine.

For a matched raster reference, open a command prompt in the extracted folder:

```bat
PiTunes-CoverFlow-Lab.exe --renderer painter --benchmark "%USERPROFILE%\Desktop\PiTunes-Lab-QPainter.csv"
PiTunes-CoverFlow-Lab.exe --renderer auto --benchmark "%USERPROFILE%\Desktop\PiTunes-Lab-Auto.csv"
PiTunes-CoverFlow-Lab.exe --renderer d3d9 --benchmark "%USERPROFILE%\Desktop\PiTunes-Lab-D3D9.csv"
```

Use the same display size, Windows theme, power plan, power source, and open
applications. The test runs 2 seconds idle, 8 seconds of movement and 2 seconds
idle. Run each twice. Use the second run and keep the first for comparison.
The CSV records the backend, adapter, driver, failed fallback attempts,
working set, CPU normalized across all logical processors, system physical
RAM used, frame wall time, frame pacing, draw count, and estimated texture
allocation. Frame wall time includes presentation and can include vblank
waits. GPU utilization is unavailable in the lab. Driver allocations may
differ from the texture payload size. HAL describes the requested raster
device. The adapter name and driver determine whether it is physical, virtual,
or a software-emulated adapter.

For the current PiTunes app and classic iTunes, use the same notebook and
1024×600 desktop with the same library and cover files. Use one pass idle
and one pass of repeated single-album moves and turns. Record per-process CPU
and working set over the same duration, and use the same external camera to
count visible updates and stalls across both players. PiTunes' existing
monitor can supply internal timing for its own renderer. Classic iTunes
internal timing and GPU counters require separate instrumentation and are
unavailable from the lab. The generated-art lab comparison isolates changes in
texture mapping and presentation. Its measurements should not be attributed to
the integrated player.
