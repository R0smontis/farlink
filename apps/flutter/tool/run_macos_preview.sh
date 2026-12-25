#!/bin/bash
# Separate product name, bundle defaults and mock data, with Flutter hot reload.
set -eu
cd "$(dirname "$0")/.."
export XCODE_XCCONFIG_FILE="$PWD/tool/preview/Preview.xcconfig"
export FARLINK_HEADLESS_TEST=1
export DEVELOPER_DIR="${DEVELOPER_DIR:-/Applications/Xcode.app/Contents/Developer}"
exec flutter run -d macos --debug -t tool/macos_preview.dart \
  --dart-define="PREVIEW_MEDIA=$PWD/.dart_tool/preview-media" "$@"
