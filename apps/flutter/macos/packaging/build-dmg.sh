#!/bin/bash
# Usage: path/to/venv/bin/python -m pip install --require-hashes -r requirements.txt
#        PYTHON=path/to/venv/bin/python bash build-dmg.sh Farlink.app output.dmg
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
app=$1
out=$2
[[ -f "$app/Contents/Info.plist" && "$out" == *.dmg ]]
python=${PYTHON:-python3}
work=$(mktemp -d "${TMPDIR:-/tmp}/farlink.dmg.XXXXXXXX")
mount="$work/volume"
mounted=false
cleanup() {
  # Never recurse into an image that didn't unmount successfully.
  if $mounted; then hdiutil detach "$mount" >/dev/null || return 1; fi
  rm -rf "$work"
}
trap cleanup EXIT
mkdir "$work/source" "$mount"
ditto "$app" "$work/source/Farlink.app"
ln -s /Applications "$work/source/Applications"
xcrun swift "$here/background.swift" "$work"
tiffutil -cathidpicheck "$work/background.png" "$work/background@2x.png" -out "$work/source/.background.tiff"
cp "$here/../../../desktop/resources/macos/farlink.icns" "$work/source/.VolumeIcon.icns"
hdiutil create -fs HFS+ -format UDRW -volname Farlink -srcfolder "$work/source" "$work/layout.dmg"
hdiutil attach -nobrowse -noautoopen -mountpoint "$mount" "$work/layout.dmg"
mounted=true
xcrun SetFile -a C "$mount"
"$python" "$here/layout.py" "$mount"
hdiutil detach "$mount"
mounted=false
hdiutil convert "$work/layout.dmg" -format UDZO -o "$out"
