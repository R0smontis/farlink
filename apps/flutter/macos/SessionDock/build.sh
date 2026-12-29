#!/bin/bash
set -euo pipefail

# This helper has no Flutter engine, plug-ins, network or privacy entitlements.
# Build the same slices as Runner (including universal development builds).
app="$TARGET_BUILD_DIR/$CONTENTS_FOLDER_PATH/Helpers/FarlinkControl.app"
contents="$app/Contents"
mkdir -p "$contents/MacOS" "$contents/Resources"
flags=()
for arch in $ARCHS; do flags+=(-arch "$arch"); done
xcrun --sdk macosx clang "${flags[@]}" -isysroot "$SDKROOT" \
  -mmacosx-version-min="$MACOSX_DEPLOYMENT_TARGET" -fobjc-arc -Os \
  -framework Cocoa "$SRCROOT/SessionDock/main.m" -o "$contents/MacOS/FarlinkControl"
cp "$TARGET_BUILD_DIR/$UNLOCALIZED_RESOURCES_FOLDER_PATH/AppIcon.icns" "$contents/Resources/"
cat > "$contents/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
  <key>CFBundleExecutable</key><string>FarlinkControl</string>
  <key>CFBundleIdentifier</key><string>$PRODUCT_BUNDLE_IDENTIFIER.Control</string>
  <key>CFBundleDisplayName</key><string>Farlink 远控</string>
  <key>CFBundleName</key><string>Farlink 远控</string>
  <key>CFBundleIconFile</key><string>AppIcon.icns</string>
  <key>CFBundlePackageType</key><string>APPL</string>
  <key>CFBundleVersion</key><string>1</string>
  <key>CFBundleShortVersionString</key><string>1.0</string>
  <key>LSMinimumSystemVersion</key><string>$MACOSX_DEPLOYMENT_TARGET</string>
</dict>
</plist>
PLIST
/usr/bin/codesign --force --sign "${EXPANDED_CODE_SIGN_IDENTITY:--}" "$app"
