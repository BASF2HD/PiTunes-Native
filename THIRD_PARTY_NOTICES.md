# Third-Party Notices

The Repeat, Repeat-1, and Shuffle SVG icons in `frontend/index.html` use the
official [Lucide](https://github.com/lucide-icons/lucide/tree/main/icons) paths.

## Lucide ISC License

Copyright (c) 2026 Lucide Icons and Contributors

Permission to use, copy, modify, and/or distribute this software for any
purpose with or without fee is hereby granted, provided that the above
copyright notice and this permission notice appear in all copies.

THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.

## Native Qt dependencies

The native application dynamically links Qt 5 or Qt 6 under the applicable
LGPLv3/GPL/commercial licenses. Modules include Core, GUI, Widgets, Network,
Concurrent, SVG, SQL for the standalone library, and Test for regression checks.
The Qt 6 build also links OpenGL and OpenGLWidgets. See
https://www.qt.io/licensing/open-source-lgpl-obligations.
Distributions must retain Qt notices, corresponding-source availability and the
ability to replace/relink LGPL libraries. No static Qt build is shipped here.

The remote interface retains original Three.js (MIT) and GSAP vendor headers.
Review their exact bundled-version licensing before publishing images; retaining
headers alone is not a completed third-party distribution audit.

The standalone Windows and macOS packages also include:

- miniaudio 0.11.23 under the MIT No Attribution option provided upstream.
  Source and licence: https://github.com/mackron/miniaudio/tree/0.11.23
- TagLib 1.13.1 under its MPL 1.1 option. The source is fetched unmodified
  from https://github.com/taglib/taglib/tree/v1.13.1 and the portable build
  includes both upstream licence texts.
- Qt 5.15.2 for Windows x86 and Qt 6.7.3 for Windows x64 and both macOS
  architectures. The Windows packages include the matching MinGW runtime DLLs.
  Qt modules can be replaced with compatible versions. Corresponding Qt source
  is at https://download.qt.io/archive/qt/5.15/5.15.2/single/ and
  https://download.qt.io/archive/qt/6.7/6.7.3/single/.
- rclone 1.69.1 under the MIT License for built-in read-only Google Drive,
  OneDrive, and SMB NAS browsing and direct streaming. Source and licence:
  https://github.com/rclone/rclone/tree/v1.69.1.
