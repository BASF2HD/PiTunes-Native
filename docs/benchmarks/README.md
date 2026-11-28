# Benchmark evidence

[Intel Atom N280 owner-reported physical baseline](atom-n280-i386.md) records
the i386 measurements and their limitations. [Performance protocol](../PERFORMANCE.md)
defines the matched comparison runs.

Mac development measurements, if added, must identify the exact code commit,
toolchain, demo/mock state, display backend and limitations. They cannot be used
as measurements of the Atom or Raspberry Pi appliance.

`macos-demo-process.json`: one actual Release/offscreen Mac demo run, 9.96 s wall,
54.55 MiB process maximum RSS, no API/audio/art downloads, uncontrolled filesystem
caches. Source f538876. This is development-host evidence only.
