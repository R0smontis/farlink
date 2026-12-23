#!/usr/bin/env python3
"""Compile the optional x64 precision pad using Farlink's pinned UMDF kit.

This build never installs a device, creates a trust root or changes the OS.
Ship only after the driver package has gone through normal Windows signing.
"""
import argparse
from pathlib import Path
import shutil

from build_virtual_keyboard import (
    KIT_HEADERS, KIT_HID, KIT_LIBRARY, SCRIPTS, fetch_kit, find_tool,
    msvc_environment, run,
)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--out', required=True, type=Path)
    parser.add_argument('--cache', type=Path)
    args = parser.parse_args()
    out = args.out.resolve()
    cache = (args.cache or out.parent / '.touchpad').resolve()
    out.mkdir(parents=True, exist_ok=True)
    if (out / 'FarlinkTouchpad.cat').exists():
        parser.error('Use an empty output directory to avoid reusing an old catalog')
    kit = fetch_kit(cache)
    src = SCRIPTS.parents[1] / 'src/platform/windows/virtual_touchpad/driver'
    env = msvc_environment()
    obj = cache / 'touchpad.obj'
    run([find_tool('cl', env), '/nologo', '/c', '/O2', '/MT', '/GS', '/W4', '/WX',
         '/external:W0', '/external:env:INCLUDE', '/external:I', kit / KIT_HEADERS,
         '/external:I', (kit / KIT_HID).parent, '/DUNICODE', '/D_UNICODE',
         '/DUMDF_VERSION_MAJOR=2', '/DUMDF_VERSION_MINOR=15', f'/Fo{obj}',
         src / 'farlink_touchpad.c'], env)
    run([find_tool('link', env), '/nologo', '/DLL', f'/OUT:{out / "FarlinkTouchpad.dll"}',
         f'/IMPLIB:{cache / "touchpad.lib"}', '/EXPORT:FxDriverEntryUm', '/SUBSYSTEM:WINDOWS',
         '/NXCOMPAT', '/DYNAMICBASE', '/OPT:REF', '/OPT:ICF', f'/LIBPATH:{kit / KIT_LIBRARY}',
         obj, 'WdfDriverStubUm.lib', 'ntdll.lib', 'kernel32.lib', 'advapi32.lib'], env)
    shutil.copyfile(src / 'FarlinkTouchpad.inf', out / 'FarlinkTouchpad.inf')
    print('Unsigned driver build complete. No device installed.')


if __name__ == '__main__':
    main()
