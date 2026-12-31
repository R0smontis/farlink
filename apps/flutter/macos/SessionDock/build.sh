#!/bin/bash
set -euo pipefail

# Sign a standalone executable. A signature for the executable of a nested
# .app would depend on the original Info.plist and resource seal. SessionDock
# runs an identical copy with the device's name, without any runtime signing.
helper="$TARGET_BUILD_DIR/$CONTENTS_FOLDER_PATH/Helpers/FarlinkControl"
mkdir -p "$(dirname "$helper")"
flags=()
for arch in $ARCHS; do flags+=(-arch "$arch"); done
xcrun --sdk macosx clang "${flags[@]}" -isysroot "$SDKROOT" \
  -mmacosx-version-min="$MACOSX_DEPLOYMENT_TARGET" -fobjc-arc -Os \
  -framework Cocoa "$SRCROOT/SessionDock/main.m" -o "$helper"
/usr/bin/codesign --force --sign "${EXPANDED_CODE_SIGN_IDENTITY:--}" \
  --identifier "$PRODUCT_BUNDLE_IDENTIFIER.Control" "$helper"
