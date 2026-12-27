# Progress

26 November 2026 (Europe/London), main, native version 0.1.0 development.
This is a functioning first native appliance milestone, not full feature or
physical-hardware acceptance. Read AGENTS.md before continuing.

## Inheritance completed

Read the full master brief and all 1,267 transfer lines. Audited original local
source read-only, Git history, live GitHub tree/releases/Actions, documentation,
API/store/scanner/audio/boot/build/tests and visual baseline. Original HEAD/live
main is dd34c4635a523b8dabc40e976f2d7b11abf88885. All 174 tracked blob IDs and
initial destination files match. No unpublished source imported. Only original
nonignored untracked file is the supplied transfer document; ignored runtime data
was excluded. Original unchanged; SHA-256 inventory retained.

Created permanent AGENTS.md and context/audit/decisions/issues/parity docs. Native
product/version/channel isolated; native OTA fails closed before network or
privileged work. Original image/release workflows archived inactive. All milestone
commits pushed only to BASF2HD/PiTunes-Native/main; no original remote here.

## Implemented

- CMake/C++17 Qt 5 Widgets client, QPainter cover projection/reflections, native
  input, timed navigation stopping at idle, tested 5,001-album paging, async API
  adapter, stale-response guards, virtual track lists, transport/seek/volume/
  repeat/shuffle, filters/search, basic favourites/playlists/radio and appliance
  settings. No browser/WebEngine/OpenGL dependency in the local UI.
- Artwork byte-budgeted cache/reflections, two decoding jobs, pixel/byte limits,
  bounded prefetch avoiding idle eviction loops. Qt SVG Tiny paint adaptation
  preserves generated cover colours; optional dotted texture is omitted locally.
- Original Python/MPD/ALSA/SQLite and remote frontend retained. Fixed available-RAM
  report column; exposed existing song year in player state. No new audio engine.
- Explicit browser export/shared-store import preserves smart definitions and
  safe preferences without deleting originals or executing unsupported rules.
- Minimal X11/LightDM session, unprivileged systemd user GUI, bounded recovery and
  awake-display commands, independent MPD/API. Legacy browser entry points replaced.
- Four source-staging/PC patch paths tested, pinned architecture CI and manual
  image/smoke workflows, source/package/checksum manifests. Safe staging copies
  only Git-visible approved paths, rejects symlinks/keys and excludes ignored envs.
- i386 explicitly i686/x87; Debian 12 Qt non-SSE2 baseline reviewed. PAE kernel
  requirement remains; actual minimum CPU/graphics needs physical validation.

## Executed source/application validation

- Python: 32 passed. JavaScript: 24 passed. Historical release validator and three
  updater/boot rollback shell suites passed; these do not approve native OTA.
- Mac arm64 Debug/Release compiled; 17 substantive Qt tests passed in each
  configuration (19 including init/cleanup). See VALIDATION.md for coverage.
- Offscreen demo/mock screenshots at 800x480 and 480x800 inspected; real Cocoa
  window also launched/captured. Low-resolution keyboard/modal QA remains.
- Clang analyzer processed ten translation units; three possible Qt functor
  ownership leaks reviewed, not claimed warning-free. Linux profiling remains.
- One measured 10-second Mac offscreen demo sample: 54.55 MiB maximum process RSS,
  no audio/API load; docs/benchmarks/macos-demo-process.json. No target comparison.
- Final architecture CI at 656eb46 passed all five jobs: backend and all four
  packages, including the 17-case Qt suite, DEB installation and raster PNG:
  [run 45906727236](https://github.com/BASF2HD/PiTunes-Native/actions/runs/45906727236).
  ARM package execution uses QEMU userspace, not physical Pi hardware.

The nearest side covers now overlap the centre cover slightly, closing the gap.
Checked the seam in an 800×480 Mac window and tested click selection just outside
both centre edges. The regression failed with the old geometry and passed in
both Debug and Release after the adjustment.

CoverFlow now derives the visible stack from viewport width, cover size and the
artwork cache budget. Covers and reflections share a baseline. Mac mock renders
showed 9 covers at 480×800, 15 at 800×480 and 19 at 1440×520, with the same album
selected. Debug and Release passed the 18-case suite, including the resize and
rendered baseline regression. Physical-device frame rate remains unmeasured.

Nearer CoverFlow reflections now mask farther reflections across their footprint.
A pixel test reproduced colour mixing on the old renderer and passed on both
sides after the change. Debug and Release passed all 19 native cases. The fix
was also checked with local album artwork.

27 November: removed the player header logo and consolidated playback metadata
under the centre cover. The caption shows the track, singer and album/year even
while browsing other albums. The track drawer follows the PiTunes and
NaviGlassPlayer layouts with a centred overlay, song count, numbered rows, singer,
duration, current-track marker and action menus. Full album queue order and file
identity are retained. Studied the supplied CoverFlow recordings and frame sheet
to tune slide, rotation and scale independently. Wheel input accumulates small
deltas and supports retargeting in flight. Checked the drawer at 1280×680, 800×480
and 480×800 and inspected a native transition frame sequence. Debug and Release
passed all 22 native cases. Hardware motion quality remains unmeasured.

Revised the projection after inspecting 40 consecutive frames of a 60 fps
reference transition and comparing ten timed native frames. At rest the first
side cover exposes about 63% of the centre cover's width. Its outer edge is
about 96% of the centre height and its inner edge is about 64%. Cover faces
and reflections now use the same perspective, with a small clearance between
the two passing faces. Navigation carries velocity on a path with continuous
spacing. Reflection overlap remains masked. The caption and drawer format
the date as `Album | Year`. Debug and Release passed 24 native cases, including
reflection masking, first-neighbour geometry and velocity continuity.

Measured the fast-scroll reference at 60 fps, or 16.7 ms between frames. In the
55–57 s segment of the supplied 11.34.11 clip, multiple albums cross the centre
quickly. The final blue cover enters at about 56.13 s. Its main turn slows past
56.4 s, and it continues drifting sideways as its front flattens from 56.53 s to
56.73 s before the next gesture. Native CoverFlow now tracks fractional deltas
and momentum on a frame timer that incoming packets cannot postpone. The centre
cover stays compact at speed and carries velocity into a slower final settle.
The release response increases for a steep approach so that the tested fast
gesture lands without reversing across the centre.
In an offscreen 1280×680 Mac playback of synthetic trackpad packets at 2× scale,
the median time to paint and grab a frame decreased from 21.1 ms to about 9 ms after
using a logical-resolution projection during motion. This measurement includes
the capture operation. Trackpad feel and appliance frame rate remain to be
verified on physical inputs.

The caption now follows the centred album while the user browses, returning to
three song metadata lines when they reach the playing album. The native chrome
adopts the NaviGlassPlayer control layout with repeat/shuffle at the top,
round play/pause, separate album navigation, a drawer button and icon menus.
The drawer uses system type and the reference's three-bar pulse for a visible
playing row. It stops pulsing when paused or when reduced motion is enabled.
All 26 native cases passed in Debug and Release with Qt 5.15.19 on macOS.
The regressions cover fast input continuing to paint, the album strip fetching
a later page without a playback mutation, caption context and the playing,
paused and reduced-motion markers.

Reviewed another 46 frames of the supplied 60 fps clip starting at 56.70 s.
The outgoing blue cover is visibly angled by 56.75 s. The incoming cream cover
is almost flat at 57.00 s and continues translating toward the centre. Native
projection now varies the turn by direction of travel, with matching endpoints
and face/reflection angles. Confirmed mirrored left/right motion and preserved
clearance as the two faces pass. Physical trackpad feel remains unverified.

The larger cover scene extends behind the transport. The album strip uses a
translucent track and a thumb inset from both guide lines. The square opaque
song drawer, overlay search and footer menus were checked with local artwork at
800×480 and the larger scene at 1280×680. The count appears inside the Albums
menu. Song and caption actions reuse the favourite and playlist APIs. The idle
return selects an already loaded playing album after five seconds and waits
while the user inspects the library. The native regressions cover the timer
through playback polls, the search geometry, six dropdowns, context actions,
and the optimistic heart state with API error recovery.
All 31 native cases passed in Debug and Release using Qt 5.15.19 on macOS.

The shorter transport and its footer tabs now sit over the cover reflections.
Covers keep their source edges, the track step buttons use round hover rings,
and the selected favourite heart fills white. The drawer, browse and action
menus, volume, search and metadata panels use blurred artwork sampled in Qt
at a bounded size. The drawer has square corners with the reference's faint
edge. Verified the artwork remains visible through player chrome using local
album covers at 800×480 and 1280×680.

More info follows the NaviGlassPlayer track and album layouts. The existing
album tracks API supplies per-track tags and album totals. Current playback
adds MPD bitrate only when status and track metadata share the same queue ID.
Fields without source metadata display Unknown. The running preview backend
can supply the new bitrate field on its next start.
All 33 native cases passed in Debug and Release with Qt 5.15.19. All 32 Python
cases and 24 JavaScript cases passed, including MPD bitrate pairing and the
existing playback modes.

Reviewed 53 consecutive frames of the supplied 60 fps clip beginning at
55.28 s. Several broad, nearly front-facing covers cross the centre during
the sustained swipe. The native fast path now holds a broader centre pass
and paces trackpad travel at up to 20 albums per second. It keeps the full
gesture destination and uses the same damped settle near the target. Checked
a 2× synthetic trackpad replay on macOS. Physical gesture feel is pending.

The drawer uses darker glass and a faint square border. Each song has a
favourite heart before its duration, and the row action menu omits Favourite.
Frameless popups clear the transparent corner pixels and use a rounded mask.
The taller album thumb nearly fills its translucent rail and scales its width
with the viewport. Application settings has a Font tab for title, artist or
singer, and album text. Its local preferences apply immediately and persist
across launches. Reviewed 800×480 and 1280×680 captures of the player, drawer,
rounded menu and settings.
All 35 native cases passed in Debug and Release with Qt 5.15.19. The
regressions cover the Font tab, row favourites without playback, thumb
geometry, rounded popup masks and the fast gesture destination.

Adapted the local NaviGlassPlayer runtime renderer's normalized 52-degree
side angle, edge pivot and cubic easing after reviewing `public/renderer.js`
and the wheel handler in `public/app.js`. Position, rotation and scale each
retarget from the current pose during input bursts. Qt still projects each
cover and its reflection together and keeps the renderer and artwork caches
bounded. The previous speed-dependent carousel is superseded. Local native
checks cover painting through input bursts, pose timing, neighbour reflection
masking and idle settling.

The footer is now centered within a 520 px menu row and a maximum 920 px
transport row. The transport and seek-to-cover gap are slimmer. Caption
defaults are 40/25/25 px. Songs use darker glass and closer heart/time
spacing, and the caption has its own contextual heart. Settings uses compact
tabs, a rounded shell, a title drag area and a top-right close button.

The Mac preview was playing through MPD's enabled `osx` output while macOS
was muted with the built-in speakers selected. Unmuted system output without
changing its volume. The Audio tab now shows the actual system output on
the local Darwin preview. Verified the built-in speaker selection in that
tab and that playback time advanced. Audible output remains unverified.
All 33 native cases passed in Debug and Release with Qt 5.15.19, including
the compact footer, settings drag and close, and caption favourite rollback.

Restored the 36-degree stack proportions and face/reflection projection from
`f3ab1ff`. Kept the latest trackpad retargeting and 420 ms glide with rotation
and depth settling together at 280 ms. Millisecond pose samples verify the
final approach is monotonic and lands on the exact resting quads. Physical
trackpad feel remains to be checked.

The song drawer uses available track credits. A normal rescan now reads embedded
M4A artists without changing browse album identity. The refreshed Mac preview
returned credits for all 14 tracks on the affected album with its original
numeric ID and preserved the paused queue and favourites. The narrower song
seek bar sends the clicked time, and the volume popup restores the previous
level after mute. Font controls have visible steppers and accept up to 80 px.
Settings uses the browse underline and corner radius. The Audio tab keeps the
appliance catalogue alongside the Mac output selector, with dark list popups.
Mac Qt 5.15.19 Debug and Release each reported 36 passing QtTest entries.
Python unittest discovery passed 33 tests and Node passed 24. The Mac output
list displayed all three output-capable devices reported by the host.

The playback row now uses 24 px controls and caps the song seek strip at
480 px, giving CoverFlow more vertical room. Settings uses a 4 px panel radius,
platform-neutral output labels and the shared scrollbar style. A click on
another footer menu or settings tab now switches directly through an open
popup. Local tests exercise all six menus, all Settings tabs and the handoff
from an open audio dropdown.

More → Radio opens a native search and saved-station browser. Radio Browser
supplies station data and logos. Only visible thumbnails are fetched, with
initials available when the upstream logo cannot be retrieved. Search paging
and Save reuse the existing API and station store. The Qt test exercises art
decode, saving independently of playback, and playing a saved station by ID.
The real HTTP test covers a cold logo fetch and a missing logo response.
The Mac preview was inspected with live BBC directory results. The isolated
HTTP handler saved a station, deduplicated it by directory ID and returned it
from saved stations. Qt 5.15.19 Debug and Release each reported 39 passing
entries. Python unittest discovery passed 34 tests and Node passed 24.

CoverFlow now switches between album, artist, song, playlist, search and saved
station shelves. Browse changes keep MPD’s queue independent. Saved stations are
played by ID from the cover double-click or station action. The centred library
search uses both result types. Trackpad wheel events stay inside scrollable lists,
track titles can be selected, the footer has a full-view button, and Settings can
browse folders on the server. The footer underline scales with the active tab and is inset from both edges. Album rail dragging uses direct selection while held.
NaviGlassPlayer’s independent position and rotation timing is applied to the
existing 36-degree geometry, with stable rail-based stacking.

Manual Next preserves backend album continuation. At the end of an eligible
queue, it resolves the next album using the ordering captured when playback
began. The Mac preview sample was a 320 kbps 44.1 kHz MP3 and MPD showed
44.1 kHz PCM. This verifies that example at the source and decoder level.
The actual ALSA/CoreAudio device path still needs physical format verification.
The real isolated Mac MPD preview passed manual Next across two albums and
played a saved test station by ID with elapsed time advancing. Qt Debug and
Release each reported 40 passing entries. Python passed 35 and Node passed 24.

The 1 GiB Intel test image was requested for source `290ed70`.
[Development image build](https://github.com/BASF2HD/PiTunes-Native/actions/runs/46058291937).
The same source’s Linux package CI showed the existing trackpad regression
test could finish its packet replay before Linux’s 33 ms paint timer. Extended
the burst to span several ticks without changing the application code in the
image.

## Image and boot evidence

Images are immutable development artifacts from e428678, preceding later UI fixes;
those fixes ship in independently validated app packages. Do not rebuild an OS
just for ordinary UI changes. No stable release or native OTA was published.

| Target | Image build | VM boot | Physical boot |
|---|---|---|---|
| amd64 | [45903207496](https://github.com/BASF2HD/PiTunes-Native/actions/runs/45903207496) succeeded | Enhanced [45905118978](https://github.com/BASF2HD/PiTunes-Native/actions/runs/45905118978) succeeded | None |
| i386 | [45904926832](https://github.com/BASF2HD/PiTunes-Native/actions/runs/45904926832) succeeded | [45906015607](https://github.com/BASF2HD/PiTunes-Native/actions/runs/45906015607) succeeded | None |
| armhf | [45904928762](https://github.com/BASF2HD/PiTunes-Native/actions/runs/45904928762) succeeded | Not Pi firmware validation | None |
| arm64 | [45904930633](https://github.com/BASF2HD/PiTunes-Native/actions/runs/45904930633) succeeded | Not Pi firmware validation | None |

amd64 image includes Debian 13 BIOS/x64 UEFI, installed native package, no browser,
removed build tools, rootfs demo PNG, nginx/bootloader checks and verified xz/SHA.
Artifact 15157350867 (~1.35 GB ZIP) contains pitunes-native-amd64.img.xz, checksum
and build label. Enhanced smoke used a 1 GiB QEMU guest: no-NIC BIOS native GUI/OCR,
x64 UEFI native GUI, MPD silent-WAV elapsed playback, disabled OTA, observed bounded
LightDM failure, continuing MPD playback after display failure and extracted FAT
diagnostic report. Both PC image smoke suites passed, including i386 BIOS/IA32 UEFI at
[45906015607](https://github.com/BASF2HD/PiTunes-Native/actions/runs/45906015607).
Both architectures' VM screenshots were inspected. This establishes neither DAC output
quality nor physical responsiveness, RAM targets or a Chromium performance gain.

## Lessons from actual failures

First package CI at f538876 compiled/tests passed on x86 but CPack failed: minimal
containers lacked `file` for shlibdeps. Added it to package/image build tools;
superseded ARM/image work cancelled. Run 45902512642 then passed all four packages.
Image 45902534773 next compiled/installed but failed the executable-path check:
DEB /usr differed from launcher /usr/local. Made CPack /usr explicit, aligned
launcher/checks and added installed-package execution to every architecture job.

Delayed API/empty first scans now retry with bounded backoff. Follow-up regressions
cover stale drawer navigation, callback destroying its ApiClient, initial shuffle
state and ignored local environment exclusion. SVG colours were corrected after
inspecting actual VM screenshots; backend/remote output remains intact.

## Remaining implementation and release gates

See FEATURE_PARITY.md/KNOWN_ISSUES.md. Queue editor and full playlist edits, native CSV, smart builder/evaluator/
playback, radio favourites/removal/reconnect, scan progress, shared
context publishing/following, applied persisted preferences, touch focus/IME and
precise visual parity remain. Album continuation uses the sort and filter saved
at the start of playback.
Settings forms and GUI-process health integration require further work/verification.

No physical native boots or target performance/audio measurements. Actual 1 GB
Atom/512 MB Zero 2 W resources, USB/HAT/DAC routes, formats, long playback under
scan, touch, offline media, NAS/network/receivers and power-loss recovery remain
release gates. Target hardware is unavailable here; GitHub root Linux builds and
PC VM tests are available and have been used. Do not publish production images or
enable native OTA before those gates pass.

## Development image artifacts

All four are e428678 source, developmental, with no physical boots. Each artifact
contains a compressed image, SHA-256 and build label. GitHub retention applies.

| Target | Artifact | ZIP bytes |
|---|---|---|
| i386 | [15157039425](https://github.com/BASF2HD/PiTunes-Native/actions/runs/45904926832/artifacts/15157039425) | 1,151,405,441 |
| amd64 | [15157350867](https://github.com/BASF2HD/PiTunes-Native/actions/runs/45903207496/artifacts/15157350867) | 1,347,089,797 |
| armhf | [15158406009](https://github.com/BASF2HD/PiTunes-Native/actions/runs/45904928762/artifacts/15158406009) | 1,123,920,201 |
| arm64 | [15156994546](https://github.com/BASF2HD/PiTunes-Native/actions/runs/45904930633/artifacts/15156994546) | 1,115,439,553 |

Both Pi builders verified official base digests, compiled/installed the native DEB
in the Pi OS rootfs and passed the no-browser/offscreen software-render check.
Their firmware boot, HATs and displays remain untested. Inherited Pi build output
still mentions a Chromium splash and legacy publish command; these are stale log
messages, not installed browser packages or authorization to publish a release.

## Intel Atom physical test follow-up

The owner confirmed the i386 development USB boots on the real 1 GB PC and
recognises the separate music USB. Photos indicate missing b43 ucode15,
ACPI firmware errors that did not prevent boot, and an unresolved playback 502.
The earlier browser dependency audit is independent of this result.
The 38161d0 i386 image passed the expanded 1 GiB native BIOS/UEFI, fault isolation
and remote web smoke test in [Actions](https://github.com/BASF2HD/PiTunes-Native/actions/runs/46063960115).

Implemented low-memory animation and performance monitoring, ALSA PCM discovery
and hardware mixer selection, firmware-aware Wi-Fi status and interface
discovery, libinput tap-to-click, and a boot report on the Mac-readable FAT
partition. Added synthetic HDA, legacy Atom, Wi-Fi and log redaction cases.
The current revision needs a fresh i386 development image and a physical retest
of audio, networking, touch input, fluid animation and monitor overhead.
The user guide includes per-machine b43 installation and an SSD installer design.
See [Atom hardware](ATOM_HARDWARE.md) and [Performance](PERFORMANCE.md).

Local verification for this milestone used macOS arm64 Qt 5 Release. The native
contract suite passed, including seek width/centre alignment, Lightweight
render sampling, monitor CSV and the disabled sampler. Python discovery
passed 40 tests, JavaScript passed 24 tests, and the release validator passed.
No physical performance metrics were collected in this workspace.

The first Linux package run for this change caught a Linux-only missing
`QCoreApplication` include in the monitor. It reproduced on both PC targets
and was corrected in a follow-up. The hosted backend and release checks passed.

The exact i386 development image at `448af5814f4bb4a62d9d5cf035fc8d64d1524835`
was built and uploaded in
[Actions](https://github.com/BASF2HD/PiTunes-Native/actions/runs/46090851382/artifacts/15241166985).
[Native CI](https://github.com/BASF2HD/PiTunes-Native/actions/runs/46090851398)
passed the backend and all four architecture package jobs. The Mac Release
and Debug suites each passed 41 Qt test entries. Controlled Mac frame and
monitor overhead measurements are recorded in PERFORMANCE.

On that image the first smoke run reached BIOS/UEFI boot and playback but
looked for the routine report too early on the forced-failure boot path. The
rerun checked the routine report during a healthy boot. It passed BIOS and
IA32 UEFI, USB playback through default and detected HDA analogue routes,
playback with forced Xorg failure, both FAT diagnostic reports, and native-only
local process inspection with remote browser assets served by nginx.
[Smoke evidence](https://github.com/BASF2HD/PiTunes-Native/actions/runs/46092554755/artifacts/15241698180).
The verified image's report can omit model strings containing commas or @.
A fixture-tested follow-up accepts that punctuation in the source.

## Second Atom hardware pass

The owner measured 4.4–7.0 animation FPS, a 124.58 ms mean and 189.56 ms peak
paint, 315/988 MiB RAM and 0 KiB/s reads in the detailed sample. PiTunes Native
accounted for 48.7% of all logical CPU time. First centred artwork took
31,832 ms. These are physical observations from the earlier image, not averages
over the run. The photo also shows MPD rejecting Next while stopped.
The owner then confirmed the N280/945GSE/ALC272/BCM4312 stack in antiX.

The follow-up defaults to Full, offers 15/20/30 FPS limits, precomposes opaque
reflections and adapts animation raster sampling density when paint runs long.
The i386 image includes the Intel DDX for supported legacy adapters. PC audio
merges ALSA and kernel PCM discovery, prefers the detected built-in analogue PCM
for automatic MPD startup, and supports reported speaker/headphone/auto-mute
controls. The guarded test tone and MPD stopped-queue/file-indexing fixes have
fixture coverage. A local driver preference and offline preparation guide
cover the BCM4312. Physical playback, Wi-Fi and animation remain to retest.

## Windows standalone prototype

The standalone option adds an in-process transport, a SQLite album index,
TagLib metadata and miniaudio playback without changing the Linux default.
The local macOS standalone build passed the Qt regression suite, including a
temporary WAV library and decoder playback into a silent test sink. This
exercises the native scan, queue and decode path without a Python or MPD
service. WASAPI routing and Windows 7 compatibility still require Windows
testing. The independent ZIP workflow and same-hardware benchmark method are
recorded in [Windows standalone](WINDOWS_APP.md).

The first Atom follow-up QEMU runs booted successfully but failed playback.
Instrumented state recorded MPD using `plughw:CARD=Intel,DEV=0`, and an HTTP
404 decoding the loopback stream fallback. MPD created its empty tag cache
before music USB discovery. Startup and successful mounts now request MPD
indexing, storage-refresh events leave an active mount intact, and the client
can display the asynchronous MPD failure reason. Rebuild and retest the image.

## Atom follow-up after confirmed speaker playback

The owner confirmed physical i386 playback, measured 57.94 ms mean CoverFlow
paint time and 11–14.8 FPS, and reported missing Broadcom BCM4312 Wi-Fi and a
clipped keyboard at 1024×600. See the [physical benchmark baseline](benchmarks/atom-n280-i386.md).
The preceding image at 81e7c81 also passed the [1 GiB BIOS/UEFI smoke test](https://github.com/BASF2HD/PiTunes-Native/actions/runs/46131063745),
including USB WAV playback and the retained remote web interface.

The follow-up removes Lightweight, retains manual reduced motion, caches
static perspective transforms, and keeps full-resolution rotation and
reflection geometry. Settings panels scroll above the touch keyboard.
Artwork CSV data separates library, request, transfer and decode milestones.
API readiness is independent of the initial music directory walk. The i386
builder records the exact kernel release and checks the public image for the
offline Broadcom import service. The separate private DKMS test publishes
evidence only. The earlier Windows Qt 5.15.2 x86 and x64 jobs built both
executables but the tests failed without readable QtTest output. The workflow
now captures the test report before packaging. Physical checks remain open
for the new rendering, the BCM4312 import/connection and Windows 7.

Image `f368bdb` passed [the 1 GiB i386 VM checks](https://github.com/BASF2HD/PiTunes-Native/actions/runs/46170517532).
The [image build log](https://github.com/BASF2HD/PiTunes-Native/actions/runs/46169044205)
records a successful private Broadcom STA compile for `6.1.0-57-686-pae`.
Debian's manifest uses a wildcard PCI alias. The importer accepts the alias
while still requiring physical vendor/device `14e4:4315`. A build-log copy
failed on ownership of the artifact directory after the module check
passed. The workflow now writes that evidence with the correct permissions.
This build reports no confirmed BCM4312 connection on the real Atom.

Artwork now adapts cache capacity to available Linux memory at startup. It
allocates entries as needed with ceilings of 24 MiB for decoded art and
16 MiB for projected side textures. Rendering resolution and animation
settings are independent of the memory budget.

A later physical test still reported 10–14 FPS. The photo shows a 62.89 ms mean
at 1,663 MHz and with 639 MiB available. It also attributes about 61 of the 62
seconds before the first cover to waiting for library rows. Native album
browsing now requests incrementally committed SQLite albums without waiting
for the MPD fallback. USB probing compares mounted system partition device
numbers, and cold empty reads retry sooner with bounded backoff. The remote
browser's existing fallback remains. The renderer also clips pixels hidden
by opaque neighbors during movement. An alternative column-based rasterizer
was slower on the development host and was discarded. See the
[physical measurements](benchmarks/atom-n280-i386.md).

The i386 smoke run [46195028474](https://github.com/BASF2HD/PiTunes-Native/actions/runs/46195028474)
caught a boot-volume regression in `7efabfd`. The guest rendered an ALSA
system-sound album instead of the USB fixture. The storage probe now keeps
the original mount-source guard alongside the device numbers, refuses the
PiTunes boot labels and rejects a PiTunes system root before searching files.
The same source produced verified x86 and x64 Windows portable ZIPs.

The corrected `4a34b5b` [i386 development image](https://github.com/BASF2HD/PiTunes-Native/actions/runs/46197950848/artifacts/15284478427)
passed the [exact-image 1 GiB smoke run](https://github.com/BASF2HD/PiTunes-Native/actions/runs/46199145538).
BIOS and UEFI showed the USB library, the detected ALSA PCM played the fixture,
and the remote HTML, JS and CSS remained available. The guest report captured
293 ms API readiness, 68 ms source discovery and 1,024 ms to the first scan
album commit on its synthetic library. The public image includes the BCM4312
importer without the optional STA binary. The Atom's physical connection and
frame rate remain open.

The [Windows workflow at 7efabfd](https://github.com/BASF2HD/PiTunes-Native/actions/runs/46194090314)
passed both SDK-free UI smoke starts. The downloaded x86 and x64 ZIPs matched
their checksums, PE architectures and Qt platform and SQLite plugin manifests.
The Windows 7 machine still needs a real startup and audio test.

## CoverFlow motion optimization and BCM4312 driver loading fixes

- Allowed `CoverFlowWidget::sideTexture()` to cache fixed-angle side cover
  projections during animation instead of returning `nullptr` while moving, and
  disabled `QPainter::Antialiasing` and `QPainter::SmoothPixmapTransform` during
  active motion while restoring both on the settled frame.
- Updated `image/pc/boot/hardware-report.py` (`install_b43`) to ignore macOS
  `.DS_Store` and `._*` metadata files on the FAT `PITUNES_EFI` partition.
- Updated `image/pc/boot/b43-firmware.service` to run before
  `pitunes-bcm4312-wl.service` and `NetworkManager.service` and reload `b43`
  after installing `ucode15.fw` when `wl` is not installed.
- Updated `image/pc/boot/bcm4312-wl.sh` to unbind the existing PCI driver and
  unload conflicting `b43`/`b43legacy`/`ssb`/`bcma` modules before `modprobe wl`.
- Added embedded MP3 (`ID3v2 APIC`), WAV (`RIFF ID3v2 APIC`), FLAC
  (`Picture`), and M4A (`MP4 covr`) artwork extraction via TagLib in
  `native/backend/Backend.cpp`, plus `.m4a` indexing and Windows Media
  Foundation (`IMFSourceReader`) decoding/seeking on `Q_OS_WIN`.
- Standardized local backend naming (`native/backend/Backend.{h,cpp}`,
  `native/backend/AudioEngine.cpp`, `pitunes-backend`, `PITUNES_LOCAL_BACKEND`),
  Windows executable output (`PiTunes.exe` with `native/app/pitunes.rc` icon),
  and added an Inno Setup Windows installer/uninstaller (`tools/windows/PiTunes.iss`)
  and high-resolution `native/app/pitunes.ico` icon to
  `.github/workflows/windows-app.yml`.
- Local validation: `build/release/native-tests` (Qt 5.15.19 Release,
  `QT_QPA_PLATFORM=offscreen`) passed 45/45; `tests/test_atom_hardware.py`
  (Python 3.12) passed 10/10. Physical Atom N280 FPS and Wi-Fi connection
  remain to be verified on a fresh i386 image.
- Switched Windows Media Foundation (`mfplat.dll` / `mfreadwrite.dll`) loading
  to runtime `LoadLibraryW`/`GetProcAddress` with explicit standard GUIDs in
  `native/backend/Backend.cpp` to resolve MinGW 8.1 header/import-lib build
  failures.
- Added dynamic CoverFlow frame rate (`Auto (Dynamic)` default, adapting to
  screen refresh rate and measured paint time) and optional hardware GPU
  acceleration via an internal `QOpenGLWidget` viewport in
  `native/coverflow/CoverFlowWidget.{h,cpp}` (automatically falling back to
  CPU raster `QWidget` on software GL renderers such as `llvmpipe`,
  `offscreen`, or `--software`).
- Updated `backend/server.py` and `native/backend/Backend.cpp` to prefer
  embedded track artwork over folder images (`cover.jpg`/`folder.jpg`),
  falling back to folder art only when no embedded artwork is present.

## CoverFlow pacing, Windows payload parity and BCM4312 fallback

Auto now caps to the display refresh while scheduling one outstanding frame.
Render and event dispatch time count against the interval. A slow paint can
request a new frame without paying an additional full software delay. The CPU
motion path precomputes inverse perspective by column and paints an
untransformed scratch tile. Static artwork and the existing position and
reflection geometry are preserved. The development-host comparison at
1024×600 measured mean widget paint at 2.58–2.66 ms with the new raster path
versus 2.87–2.97 ms at 5d9485e. The target Windows 7 and Linux Atom frame rates
need physical measurement.

The Windows setup uses the same build payload as the portable ZIP. CI now
installs the setup package in a disposable directory, checks payload hashes
and starts both forms. The optional post-install launch uses the original
user, and detailed monitoring reports the application build and display scale.

The BCM4312 boot service now waits for the firmware and STA imports. It can
restore the previous binding if STA load or probe fails, then re-probe the
affected PCI bridge using the complete LP-PHY firmware. No other wireless
adapter's kernel module is unloaded. Firmware import can repair a partially
populated LP-PHY directory while preserving existing files. The offline
bundle and real adapter connection remain separate from the public image
build. The [Windows 7 photo measurements](benchmarks/atom-n280-i386.md) and
target [wireless firmware instructions](ATOM_HARDWARE.md) document the
validation boundary.

Validation at `81d7db9`: both local Qt configurations passed, including
the slow-paint scheduling test. The 12 Atom hardware fixtures and release
checks passed. [Windows CI](https://github.com/BASF2HD/PiTunes-Native/actions/runs/46271148506)
confirmed x86 and x64 setup payload parity and clean launches; downloaded
archives passed checksum and PE architecture checks. [Linux CI](https://github.com/BASF2HD/PiTunes-Native/actions/runs/46271148284)
passed. The [i386 build](https://github.com/BASF2HD/PiTunes-Native/actions/runs/46271158079)
compiled the separately checked STA module for `6.1.0-57-686-pae`; the public
image excludes the proprietary payload. [The 1 GiB boot run](https://github.com/BASF2HD/PiTunes-Native/actions/runs/46273032341)
passed BIOS/UEFI, USB playback and remote web checks. Device activation and
frame-rate targets still require the physical Atom.

## Owner-prepared i386 image and Windows output settings

Prepared a private flashable derivative of the smoke-tested `81d7db9` i386
image. Verified the base artifact and its image checksum, preserved its MBR
and root partition, preloaded the locally extracted LP-PHY files onto its FAT
partition, then read all three firmware files back from the completed image.
The owner can flash that image directly. The public GitHub artifact and
repository remain free of the proprietary firmware. Physical connection
remains to be tested.

Windows local audio now enumerates the operating system's playback endpoints
with their availability. It validates endpoint selection before saving it.
The controls support shared and exclusive WASAPI, app software volume,
endpoint hardware volume where reported, and no app attenuation.
Linux appliance audio keeps its existing ALSA options and request contract.

Validation at `b52664d`: both macOS Qt configurations passed CTest, including
the Windows audio settings fixture. Release checks also passed.
[Windows CI](https://github.com/BASF2HD/PiTunes-Native/actions/runs/46288429243)
passed x86 and x64 regression, portable launch, and installer payload and launch
checks. Both downloaded editions passed their checksums and source marker
checks. [Linux CI](https://github.com/BASF2HD/PiTunes-Native/actions/runs/46288429333)
passed. Windows 7 playback and physical USB DAC enumeration remain to be tested.

## Direct3D Cover Flow proof of concept

Added an optional Windows x86 lab using the shared cover geometry and animation
functions. It requests Direct3D 9Ex HAL with software vertex processing, then
Direct3D 9 HAL, then QPainter. Fixed-function texture mapping and three reflection
fade bands run through GPU rasterization. The 21 generated 512 px covers bound
the GPU texture payload to 21 MiB. Rendering stops after settling. F9 records
idle and movement CPU, RAM, presentation wall time, pacing and draw counts.
GPU utilization and physical Atom performance require external measurement.
The lab is isolated from player integration pending the requested physical test.

Lab validation at `f7c01a9` passed Windows x86 compilation and three launch,
bounded recording, and zero-idle-repaint smoke checks in Actions run
46328251584. Both Direct3D paths used Microsoft Basic Render Driver on the
hosted runner. These are software-emulated API checks and establish no physical
GPU speedup. Downloaded ZIP checksum, source marker and x86 PE identity passed.
Existing macOS native contracts passed CTest in 25.60 seconds.
The first lab commit had a MinGW viewport declaration error, corrected before
the successful test package. The regular player package still uses its existing
renderer while the separate lab awaits physical Atom validation.

## Windows player Direct3D integration

After the owner's Atom lab report of scrolling without the earlier CPU spike,
the Windows player now connects shared Direct3D rendering to real album, song
and station artwork and the existing pose retargeting and hit testing. Original
caption drawing is cached into an alpha texture. Texture mapping and reflection
fade run in the fixed-function HAL path. Texture uploads reuse image identities
with a 48 MiB LRU budget. A native Qt child surface presents frames. Qt controls
use sibling native windows above it. The performance monitor identifies the
adapter, driver, backend, texture payload, draw count and fallback reason.
Direct3D 9Ex falls back to 9 and then QPainter on initialization or draw failure.
The Windows offscreen test platform uses QPainter. Physical playback UI,
overlay stacking and frame pacing acceptance remain to be tested on the Atom.

## Atom Direct3D physical report and Windows raster quality

The owner tested integrated player e74f4db on the Intel 945 under Windows 7.
The supplied monitor photo reports Direct3D 9Ex HAL, 56.6 animation FPS,
9.89 ms mean / 32.52 ms peak wall time, 11.5% player CPU and 52.6 MiB RSS.
The owner also reports approximately 30% CPU in other activity and visible
caption/icon degradation. These samples are not a matched iTunes benchmark.

Corrected GPU uploads to pad legacy power-of-two textures and constrain UVs to
the source region, preserving source texels instead of enlarging and shrinking
glyphs and covers. Windows selects scalable Segoe UI with antialiasing. Windows
icons rasterize their vector paths at the requested device size. Physical
quality and CPU comparison still require the owner's next test.

Validation at e4bebe7 passed the local Qt CTest suite (25.82 seconds) and
Windows x86/x64 regression, native-surface animation launch, portable startup,
and installed-payload/startup checks in Actions run 46336112181. Downloads
were checked against their SHA256 sidecars and embedded source identity.
Physical sharpness and matched CPU comparison remain pending.

## Qt control composition above Direct3D

The owner reports a sharp song drawer while caption controls, footer text and
icons remain jagged after e4bebe7. Removed blanket native HWND promotion for
those controls. Windows keeps Qt sibling widgets in the raster backing store
and renders visible stage controls into a cached device-resolution alpha
surface. Direct3D composites that surface after artwork and captions using
premultiplied alpha. Child paint, visibility and geometry changes invalidate
the surface. Capturing the surface suppresses recursive invalidation. Animation
frames reuse it until controls change. Only the Direct3D viewport owns a native
child surface. Physical Windows 7 visual confirmation remains required.

Footer refinement reduces its maximum row width from 520 to 440 logical pixels,
spacing from 6 to 2, and uppercase label weight from 600 to 400 at the same
font size. Album-rail buttons occupy the full inner height with directional
rounded outer corners and one-pixel outer margins, filling their hover area.

Validation at dddd4ea passed local CTest (26.05 seconds), both Windows
architectures' regression and native-surface/portable/installer launch checks
in Actions run 46519056255. The x86 job exercised 20 requested physical-size
and simulated Qt DPR combinations (1, 1.25, 1.5, 2). In every initialized
Direct3D case, reported native client and swap-chain dimensions matched.
The hosted desktop clamped larger windows, with native stage sizes topping
out around 988 by 704 pixels. These tests establish scaling/initialization
consistency within the available desktop, not physical 4K display validation.
Inspected the hosted native-screen captures at 100% and simulated 125%.
The owner must confirm the composition on the Windows 7 Intel driver.
Downloaded x86 setup and portable passed SHA256 and source-marker checks.

## Windows native input regression

The owner reports clicks no longer reach menus or tracks after native sibling
promotion was removed. The Direct3D child HWND now explicitly returns
HTTRANSPARENT for WM_NCHITTEST. Qt's WA_TransparentForMouseEvents alone does not
supply the required native window hit-test behavior in this composition.
Added a Windows demo-only development test that uses OS SendInput to click the
Songs menu, open the drawer, and click its song row. It checks the popup,
drawer visibility and playback request signal. Qt synthetic mouse events
would bypass the native HWND routing and miss this regression.

## Linux graphics capability and driver installation

Removed the Intel GMA/945 family-name rejection from the OpenGL probe. It now
rejects identified software renderers and requires a current OpenGL 2 context
with framebuffer objects. Retained the existing Qt OpenGL/OpenGL ES viewport,
where perspective drawImage operations use the GL paint engine rather than the
CPU per-pixel motion rasterizer. Recorded actual vendor/renderer/version and
fallback reason in the monitor and renderer report. This enables capability-
qualified hardware; it does not prove Atom or Pi frame rates.

Image installation explicitly retains Mesa DRI, GLX and EGL vendor runtimes
under no-recommends and subsequent build-tool autoremove. Debian Bookworm's
i386 libgl1-mesa-dri file list includes i915_dri.so. Linux CPU/memory capability
sampling uses bounded local proc reads. Regression fixtures cover software
renderer detection and preserve eligibility for Intel GMA, V3D and Mali names.

## Atom image and Windows standalone collections

The i386 image from 07fa2f0 built in Actions run 46534030972. Its package
manifest contains libgl1-mesa-dri, libglx-mesa0 and libegl-mesa0 at
22.3.6-1+deb12u2. Run 46726964670 passed 1 GiB BIOS/offline and IA32 UEFI boot,
USB WAV and detected ALSA playback, remote web assets, and MPD operation after
display failure. Performance and audio quality were outside that VM test.
Verified the public download against the artifact and image hashes. Prepared
an owner-local derivative with BCM4312 firmware and verified firmware
readback, raw image checksum, and compressed image round-trip. Physical Wi-Fi,
ALSA, hardware acceleration, CPU and RAM measurements remain unverified.

Windows standalone collections at dd46cb0 use SQLite persistence, a bounded
radio directory request, and a bounded PCM ring buffer fed by an independent
Media Foundation worker. WASAPI still owns audio output. Both Windows
architectures passed the standalone persistence, loopback HTTP radio decoding,
native pointer input and packaging checks in run 46747866970. Native Linux
CI and cross-architecture package checks passed in run 46747867094.

## Validated iTunes 10.7 CoverFlow geometry and dual-rate animation

Ported the validated Apple iTunes 10.7 CoverFlow perspective geometry, dual-rate
exponential animation, stack-safe outside-in painter's order, and extreme
outer-edge fade from NaviGlassPlayer without modifying other settings, chrome,
or audio/backend behavior. Covers now project with true 3D perspective at +/-60
degrees (97% outer front height, ~66.8% inner height, ~60.1% visible width on
slot +/-1, ~13.9% side step, 54% horizon, seamless reflection join). Per-cover
motion uses 8-sample EMA frame smoothing (dt_0 = 0.033 s) with fast yaw decay
(0.4^(15*dt)) and dual-regime spatial x/depth decay (0.7^(15*dt) above 5 px,
0.4^(15*dt) within 5 px), preserving in-flight poses across rapid sweeps and
stopping timers completely at rest. Both QPainter/OpenGL and Windows Direct3D
(D3dShelf) share `coverDrawsBehind()` and `coverEdgeFade()`, eliminating cover
order inversions on fast multi-album jumps while keeping visible side stacks
bright. All 49 native tests passed in both Debug and Release on macOS arm64,
and the updated standalone app was verified locally before triggering Windows
and bootable disk image builds.

Expanded the uniform CoverFlow side stack dynamically to fit wider viewports
(bounded by the artwork cache budget, with Windows scaling the cache up to
32 MiB from available RAM and Direct3D trimming outermost cards if needed to
stay inside the GPU texture budget) while keeping slots 1..8, cover geometry,
and dual-rate animation unchanged. Updated `coverDrawsBehind()` to rank
non-handover, non-selected covers by projected distance from the screen centre
so fast multi-album jumps do not invert stack draw order. Added unit tests in
`NativeTests.cpp` for wide-viewport side slots, edge fade shifting, and
far-target draw order; CI validation pending push.

## Windows transport redraw regression

Removed the transparent Win32 paint style added to the Direct3D child window
with the trackpad input changes. The child remains opaque while native hit
testing and wheel forwarding route input to the Qt controls. The Windows
packaging smoke test now clicks Play, Next Song and Next Album through
`SendInput`, checks for a repaint, and verifies the child window style while
Direct3D is running. Flicker during clicks on the owner's graphics driver
requires a physical retest.

## Atom wireless and hardware volume follow-up

The hardware report recovered from the owner's `a374445` i386 USB shows
the BCM4312 bound to b43 with all three LP-PHY firmware files missing.
It detects the Realtek ALC272 analogue PCM. PC builds verify that the kernel
includes b43, Intel HDA and the Realtek codec driver. The public image retains
the offline firmware importer. The package containing the extracted firmware
stays local to the owner.

PC Audio resolves the boot-selected analogue PCM from MPD's configuration
and exposes its Master and PCM hardware levels alongside the existing port
controls. The boot report includes ALSA playback percentages when available.
Existing hardware levels remain in place at boot. Wireless association and
the physical speaker level require a retest on the Atom.

## Cover Flow alignment with Coverflow-research (9428f12)

Updated native Cover Flow to match the validated findings in
`BASF2HD/Coverflow-research` (`9428f12`):
- **Per-cover hardware Z-buffer (`D3DCMP_LESS` in center transition zone,
  `D3DCMP_ALWAYS` on side stacks):** Added perspective-correct NDC edge depths
  (`leftNdcZ`, `rightNdcZ`) to `projectCover()`, `coverDepthMode()`, and
  outside-in draw ordering (`coverDrawsOutsideIn()`). `D3dShelf` now probes and
  enables an auto depth-stencil buffer (`D24S8` / `D16`), clears Z between
  reflection and face passes, and switches `D3DRS_ZFUNC` per cover while
  keeping overlays unoccluded (`D3DRS_ZENABLE = FALSE`). `CoverFlowWidget`'s
  QPainter/OpenGL path applies the mathematically equivalent 1D pixel-column
  Z-buffer per pass.
- **Unbounded fast-scroll streaming:** Anchored `m_settledIndex` until
  navigation settles, spawning entering covers at their true unbounded slot
  offset from `m_settledIndex` (capped for multi-thousand-album jumps) and
  retargeting active covers without clamping at `±(radius + 1)`, pruning
  off-screen covers once invisible on the same side.
- **Normalized geometry & reflection seam:** Aligned normalized `gapInset` to
  `0.118` (`~59.8%` visible slot ±1 width), capped expanded wide-viewport
  `coverVisibleSideSlots()` at 24 per side (`coverMaxExpandedSideSlots`), and
  aligned the reflection seam opacity to `0.40` (`102/255`).
- Added unit tests in `tests/native/NativeTests.cpp` for `coverDepthMode()`,
  NDC depth ordering/symmetry, and outside-in ordering; Windows/Linux CI and
  image validation triggered via GitHub Actions.

## Windows-only Cover Flow, HiDPI, artwork cache, and session improvements (Coverflow-research 7c370d7)

Implemented the Windows-only engineering improvements from
`BASF2HD/Coverflow-research` (`7c370d7`, `docs/INTEGRATION_GUIDE.md` §6):
- **2-tier persistent disk artwork cache & GPU decode pipeline:** Added a
  persistent 2-tier JPEG thumbnail cache (`64×64` instant fast-scroll tier +
  `320×320` display tier under `%LOCALAPPDATA%\PiTunes\art-cache\`) populated
  on demand and pre-warmed asynchronously after library scan in `Backend.cpp`.
  `ArtworkCache` now skips unused CPU reflection/motion bitmaps on Windows
  Direct3D (`setGpuOnly(true)`), raises decode workers to 4–6, retains finished
  decodes in LRU even when scrolled past, and serves instant `64×64`
  micro-thumbnails via `findMicro()` before Tier-2 upgrades.
- **Windows fast-scroll input & spawn stability:** Locked `m_wheelAxis` on the
  first non-zero wheel packet regardless of magnitude, normalized
  `WM_MOUSEHWHEEL` sign on Windows, stopped forwarding `WM_POINTER*` /
  `WM_GESTURE` alongside `WM_MOUSE*WHEEL` in `D3dViewport::nativeEvent()`, and
  rebased `m_settledIndex` from `qRound(m_visualPosition)` on >64-album jumps
  or mid-flight reversals.
- **HiDPI text/icons & D3D9 texture sharpness:** Enabled
  `Qt::AA_UseHighDpiPixmaps`, `PassThrough` DPI rounding, and an embedded
  `PerMonitorV2` manifest (`native/app/pitunes.manifest` via `pitunes.rc`).
  `D3dShelf` now composites `card.overlay` with `D3DTEXF_POINT` and
  integer-snapped pixel coordinates, builds full mipmap chains for cover quads,
  enables 4×–8× anisotropic filtering, and enables hardware MSAA (with a 1-px
  transparent feather-border fallback when MSAA is unavailable).
- **Windows session & geometry persistence:** Saved and restored window
  geometry/maximized state, active browse tab/filter/sort, selected album, and
  last played track/position (paused via `/api/player/restore`) through
  `QSettings` on Windows.
- Added unit tests in `tests/native/NativeTests.cpp` for GPU-only decode,
  64×64 disk micro-thumbnails, fast-wheel axis locking, and Windows session
  persistence; CI build triggered on `windows-app.yml`.

## Qt 6.7.3 Windows x64 build & UI crispness pass (`e0204b9`)

- Added dual Qt 5 / Qt 6 support (`option(PITUNES_USE_QT6 ... OFF)` in
  `CMakeLists.txt`, keeping Qt 5.15 as the default for Windows x86 / Win7 / Atom
  and all Linux ARM/x86/x64 appliance targets).
- Switched the Windows `x64` package in `.github/workflows/windows-app.yml` to
  **Qt 6.7.3** (`win64_mingw`, MinGW 11.2.0) for native DirectWrite text
  rendering and fractional DPI scaling on Windows 10/11, while keeping Windows
  `x86` on **Qt 5.15.2** (`win32_mingw81`, MinGW 8.1.0) for Windows 7 / Atom.
- Replaced fixed 48×48 raster icon pixmaps in `PlayerIcons.cpp` with a vector
  `PlayerIconEngine` (`QIconEngine`), replaced CSS `border-radius` play circle
  with antialiased `RoundPlayButton`, enabled DirectWrite `PreferNoHinting` on
  Windows, tuned UI font sizes across navigation/drawer/menus/dialogs, and
  hardened D3D9 MSAA + 1-px transparent feather border in `D3dShelf.cpp`.
- Fixed Qt 6 compatibility across `D3dShelf.cpp` (`std::clamp`), `Backend.cpp`
  (MinGW 11.2.0 Media Foundation / WASAPI header order), `SettingsDialog.cpp`
  (`globalPosition()`, `qintptr`), and `NativeTests.cpp` (sending each
  `QMouseEvent` before constructing the next so Qt 6's shared `QEventPoint` is
  not overwritten).
- **Verified CI (`e0204b9`):**
  [Windows app run 48087290905](https://github.com/BASF2HD/PiTunes-Native/actions/runs/48087290905)
  passed both `x86` (Qt 5.15.2, 52/52 tests + portable ZIP + Inno Setup
  installer + DPI sweep) and `x64` (Qt 6.7.3, 52/52 tests + portable ZIP +
  Inno Setup installer + native D3D9 surface & interaction checks). Physical
  Windows 10/11 & Windows 7 visual sharpness verification remains pending on
  real hardware.

## Radio UX, Cover Flow radio artwork, and Songs grouping (`e5783e1`)

- **Internet radio dialog (`RadioDialog.cpp`):** Added station bitrate
  (`kbps`) to each station's detail line, added per-row Play and Save Heart
  action buttons with hover feedback (filled white heart when saved), and
  forwarded full station metadata (`favicon`, `genre`, `country`, `codec`,
  `bitrate`) on playback.
- **Radio Cover Flow artwork & `More → Saved stations`:** Fixed
  `radioArtworkPath()` to accept already-proxied `/api/library/radio/icon?`
  paths, populated radio track metadata (`artist`, `album`/codec+bitrate,
  `artUrl`) in standalone `Backend.cpp` and `CoverFlowWidget::setPlayback()`,
  renamed `More → Radio` to `More → Saved stations`, and switched Cover Flow
  to the radio shelf when playing from `RadioDialog` (prepending an unsaved
  playing station so its logo always renders in Cover Flow).
- **Independent `Songs → Group by album` toggle:** Changed `Group by album` in
  the `Songs` menu from a mutually exclusive scope into a checkable second
  selection that combines with both `All songs` and `Favourite` (grouping
  favourite tracks by album in `LibraryModel` and persisting the toggle in
  Windows session state).
- **Verified CI (`e5783e1`):**
  [Windows app run 48097651283](https://github.com/BASF2HD/PiTunes-Native/actions/runs/48097651283)
  passed both `x64` (Qt 6.7.3) and `x86` (Qt 5.15.2) with 54/54 tests,
  packaging, and installers; Linux `backend`, `amd64`, and `i386` passed in
  [run 48097651420](https://github.com/BASF2HD/PiTunes-Native/actions/runs/48097651420)
  (QEMU `armhf`/`arm64` completing).

## Album rail arrow feedback and unified Local + Navidrome hybrid library

- **Album rail arrow buttons (`MainWindow.cpp`):** Replaced QSS-rounded
  `albumBack`/`albumForward` tool buttons with antialiased `AlbumRailButton`
  controls flush inside `albumRail` (`contentsMargins(0, 0, 0, 0)`), filling
  the outer pill radius cleanly on hover and adding distinct pressed highlight
  and 1 px directional click feedback without sticky focus after mouse clicks.
- **Unified Local + Navidrome (Subsonic / OpenSubsonic) integration:**
  - **Linux appliance backend (`backend/navidrome.py`, `db.py`, `scanner.py`,
    `queries.py`, `playback.py`, `server.py`):** Added Subsonic v1.16.1 salted
    MD5 client, additive SQLite schema v6 (`source`, `remote_id`) preserving
    local numeric album IDs, local-only scan isolation, live source filtering
    (`all` / `local` / `navidrome`), cached cover-art proxying, and loopback
    `/api/navidrome/stream?id=...` proxying into MPD/ALSA so local and
    Navidrome tracks share the exact same audio pipeline.
  - **Standalone C++ backend (`native/backend/Backend.{h,cpp}`):** Added
    Subsonic v1.16.1 sync into the unified SQLite index (`navidrome:` keys),
    live source mode switching, 2-tier disk cover caching for remote covers,
    and async stream buffering into the existing `miniaudio`/WMF/WASAPI audio
    pipeline.
  - **Native UI (`SettingsDialog.{h,cpp}`, `MainWindow.{h,cpp}`):** Added a
    `Navidrome` tab in Application Settings (URL, Username, Password with
    Show/Hide toggle, Library source selector, Connect, Sync now, Disconnect,
    and live sync status) plus live source switching (`All sources` / `Local
    library` / `Navidrome`) in the `Albums` menu without restarting.
- **Local verification:** `tests/test_navidrome.py` and core Python library/playback
  suites passed (18/18 tests). Qt C++ compilation and `NativeTests` require
  GitHub Actions CI (no local Qt/C++ compiler on this host).
- **Verified CI (`7da1cd2`):**
  [Windows app run 48278261074](https://github.com/BASF2HD/PiTunes-Native/actions/runs/48278261074)
  passed `x64` (Qt 6.7.3) and `x86` (Qt 5.15.2);
  [Linux CI run 48278261204](https://github.com/BASF2HD/PiTunes-Native/actions/runs/48278261204)
  passed `backend`, `amd64`, `i386`, `armhf`, and `arm64`;
  [i386 disk image run 48279212476](https://github.com/BASF2HD/PiTunes-Native/actions/runs/48279212476)
  succeeded.
- **Follow-up polish after physical Windows testing:**
  - Enabled `QFont::PreferFullHinting` and opaque `#12151d` page surfaces at
    13 px body / 12 px tab sizes in `SettingsDialog.cpp` for sharp dialog text,
    and set `QStyledItemDelegate` + explicit `:hover`/`:selected` padding on
    `SettingsComboBox` to stop dropdown items shifting right on hover.
  - Grouped multi-singer Navidrome albums by normalized `(title, year)` in both
    `native/backend/Backend.cpp` and `backend/navidrome.py` (merging split
    soundtrack entries into one CoverFlow album while preserving per-track
    singers, covered by `tests/test_navidrome.py`).
  - Pre-warmed the 2-tier persistent disk artwork cache (`64×64` + `320×320`)
    for Navidrome albums in `Backend::warmArtCache()` right after sync so fast
    scrolling uses cached micro-thumbnails just like the local library.
  - Made CoverFlow artwork resolution and RAM cache budgets dynamically
    RAM/CPU/GPU-aware (`HardwareCapabilities::recommendedArtworkTierPx`,
    `recommendedArtworkBudgetMiB`): machines with ≥4 GiB RAM, ≥4 logical CPUs,
    and hardware GPU use `600×600` (JPEG quality 92, up to 96 MiB RAM cache,
    `600/` disk tier, and `size=600` Navidrome/backend requests); mid-tier
    (≥2 GiB, ≥2 CPUs) uses `420×420`; low-RAM Atom/Pi (<2 GiB) retains
    `320×320` and bounded low-memory budgets.
  - Added two-way Navidrome sync for favourite albums/songs (`getStarred2`,
    `star`/`unstar`), playlists (`getPlaylists`, `getPlaylist`,
    `updatePlaylist`), and saved internet radio stations
    (`getInternetRadioStations`, `createInternetRadioStation`) in both
    `native/backend/Backend.cpp` and `backend/navidrome.py` + `userdata.py` +
    `server.py`, preserving all local userdata on sync and disconnect.
  - Added interactive internal-disk installer (`image/pc/boot/install-to-disk.py`,
    `install-to-disk.service`, and GRUB entry `PiTunes (install to internal
    disk)`) conditioned on `pitunes.install=1` so normal boots never touch
    internal storage; filters out live boot USB, mounted disks, removable USB
    drives, and `<4 GiB` disks, requires typed `INSTALL <disk>` confirmation,
    and re-verifies before partitioning (covered by `tests/test_disk_installer.py`).
  - Expanded redistributable Debian `non-free-firmware` Wi-Fi packages in
    `tools/build-pc-image.sh` (`firmware-libertas`, `firmware-ti-connectivity`,
    `firmware-zd1211`, `firmware-ipw2x00`, plus `firmware-mediatek` on `amd64`),
    while retaining legal exclusion of non-redistributable Broadcom `b43`/`wl`
    blobs from public images.

## Native browse menu totals

The Albums, Songs, Artists, Playlists and More dropdowns show a locale-formatted
total alongside the header when a count is available. Albums and Songs follow
the selected scope. Grouped Songs reports tracks. More reports the active
radio, year, genre or rating view. Count requests run when menus open and are
cancelled when they close. The favourite song route accepts `limit=0` for an
indexed count with no track payload in both appliance and standalone builds.

On macOS arm64 with Qt 5.15.19, `ctest --test-dir build/debug --output-on-failure`
passed 50 Qt Test cases and the standalone Release build passed 51 with
`ctest --test-dir build/standalone --output-on-failure`. Both included the
800 × 480 menu contract. The standalone suite also checked its count-only
response. The tests used local changes based on
`7457b8cdb4efd4e4f1a20f1646892ce08acfcaf2`. Python 3.12.16 passed all 61
unit tests. The separate mock Radio Browser probe timed out while searching.
Node v26.13.1 passed 24 browser tests with `node --test tests/*.test.mjs`.
Physical appliance validation was outside this check.

Fast-forwarded the macOS test checkout to `c3daa25735fba5283bd713b744437e7c6e5e68e3`
and reapplied the menu changes alongside the upstream library source picker,
independent song grouping and Saved stations action. The Debug build passed the
Qt menu header, popup handoff and shelf navigation tests. The count query
regression also passed on Python 3.12.16. The rebuilt Cocoa player connected to
the loopback mock library for manual testing.

## Standalone Navidrome sync progress

The macOS player authenticated to Navidrome 0.62.0 but left both counters
at zero while fetching a separate response for each of 4,958 album records.
Standalone sync now uses at most six concurrent album detail requests. Qt
network workers reuse their connections. Settings shows the album list,
album fetch progress, and save phases without using the indexed counters as
fetch progress. A detail request failure leaves the previous index in place.

With local changes based on `c3daa25735fba5283bd713b744437e7c6e5e68e3`,
the rebuilt macOS arm64 standalone app mapped all 4,958 server album records
to 1,692 browsable album groups containing 9,431 tracks. SQLite quick check
passed with zero dangling album mappings. On Qt 5.15.19, the Debug suite
passed 56 cases and standalone Release passed 58. The standalone regression
covered fetch progress and preservation after an HTTP 503. Five Python
Navidrome tests and eight browser menu-count tests passed. Windows and
appliance sync timing were not measured.

## Cover previews during fast scrolling

Cover Flow now prioritizes small artwork for the scroll destination and the
nearby moving covers. Both the raster and Direct3D renderers can keep showing
that artwork while the display-size cover loads after settling. The artwork
request limit still applies to both tiers and the renderers read decoded
previews from memory. Standalone Navidrome fills its persistent thumbnail cache
on a separate single worker. Thumbnail files are keyed by server, account and
cover ID.

Verified on macOS arm64 with Qt 5.15.19 using local changes based on
`c3daa25735fba5283bd713b744437e7c6e5e68e3`. Debug passed 58 Qt Test cases and
standalone Release passed 60. A delayed-artwork fixture verifies the preview
and the upgrade to display size. The fast-jump fixture places the destination
in the first batch of requests. The rebuilt standalone app cached previews
for all 1,692 cover IDs in the live Navidrome library. Sample files had 64 and
320 px long edges. Physical Windows and appliance scrolling were not tested.

## macOS M4A, playback continuation and high-resolution artwork

The standalone Mac player uses Core Audio for M4A decoding, seeking and output.
Its Audio settings show macOS system output. The live Navidrome catalogue on
the development Mac reports 7,534 M4A and 1,897 MP3 tracks.

Standalone manual Next and natural end-of-track share the same queue advance.
Starting an album captures its source, filter and sort independently of later
browsing. The queue retains tracks preceding the selected song. Flat All Songs
uses the backend's full song order. Grouped favourites and playlist tracks
stay within their chosen collection. The appliance API forwards the browse
context and retains it on pause. Standalone More supports the year shelf.

macOS now reports physical memory to the artwork policy. The high tier uses
600 px display art and 256 px previews. Cover Flow uses available full-size art
during movement on that tier and promotes the destination preview while moving.
The budget tiers and smaller previews for low-memory players are retained.

Local changes based on `c3daa25735fba5283bd713b744437e7c6e5e68e3` passed 58
Qt cases in Debug and 61 in standalone Release on macOS arm64 and Qt 5.15.19.
The standalone test generated an AAC M4A with Apple's `afconvert`, decoded it
to a silent sink and covered natural continuation, manual Next, artist and year
scopes, the full song list and an explicit playlist queue. The UI fixture
verified grouped favourites. The 14 Python playback tests and 24 browser tests
passed. The renderer report selected 600 px art, 256 px previews and
full-resolution motion on the development Mac. The rebuilt standalone window
opened the existing Navidrome index and started populating both tiers.

## Persistent full-size artwork during motion

High-tier Cover Flow checks the full-size artwork cache while moving and uses
full 600 px artwork when cached. Cache misses can use the 256 px preview.
Original images smaller than their selected tier retain their original pixels.

The standalone backend warms local and Navidrome artwork from its index
on startup and after library changes. The high tier warms 600 px covers while
the lower tiers warm small previews. The appliance backend also starts a
single background worker on a 600 px warm request from a capable native
client. Cold probes do not download artwork. The appliance now reuses
Navidrome thumbnails from both the canonical and older on-disk names.
Standalone local cache keys include artwork source metadata. Background work
stops when the disk has less than 256 MiB free.

On macOS arm64 with Qt 5.15.19, local changes based on
`c3daa25735fba5283bd713b744437e7c6e5e68e3` passed 59 Debug and 62 standalone
Qt cases. The new tests cover selecting cached full-size covers while moving,
preview fallback, and the standalone background worker. The Python tests
cover continuing past a missing cover and reusing a Navidrome download. With
the rebuilt player idle, its persistent 600 px cache grew from 189 to 485
entries. A newly cached JPEG measured 600 × 600. Windows and appliance
hardware were not used for this run.

## Desktop preview packaging and project page

13 December 2026 (Europe/London). Added the PiTunes Native logo to the
standalone Windows and macOS stage and retained it in the Windows composited
controls. The public project page and README use a screenshot captured from
the macOS arm64 standalone player with a synthetic library. The project page
includes installers and portable ZIPs for both Windows architectures and app
ZIPs for Intel and Apple silicon Macs.

The initial Windows x86 package passed its hosted workflow on `677f8d1`.
Windows x64 and macOS arm64 exposed a dangling Qt 6 JSON reference in the
playback scope test. The test now takes an owning JSON value from the album
object. Desktop packaging uses separate hosted jobs for each architecture.
After the reference fix, the hosted macOS arm64 suite passed playback and
reported a one-frame difference in its idle paint test. The test now waits for
the posted final frame before measuring the idle paint count.
The favourites test also waits for the first save reply before attempting the
second mutation. The arm64 hosted suite passed on `b6cf16b`. Its packaging
step rejected an unsupported `macdeployqt` flag, so deployment now uses the
Qt 6.7.3 command and signs the resulting bundle explicitly.
Mac bundles retain SQLite and launch the extracted app with Cocoa. The
development Mac passed both the extracted demo and synthetic library checks.

Published [Desktop Preview 0.1.0](https://github.com/BASF2HD/PiTunes-Native/releases/tag/desktop-v0.1.0)
from `f93445ed9890e14830bbc447c23d3f3824e6f19c`. Both Windows jobs in
[run 49083538949](https://github.com/BASF2HD/PiTunes-Native/actions/runs/49083538949)
passed regression, installer payload, launch and native input checks. The
hosted Direct3D screenshots show the logo with the software renderer. Both
macOS 15 jobs in [run 49083539551](https://github.com/BASF2HD/PiTunes-Native/actions/runs/49083539551)
passed the regression and extracted-app launch checks. The
[backend and Linux package tests](https://github.com/BASF2HD/PiTunes-Native/actions/runs/49083539537)
also passed. Legacy Windows hardware and physical GPU performance remain
untested. Windows binaries are unsigned. Mac apps use ad hoc signing and
have no Apple notarisation.

Verified the executable architectures, six binary checksums, and all 13
published asset digests. The [project site](https://basf2hd.github.io/PiTunes-Native/)
deployed in [run 49084442889](https://github.com/BASF2HD/PiTunes-Native/actions/runs/49084442889).
The live page, stylesheet and screenshot match the checked-in files, and all
six download links returned HTTP 200.

The GitHub README now opens with the desktop screenshot served by GitHub
Pages. The transparent white splash logo blended into GitHub's light theme.

## macOS Navidrome playback startup

13 December 2026 (Europe/London). The published arm64 process was observed
opening a 39 MiB Navidrome temporary file. Its playback implementation waits
for the whole HTTP response before decoding. The macOS standalone backend now
streams M4A and MP3 songs through AVFoundation and shows a buffering status.
It keeps the selected queue and shares the existing Next and automatic advance
logic. A stream rejected before playback can use the existing download path.
Downloaded tracks now use isolated temporary directories.

On the development Apple silicon Mac, the Qt 5.15.19 and Qt 6.7.3 Cocoa
tests reached 100 ms of playback at 358 ms and 306 ms, respectively, with the
fixture withholding the tail of the M4A file for 4.5 seconds. The test also
covers pause, exact seek, resume, manual Next, automatic continuation and
stop. Both Qt versions passed the offscreen suite and the separate Cocoa
test. The timings are from a loopback fixture with muted output.

The arm64 job in [macOS run 49086699454](https://github.com/BASF2HD/PiTunes-Native/actions/runs/49086699454)
passed the Cocoa playback test and extracted-app smoke checks at `f9eec10`.
Verified the downloaded app's source commit, arm64 executable, bundle
signature, checksum and Cocoa launch on the development Mac. Both
[Windows builds](https://github.com/BASF2HD/PiTunes-Native/actions/runs/49086699433)
also passed regression and packaging checks for the shared backend changes.

## Prepared Navidrome playback and live song details

On the development Mac against its configured HTTPS Navidrome server, a
muted AVFoundation probe reached 100 ms of M4A playback 1.147 s after a cold
start and 0.205 s after preparation. The corresponding MP3 sample took 0.839 s
and 0.616 s. These are two sample tracks and exclude time spent preparing.
The standalone Mac client prepares one selected track or album opener while
idle, releases it after 12 seconds, and reuses it only for the matching song.

Cover Flow keeps the browsed item caption and exposes the active song in the
transport area when the caption shows another item. Album Details updates its
now-playing title independently of its metadata fetch. Standalone controls
use the playback response immediately and poll faster only while buffering.

The appliance Navidrome proxy forwards available bytes without waiting for
each 64 KiB read to fill and disables nginx buffering for that response. The
live HTTP fixture verifies early bytes and preservation of the Range response.
Qt 5 and Qt 6 native suites, including Cocoa prepare/reuse and pause, seek and
advance, passed on the development Mac. Physical Pi and Atom timings remain
to be measured.

Replaced the QSS rounded borders on the album transport seek strip and its
dragging thumb (`AlbumRailFrame` and `AlbumStrip::paintEvent`) with antialiased
`QPainter::drawRoundedRect` geometry matching `RoundPlayButton`, removed the
transport `Now playing` line to restore the previous footer height, and switched
`CoverFlowWidget` playback/caption/inset setters from `update()` to
`requestRepaint()` so GPU viewports repaint immediately when playback starts.
Added immediate Cover Flow (and open Track Drawer) follow when playback advances
to the next album from the currently centred album. Updated the More menu icons
(`SaveDisk` for Saved stations and `Calendar` for Years), relaxed `ArtworkCache`
decoding for `.ico`/size-less logos while retaining the pixel ceiling, and added
radio icon disk caching, HTTP fallback and background Radio Browser favicon
enrichment (verifying candidate logo URLs and falling back to station homepages)
to the standalone backend, and disabled `QScroller::TouchGesture` on macOS lists
so native trackpad scrolling does not stutter against `WheelList`. Replaced the
bottom error bar with a centred dismissible frosted feedback popup that closes
automatically on navigation or playback recovery, and added a safe
`MA_NOT_IMPLEMENTED` seek callback to the miniaudio radio decoder probe. Added
Auto (Dynamic) viewport-responsive caption font sizing in Settings → Font
(with Custom override and fullscreen scaling), and kept `MacTrackPlayer` seek
responsive by reporting the target time while seeking and resuming immediately
with `playImmediatelyAtRate:1.f`. Both Debug and Release built cleanly on macOS
with Qt 5.15.19, and all standalone native tests passed.

## Portrait layout, draggable dialogs, and v0.1.0-preview.1 preparation

13 December 2026 (Europe/London). Polished portrait and desktop UX ahead of the
first unified public preview pre-release (`v0.1.0-preview.1`):

- Reduced footer browse tab text to 8 px, widened the portrait transport row
  (`1:1000:1` stretch with 4 px footer margins), hid the full-view toggle on
  narrow/portrait windows so it does not overlap Settings, and opened the song
  drawer in the bottom space below the caption in portrait mode.
- Tuned `CaptionFontSizes::autoForViewport()` for large and fullscreen viewports,
  refreshed caption layout on `QEvent::WindowStateChange` and `CoverFlowWidget::resizeEvent()`.
- Removed the duplicate Source selector from the Albums menu and restored
  5-second idle snap-back to the playing album when navigating away during playback.
- Converted `RadioDialog` to the same frameless 6 px rounded shell and draggable
  header as `SettingsDialog`, clamped both modals to the parent window, matched
  `QComboBox` dropdown popup typography to the field text, and switched macOS
  modals to `Qt::ApplicationModal` + `show()` with direct 1:1 `move()` dragging
  (avoiding immovable macOS AppKit sheets and `startSystemMove()` stutter).
- Updated `docs/index.html` (GitHub Pages) and `README.md` with download links
  for `v0.1.0-preview.1` (all 4 desktop targets + all 4 appliance OS preview
  images), clearly marked as a public testing pre-release with native OTA
  disabled and physical Pi/hardware validation still open.
- Local validation (macOS arm64, Qt 5.15.19): `build/standalone`, `build/debug`,
  and `build/release` compiled cleanly; `build/standalone/native-tests` passed
  62/62 offscreen (1 Cocoa-only skipped); Cocoa AVFoundation playback test
  (`standaloneMacStartsNavidromeBeforeTheDownloadFinishes`) passed 3/3 (100 ms
  playback in 306 ms); `build/release/native-tests` passed 59/59 offscreen.

## Native 10-band Equalizer and Settings menu quick toggle

25 December 2026 (Europe/London). Added a real-time 10-band graphic equalizer
to the standalone desktop audio engine and Settings UI:

- Implemented `EqualizerSettings` and lock-free `EqualizerProcessor` in
  `native/audio/Equalizer.{h,cpp}`: 10 ISO bands (`31 Hz`–`16 kHz`, Low Shelf +
  8 Peaking `Q=1.41` + High Shelf), `-12` to `+12 dB` in `0.5 dB` steps, preamp
  (`-12` to `+6 dB`), 7 built-in presets, up to 50 custom presets persisted in
  `QSettings`, bit-exact bypass when off, 12 ms dry/wet crossfade, 15 ms
  per-band parameter slewing, and a transparent brick-wall limiter.
- Wired `EqualizerProcessor` directly into `Backend::Data::render()` (local
  files, Internet Radio, Windows playback) and into macOS `MacTrackPlayer`
  (Navidrome M4A/MP3 streaming) via `MTAudioProcessingTap`. Added
  `GET`/`POST /api/audio/equalizer` in `Backend.cpp` and a `supported: false`
  bit-direct response in `backend/server.py` for Linux MPD/ALSA appliances.
- Added an **Equalizer** tab in `SettingsDialog` right after **Audio** with
  antialiased center-zero sliders (double-click to reset to 0 dB), preset
  save/delete/reset controls, and a quick **Equalizer** row with an inline
  **On/Off** toggle directly in the **Settings** popup menu.
- Local validation (macOS arm64, Qt 5.15.19): `build/standalone/native-tests`
  passed 65/65 offscreen (1 Cocoa-only skipped); Cocoa AVFoundation streaming
  test (`standaloneMacStartsNavidromeBeforeTheDownloadFinishes`) passed 3/3
  with `MTAudioProcessingTap`; `build/release/native-tests` passed 62/62;
  targeted Settings menu quick-toggle tests passed 5/5 in both standalone and
  release; `python3.12 -m py_compile backend/server.py` succeeded. Windows/Qt 6
  builds and appliance OS images to be validated in GitHub Actions CI.

## Raw Navidrome streaming, default full volume, white volume slider, and ranked search

26 December 2026 (Europe/London). Improved desktop audio parity and library
search to match NaviGlassPlayer:

- **Navidrome raw streaming & macOS EQ tap reliability:** Added `format=raw` to
  Navidrome `/rest/stream` requests in `native/backend/Backend.cpp` (both play
  and pre-prepare paths) to prevent unwanted server-side lossy transcoding and
  chunked streams without `Content-Length`. Updated `native/backend/MacTrackPlayer.mm`
  to observe both `status` and `tracks`, asynchronously preload `AVAsset`
  `tracks`, and only mark the `MTAudioProcessingTap` attached once
  `item.audioMix` is successfully assigned. Tuned `EqualizerProcessor` limiter
  release (`45 ms`, `2 ms` attack) so brief peaks above `0 dBFS` do not duck
  vocals while keeping bit-exact unity gain below `0 dBFS`.
- **Full default volume, persistence, and white slider styling:** Changed
  standalone default volume from `60` (`-4.44 dB`) to `100` (`0 dB`) with
  `QSettings` persistence (`native/volume`), updated `m_volumeBeforeMute` to
  `100`, generalized `PositionSlider` for vertical click-to-set support, and
  styled `m_volume` with a crisp white active fill (`add-page:vertical`) and
  white thumb matching NaviGlassPlayer.
- **Normalized multi-token ranked search & live results dropdown:** Upgraded
  `/api/search` in `native/backend/Backend.cpp` and `LibraryModel` ranking to
  normalize punctuation/quotes/diacritics/spacing, match multi-token and
  space-collapsed queries across song title, artist, album, album artist, and
  year, and rank exact/prefix/word matches first. Added a compact frosted
  result count and clickable `[Song]` / `[Album]` results list inside
  `MainWindow`'s search panel (single-click focuses cover, double-click or
  Return plays/opens).
- Local validation (macOS arm64, Qt 5.15.19): `build/standalone` CTest passed
  2/2 (`native-contracts` 66/66 passed, 1 Cocoa-only skipped;
  `mac-navidrome-playback` passed); `build/release` CTest verified. Windows/Qt 6
  builds remain to be validated in GitHub Actions CI.

## Dynamic OpenGL / OpenGL ES 2.0 GPU Cover Flow renderer (`GlShelf`)

26 December 2026 (Europe/London). Replaced the `QPainter`-wrapped
`QOpenGLWidget` fallback with a dedicated hardware-accelerated OpenGL 2.1 /
OpenGL ES 2.0 GPU shader renderer for Linux (Raspberry Pi Zero 2 W / Pi 3 `vc4`,
Pi 4 / Pi 5 `v3d`, PC Mesa DRI `i915`/`crocus`/`iris`/`radeonsi`/`nouveau`)
and macOS:

- Implemented `PiTunes::GlShelf` in `native/rendering/GlShelf.{h,cpp}`
  mirroring Windows `D3dShelf`: perspective-correct GPU vertex/fragment shaders
  compatible with both OpenGL ES 2.0 and desktop OpenGL 2.1 / 3.2 Core,
  power-of-two mipmapped `GL_RGBA` textures with 1-px transparent feather
  borders for smooth slanted edges, hardware Z-buffer depth testing, GPU-drawn
  3-band cover reflections (zero CPU reflection generation via
  `ArtworkCache::setGpuOnly(true)`), cached pixel-snapped caption overlay, and
  hardware-adaptive LRU VRAM budgets (`16 MiB` on 512 MiB Pi Zero 2 W,
  `24 MiB` on 1 GiB Atom/Pi 3, `32–96 MiB` on 2+ GiB desktops/Pi 4–5).
- Hardened software renderer detection in `HardwareCapabilities.cpp`
  (`llvmpipe`, `softpipe`, `swrast`, `SwiftShader`, `lavapipe`,
  `Microsoft Basic Render`) so unsupported or software-only Linux/macOS setups
  fall back cleanly to CPU `QPainter` with `setGpuOnly(false)`.
- Added `libgles2` to `scripts/install-native-app.sh` explicit Linux runtime
  packages alongside `libgl1-mesa-dri`, `libglx-mesa0`, and `libegl-mesa0`.
- Added `glShelfDynamicHardwareBudgetAndLiveGpuRender` in
  `tests/native/NativeTests.cpp` validating VRAM budgets, hardware-vs-software
  GPU classification, and live OpenGL shader rendering.
- Local validation (macOS arm64, Qt 5.15.19): `build/standalone` CTest passed
  2/2 (`native-contracts` + `mac-navidrome-playback`), `build/release` CTest
  passed 1/1, live Cocoa GPU test (`glShelfDynamicHardwareBudgetAndLiveGpuRender`)
  passed with hardware depth buffer, and live `--demo --screenshot` visually
  confirmed perspective-correct GPU side covers and reflections. Physical Pi
  (`vc4`/`v3d`) and Intel Atom Linux GPU frame rates remain to be measured on
  hardware.

## Intel Atom i915 OpenGL safety guard and PC input stack hardening

26 December 2026 (Europe/London). Following physical Intel Atom N280 USB boot
feedback (`3875ad7`: keyboard worked in GRUB, keyboard and trackpad stopped
responding after booting into the graphical session):

- Added `isLegacyFixedFunctionGlRenderer()` in `HardwareCapabilities.{h,cpp}`
  so legacy Intel Gen3 GPUs without hardware vertex shaders (`i915`, `915g`,
  `945g`, `GMA 900/950/3150`, `Pineview`, `G33`) fall back cleanly to
  `QPainter` instead of running `GlShelf` over Mesa `i915g` + `xserver-xorg-video-intel`
  DRI2 (overrideable via `PITUNES_FORCE_GL=1`). Raspberry Pi `vc4`/`v3d` and
  modern desktop GPUs keep `GlShelf` enabled.
- Changed `GlViewport` on Linux X11 to use a 16-bit depth buffer and
  `setSwapInterval(0)` so `QOpenGLWidget` FBO presentation never blocks X11
  input events on DRI2 vblank waits.
- Updated `scripts/pitunes-native-session.sh` to export `PITUNES_SOFTWARE_RENDER=1`
  when `pitunes.safe-graphics=1` is present in `/proc/cmdline` so safe graphics
  skips OpenGL probing completely.
- Added `xserver-xorg-input-evdev` and `xserver-xorg-legacy` to
  `tools/build-pc-image.sh`, explicit `evdev`/`psmouse`/`usbhid`/`hid_generic`
  loading in `/etc/modules-load.d/pitunes-input.conf`, `i8042.nomux=1 i8042.reset=1`
  to the `PiTunes (compatible graphics)` GRUB entry in `image/pc/boot/configure.sh`,
  and sanitized `/proc/bus/input/devices` + `i8042`/`gpu-hang` diagnostics in
  `image/pc/boot/hardware-report.py`.
- Local validation: `python3.12 -m unittest` passed 25/25 (`test_atom_hardware`,
  `test_disk_installer`, `test_native_staging`, `test_native_policy`),
  `build/release` CTest passed 1/1, `build/standalone` CTest passed 2/2, and
  live Cocoa `glShelfDynamicHardwareBudgetAndLiveGpuRender` passed 3/3.
  Physical Atom retest pending on the rebuilt `i386` image.

### Physical Atom N280 retest (`f89f37c`) and `GlShelf` optimization for `i915`

26 December 2026 (Europe/London). Physical Intel Atom N280 (`i915 (chipset: 945GME)`)
boot of `f89f37c` confirmed keyboard recovery and captured live metrics:
`QPainter` fallback ran at `13.8 FPS` (`avg 50.28 ms`, `peak 56.00 ms`,
`Faces 26.64 ms`, `reflections 20.33 ms`, `48.8%` CPU), and the touchpad paused
intermittently. Re-enabled `GlShelf` for `i915 (chipset: 945GME)` with
`i915`-safe GPU paths matching Windows `D3dShelf`:

- Replaced GPU `glGenerateMipmap()` with CPU 2×2 box-filter mipmap uploads
  (`glTexImage2D` per mip level) so legacy Mesa `i915g` never hits FBO blit
  hangs while keeping crisp mipmapped side covers.
- Batched all cover face and reflection geometry into a single `glBufferData()`
  upload per frame (eliminating ~25 per-card GEM buffer allocations per frame
  on `i915` and Raspberry Pi `vc4`), using `GL_LINEAR_MIPMAP_NEAREST` and `1×`
  anisotropy on legacy Gen3 `i915` for higher fillrate.
- Kept Linux X11 `setSwapInterval(0)` and 16-bit depth, plus `GL_OUT_OF_MEMORY`
  first-frame fallback and `PiTunes (compatible graphics)` safe-mode override.
- Added `Option "DisableWhileTyping" "false"` and `Option "TappingDrag" "on"`
  to `/etc/X11/xorg.conf.d/90-pitunes-touchpad.conf` to prevent `libinput` from
  pausing touchpad input after keystrokes.

### Physical Atom N280 GPU verification (`522d74d`), swap pacing, TearFree, BCM4312 `wl` fix, and Linux 10-band EQ

26 December 2026 (Europe/London). Physical Intel Atom N280 test of `522d74d`
confirmed hardware `OpenGL GPU` rendering on `i915 (chipset: 945GME)` with
`avg 2.87 ms` / `peak 7.24 ms` draw time (down from `50.28 ms` on `QPainter`)
and `21.9%` total CPU (down from `52.2%`), while identifying three concrete
issues now fixed:

- **60 FPS frame pacing & Intel `TearFree`:** Connected `QOpenGLWidget::frameSwapped`
  to `CoverFlowWidget::scheduleNextFrame()` instead of scheduling mid-`paintGL()`
  (which previously doubled the frame interval to ~35.9 FPS despite `2.87 ms`
  draw times), and added `/etc/X11/xorg.conf.d/20-pitunes-intel.conf`
  (`OutputClass`, `MatchDriver "i915"`, `Option "TearFree" "true"`) on `i386`
  to eliminate horizontal tearing ("wavy covers") during scrolling.
- **Broadcom BCM4312 `INSTALL-WL` bug fix:** Fixed missing `.strip()` calls on
  `modinfo` output in `image/pc/boot/hardware-report.py` (`install_wl()` and
  `configure_bcm4312()`, where `"wl\n" != "wl"` rejected valid `wl.ko` imports),
  unloaded conflicting `b43`/`bcma`/`ssb` modules before `modprobe wl`, and
  unblocked `rfkill` Wi-Fi on activation.
- **Linux appliance 10-band graphic Equalizer:** Installed `libasound2-plugin-equal`
  + `caps` (`Eq10X2`) in `install.sh`, configured `pitunes_equal` in
  `configure-mpd.sh` + `backend/pc_audio_boot.py` alongside a bit-direct
  `ALSA default` primary output, and implemented `backend/equalizer.py` wired
  to `/api/audio/equalizer` (switching MPD outputs via `disableoutput`/`enableoutput`
  without restarting MPD, applying real-time 10-band + preamp adjustments via
  `amixer -D pitunes_equal`, and persisting custom presets in `/etc/pitunes/equalizer.json`).

### Physical Atom N280 Wi-Fi confirmation (`02a6dd5`) and `GlShelf` NPOT + `DRI 3` + `cpufreq` tuning

27 December 2026 (Europe/London). Physical Atom N280 test of `02a6dd5` confirmed
Broadcom BCM4312 Wi-Fi working and smooth tearing-free GPU scrolling, while
exposing three FPS bottlenecks on the `945GME` (`27.1 FPS`, `avg 6.42 ms`,
`peak 24.46 ms`, `Textures 24.2 MiB · draws 35`, `CPU 997 MHz`):

- Enabled exact non-power-of-two (`GL_ARB_texture_non_power_of_two` /
  `GL_OES_texture_npot`) textures in `GlShelf.cpp` (~2.5× less VRAM and upload
  bandwidth than `512×512` POT padding) and raised the 1 GiB texture cache
  budget from `24 MiB` to `48 MiB` (matching Windows `D3dShelf`) to eliminate
  mid-scroll texture eviction thrashing.
- Switched `20-pitunes-intel.conf` on `i386` from SNA `TearFree` shadow-copy
  blitting to zero-copy `Option "DRI" "3"` + `Option "SwapbuffersWait" "true"`,
  restored `setSwapInterval(1)` paired with `frameSwapped()` and a 4 ms vblank
  timer-slack margin in `CoverFlowWidget::scheduleNextFrame()`.
- Added `pitunes-pc-cpufreq.service` (`image/pc/boot/cpufreq-tune.service`) to
  lower `ondemand/up_threshold` to `25%` (`sampling_down_factor=5`) when
  present, preserving idle downclocking and hardware thermal limits while
  letting the Atom boost above `997 MHz` during GPU-assisted scrolling.

## Cloud (Google Drive, OneDrive) and NAS (SMB) music sources

27 December 2026 (Europe/London). Added NaviGlassPlayer-style read-only cloud
and NAS music sources across both Linux appliances (Pi / PC) and standalone
desktop apps (macOS / Windows):

- **Linux OS backend (`backend/cloud_sources.py`, `backend/server.py`, `install.sh`):**
  Installed `rclone` + `fuse3` (with `user_allow_other` in `/etc/fuse.conf`),
  implemented `/api/sources`, `/api/sources/oauth/start`,
  `/api/sources/oauth/callback`, `/api/sources/nas`, `/api/sources/remote-contents`,
  `/api/sources/activate`, and `/api/sources/remove`. Supports Google Drive
  (`drive.readonly`), OneDrive (`Files.Read offline_access` with Microsoft Graph
  main-drive selection and account deduplication), and SMB NAS (obscured
  passwords + connectivity probe). Streams directly by default via read-only
  `rclone mount --vfs-cache-mode minimal` (auto-remounted on startup), with
  optional local copy (`rclone copy`) progress tracking.
- **Standalone desktop backend (`native/backend/CloudSources.{h,cpp}`, `Backend.cpp`):**
  Implemented the matching C++ `CloudSources` manager with local browser OAuth
  for Google Drive & OneDrive, headless token paste fallback, SMB NAS browsing,
  macOS FUSE-free `rclone nfsmount` direct streaming, Windows/Linux `rclone mount`,
  and optional local copy mode.
- **Unified Settings UI (`native/ui/SettingsDialog.cpp`):**
  Added the **Sources** tab on both standalone and appliance builds with
  provider switching (Google Drive, OneDrive, NAS SMB, plus Linux kernel
  SMB/NFS mount on appliances), connected sources list, interactive remote
  folder browser (`Root`/`Up`/`Refresh` + audio count), and default direct
  streaming with optional "Copy music to local storage" toggle.
- **Validation:** `bash -n install.sh tools/package-macos-app.sh`, `py_compile`,
  33/33 Python tests (including 5 `tests/test_cloud_sources.py` tests and
  `test_native_staging` patch verification), `build/release` (`native-contracts`),
  and `build/standalone` (`native-contracts` + `mac-navidrome-playback`) all
  passed locally.
- **Zero-setup packaging & UX polish:** Bundled SHA-256 verified MIT-licensed
  `rclone v1.69.1` directly inside macOS (`Contents/MacOS/rclone`) and Windows
  (`PiTunes/rclone.exe`) packages so users never install external tools.
  Removed copy-to-local mode and headless token UI (read-only direct streaming
  with normal browser Google/Microsoft sign-in only), fixed transparent
  container styling, compacted `Connected` into a single-line dropdown matching
  other inputs, and styled combo-box scrollbars for small screens.
- **Direct Settings menu & single-section modals:** Moved every settings section
  (`Font`, `Library`, `Navidrome`, `Sources`, `Audio`, `Equalizer` with quick
  On/Off toggle, `Network` on Linux appliances, and `System`) directly into the
  **Settings** popup menu with matching vector icons (`PlayerIcons.cpp`),
  opening each item as a clean single-section modal with the tab bar hidden for
  instant 1-click access and extra vertical space on small screens.
- **Zero-mount desktop HTTP streaming & instant startup:** Replaced desktop
  kernel mounts (`rclone nfsmount` on macOS and WinFsp `rclone mount` on
  Windows) with pure userspace `rclone serve http` on localhost + fast recursive
  `lsjson` SQLite indexing (`cloud:<id>/<path>`) and on-demand HTTP artwork
  caching/playback (`Backend.cpp`, `CloudSources.cpp`). Eliminates macOS stale
  NFS deadlocks, removes the WinFsp requirement on Windows, auto-heals legacy
  `cloud-sources/` prefs, and restores instant (~0.4 s) desktop app startup.
