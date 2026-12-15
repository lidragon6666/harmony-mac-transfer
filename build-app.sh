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
mkdir -p "$MACOS_DIR" "$FRAMEWORKS_DIR" "$CONTENTS_DIR/Resources"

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
    <key>CFBundleIconFile</key>
    <string>AppIcon</string>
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

# App icon: decode source image, build .icns with sips + iconutil
if [ -f "$ROOT_DIR/assets/icon.jpg.b64" ]; then
    ICONSET="$(mktemp -d)/AppIcon.iconset"
    mkdir -p "$ICONSET"
    base64 -D -i "$ROOT_DIR/assets/icon.jpg.b64" -o "$ICONSET/icon_512x512@2x.jpg"
    sips -s format png "$ICONSET/icon_512x512@2x.jpg" --out "$ICONSET/icon_512x512@2x.png" >/dev/null
    rm "$ICONSET/icon_512x512@2x.jpg"
    for size in 16 32 128 256 512; do
        sips -z $size $size "$ICONSET/icon_512x512@2x.png" \
            --out "$ICONSET/icon_${size}x${size}.png" >/dev/null
        double=$((size * 2))
        sips -z $double $double "$ICONSET/icon_512x512@2x.png" \
            --out "$ICONSET/icon_${size}x${size}@2x.png" >/dev/null
    done
    iconutil -c icns "$ICONSET" -o "$CONTENTS_DIR/Resources/AppIcon.icns"
fi

codesign --force --deep --sign - "$APP_DIR"

echo "Built: $APP_DIR"
echo "Open with: open \"$APP_DIR\""
