# Rendering and Windows composition

The native player shares CoverFlowGeometry and elapsed-time animation across
rendering paths. Linux, Raspberry Pi and macOS retain their existing paths.
Windows selects Direct3D 9Ex, Direct3D 9, then QPainter. Device creation requests
HAL rasterization with software vertex processing for legacy hardware.
The renderer uploads artwork once per image identity and draws perspective
faces and reflection fade bands using the fixed-function pipeline.

## Regression investigation

The pre-GPU baseline is b52664d. Integrated e74f4db introduced a native child
viewport and promoted every direct stage child to a native HWND. The owner
reports degraded caption/footer controls with a sharp drawer. The e4bebe7
font and icon changes did not resolve that report. The UI uses independent Qt
surfaces, so the drawer report narrows the affected composition path. It cannot
establish the exact driver-level failure from photographs alone.

Source inspection found two concrete changes in the affected path. Qt control
children were promoted to native windows, and initial texture upload stretched
images to power-of-two sizes. The latter was removed in e4bebe7. Native-sibling
promotion was removed in 9a0bb7a. A hosted native-surface screenshot at 4386a53
shows sharp controls after composition. Physical Windows 7 confirmation remains
required. Neither suspected mechanism alone is proven as the complete physical
root cause.

## Qt control composition

Qt 5 Widgets paints controls into its raster backing store. A native Direct3D
child surface has independent Windows stacking, so ordinary alien widgets
cannot simply paint above it. The current integration renders visible stage
controls into a cached premultiplied alpha image at stage DPR, then composites
that image one-to-one above Cover Flow. This uses Qt's ordinary widget paint
code and original icon assets. Main application fonts and icon code have been
restored to the pre-GPU baseline. No font-size or layout workaround is applied.

Capture occurs only after control paint, geometry or visibility changes.
Capture suppresses recursive invalidation. Animation reuses the control image.
The caption uses its existing QPainter text code in a physical-size alpha
surface. Textures are padded to supported power-of-two sizes without resampling.
UV coordinates exclude padding, and premultiplied blending preserves edge alpha.

## Capabilities and diagnostics

HardwareCapabilities captures OS, CPU architecture/model/features, logical
processors, total/available memory and display properties using local APIs.
Direct3D adds the actual selected adapter, driver, API initialization result,
texture limits/format support, native HWND client size and swap-chain size.
No GPU family allowlist is used. The report labels the requested HAL device and
known software driver explicitly. Reliable GPU utilization is unavailable.

System memory and display properties are refreshed when a device is created,
including a viewport size or DPR change. Texture budgets use available memory
with bounded limits. This is a Windows-first capability implementation.
Additional graphics APIs and physical platform acceptance remain pending.

The development --render-report option records these capabilities and a
Windows desktop capture. The regular monitor reports FPS, frame wall time,
CPU, memory, adapter and backend. Frame wall time includes presentation waits.

## Validation limits

The owner supplied physical 1024x600 Windows 7 evidence for the original
regression and Direct3D acceleration. Hosted Windows tests cover compilation,
native surface launch and screenshots using Microsoft Basic Render Driver.
Qt scale-factor tests simulate pixel ratios, and do not establish Windows
Control Panel scaling behavior or physical 4K monitor support. The requested
resolution/DPI matrix and iTunes CPU comparison require those environments.

At dddd4ea, the hosted x86 job exercised all 20 requested size/Qt-scale
combinations and recorded matching swap-chain/native-client dimensions.
The hosted desktop clamped large windows, so effective stage sizes were at
most approximately 988x704 pixels. This limits the result to initialization,
pixel ratio and native composition checks within that desktop. Actual
720p/1080p/1440p/4K and Windows system DPI settings need physical validation.
The captured 100% and simulated 125% images were visually inspected.
