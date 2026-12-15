#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$ROOT_DIR"

swift build -c release

APP_DIR="$ROOT_DIR/build/HarmonyTransfer.app"
CONTENTS_DIR="$APP_DIR/Contents"
MACOS_DIR="$CONTENTS_DIR/MacOS"
FRAMEWORKS_DIR="$CONTENTS_DIR/Frameworks"

rm -rf "$APP_DIR"
mkdir -p "$MACOS_DIR" "$FRAMEWORKS_DIR"

cp ".build/release/HarmonyTransfer" "$MACOS_DIR/HarmonyTransfer"
cp "/opt/homebrew/lib/libusb-1.0.0.dylib" \
   "$FRAMEWORKS_DIR/libusb-1.0.0.dylib"

cat > "$CONTENTS_DIR/Info.plist" <<'PLIST'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN"
  "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>CFBundleName</key>
    <string>HarmonyTransfer</string>
    <key>CFBundleDisplayName</key>
    <string>HarmonyTransfer</string>
    <key>CFBundleIdentifier</key>
    <string>com.lidragon6666.harmonytransfer</string>
    <key>CFBundleExecutable</key>
    <string>HarmonyTransfer</string>
    <key>CFBundlePackageType</key>
    <string>APPL</string>
    <key>CFBundleVersion</key>
    <string>1</string>
    <key>CFBundleShortVersionString</key>
    <string>1.0</string>
    <key>LSMinimumSystemVersion</key>
    <string>14.0</string>
    <key>NSHighResolutionCapable</key>
    <true/>
</dict>
</plist>
PLIST

install_name_tool -change \
    "/opt/homebrew/lib/libusb-1.0.0.dylib" \
    "@executable_path/../Frameworks/libusb-1.0.0.dylib" \
    "$MACOS_DIR/HarmonyTransfer" 2>/dev/null || true

install_name_tool -change \
    "/opt/homebrew/opt/libusb/lib/libusb-1.0.0.dylib" \
    "@executable_path/../Frameworks/libusb-1.0.0.dylib" \
    "$MACOS_DIR/HarmonyTransfer" 2>/dev/null || true

install_name_tool -id \
    "@executable_path/../Frameworks/libusb-1.0.0.dylib" \
    "$FRAMEWORKS_DIR/libusb-1.0.0.dylib"

codesign --force --deep --sign - "$APP_DIR"

echo "Built: $APP_DIR"
echo "Open with: open \"$APP_DIR\""
