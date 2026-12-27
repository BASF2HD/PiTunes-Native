#!/usr/bin/env bash
set -euo pipefail

binary=$1
qt=$2
arch=$3
build=$4
output=$5
case "$arch" in
    x86_64|arm64) ;;
    *) echo "Unsupported package architecture: $arch" >&2; exit 2 ;;
esac
test "$(lipo -archs "$binary")" = "$arch"

mkdir -p "$output"
app="$output/PiTunes Native.app"
test ! -e "$app"
resources="$app/Contents/Resources"
mkdir -p "$app/Contents/MacOS" "$resources/licenses/"{qt,taglib,miniaudio,rclone}
install -m 755 "$binary" "$app/Contents/MacOS/pitunes-native"

# Bundle MIT-licensed rclone for zero-setup Google Drive, OneDrive, and SMB streaming.
RCLONE_VERSION="1.69.1"
if [ "$arch" = "arm64" ]; then
    rclone_arch="arm64"
    rclone_sha256="09b42295c30ba6b41a0d9c6741e4b5769de9ddecf5069f93c33f01bb46caa228"
else
    rclone_arch="amd64"
    rclone_sha256="ebe1d5e13b0255605becfafbfa7c1809bc985272bcea0b342675c7e29c57629b"
fi
rclone_tmp="$output/rclone-pkg"
mkdir -p "$rclone_tmp"
curl --fail --silent --show-error --location --retry 3 \
    "https://downloads.rclone.org/v${RCLONE_VERSION}/rclone-v${RCLONE_VERSION}-osx-${rclone_arch}.zip" \
    -o "$rclone_tmp/rclone.zip"
echo "${rclone_sha256}  $rclone_tmp/rclone.zip" | shasum -a 256 -c -
ditto -x -k "$rclone_tmp/rclone.zip" "$rclone_tmp"
install -m 755 "$rclone_tmp/rclone-v${RCLONE_VERSION}-osx-${rclone_arch}/rclone" "$app/Contents/MacOS/rclone"
curl --fail --silent --show-error --location --retry 3 \
    "https://raw.githubusercontent.com/rclone/rclone/v${RCLONE_VERSION}/COPYING" \
    -o "$resources/licenses/rclone/COPYING"
rm -rf "$rclone_tmp"
cat > "$app/Contents/Info.plist" <<'EOF'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
  <key>CFBundleIdentifier</key><string>io.github.basf2hd.pitunes-native</string>
  <key>CFBundleName</key><string>PiTunes Native</string>
  <key>CFBundleDisplayName</key><string>PiTunes Native</string>
  <key>CFBundlePackageType</key><string>APPL</string>
  <key>CFBundleExecutable</key><string>pitunes-native</string>
  <key>CFBundleIconFile</key><string>PiTunes.icns</string>
  <key>CFBundleShortVersionString</key><string>0.1.0</string>
  <key>CFBundleVersion</key><string>0.1.0</string>
  <key>LSMinimumSystemVersion</key><string>13.0</string>
  <key>NSHighResolutionCapable</key><true/>
</dict>
</plist>
EOF
plutil -lint "$app/Contents/Info.plist"

iconset="$output/PiTunes.iconset"
mkdir "$iconset"
for edge in 16 32 128 256 512; do
    sips -z "$edge" "$edge" frontend/assets/pitunes-icon-512.png --out "$iconset/icon_${edge}x${edge}.png" >/dev/null
    if [ "$edge" -lt 512 ]; then
        double=$((2 * edge))
        sips -z "$double" "$double" frontend/assets/pitunes-icon-512.png --out "$iconset/icon_${edge}x${edge}@2x.png" >/dev/null
    fi
done
iconutil -c icns -o "$resources/PiTunes.icns" "$iconset"

cp LICENSE THIRD_PARTY_NOTICES.md "$resources/"
cp "$build"/_deps/taglib-src/COPYING.* "$resources/licenses/taglib/"
cp "$build/_deps/miniaudio-src/LICENSE" "$resources/licenses/miniaudio/"
for license in LGPL-3.0-only GPL-3.0-only; do
    curl --fail --silent --show-error --location --retry 3 \
        "https://raw.githubusercontent.com/qt/qtbase/v${QT_VERSION:-6.7.3}/LICENSES/$license.txt" \
        -o "$resources/licenses/qt/$license.txt"
done
git rev-parse HEAD > "$resources/BUILD.txt"

# Qt's ODBC and PostgreSQL plugins require libraries outside the app bundle.
"$qt/bin/macdeployqt" "$app" -always-overwrite -appstore-compliant
test -f "$app/Contents/PlugIns/platforms/libqcocoa.dylib"
test -f "$app/Contents/PlugIns/sqldrivers/libqsqlite.dylib"
find "$app/Contents/PlugIns/sqldrivers" -type f ! -name libqsqlite.dylib -delete
while IFS= read -r -d '' item; do
    if file "$item" | grep -q 'Mach-O'; then
        lipo "$item" -verify_arch "$arch"
        if otool -L "$item" | tail -n +2 | grep -E '^[[:space:]]+/(opt|usr/local|Users)/'; then
            echo "External dependency in $item" >&2
            exit 1
        fi
    fi
done < <(find "$app/Contents" -type f -print0)
codesign --force --deep --sign - "$app"
codesign --verify --deep --strict "$app"

archive="$output/PiTunes-macOS-$arch.zip"
ditto -c -k --keepParent "$app" "$archive"
(cd "$output" && shasum -a 256 "PiTunes-macOS-$arch.zip" > "PiTunes-macOS-$arch.zip.sha256")
mkdir "$output/smoke"
ditto -x -k "$archive" "$output/smoke"
codesign --verify --deep --strict "$output/smoke/PiTunes Native.app"
env -u QT_PLUGIN_PATH -u DYLD_FRAMEWORK_PATH QT_QPA_PLATFORM=cocoa \
    "$output/smoke/PiTunes Native.app/Contents/MacOS/pitunes-native" \
    --demo --window-size 1024x600 --screenshot "$output/package-smoke.png"
test -s "$output/package-smoke.png"
