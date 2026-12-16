#!/usr/bin/env python3
"""Builds the Farlink Virtual Keyboard driver package.

The package directory receives FarlinkKeyboard.dll and FarlinkKeyboard.inf,
and on Windows the signed catalog and its certificate as well. The framework
headers and the import library come from a pinned Windows Driver Kit package,
so no kit has to be installed.

Other hosts can compile and link the driver with clang-cl and lld-link:

    INCLUDE=... LIB=... build_virtual_keyboard.py --out DIR \
        --cc "clang-cl --target=x86_64-pc-windows-msvc" --ld lld-link
"""

import argparse
import hashlib
import os
import shlex
import shutil
import subprocess
import sys
import urllib.request
import zipfile
from pathlib import Path

KIT_VERSION = "10.0.26100.4204"
KIT_URL = (
    "https://api.nuget.org/v3-flatcontainer/microsoft.windows.wdk.x64/"
    f"{KIT_VERSION}/microsoft.windows.wdk.x64.{KIT_VERSION}.nupkg"
)
KIT_SHA256 = "829fcd80aff6850e72193d56ef5d9c59414c8aa32aa4cb366419b146f4b6cf6a"
# UMDF 2.15 is the framework of the first Windows 10, so the driver loads on
# every release since.
KIT_HEADERS = "c/Include/wdf/umdf/2.15/"
KIT_LIBRARY = "c/Lib/wdf/umdf/x64/2.15/"
KIT_HID = "c/Include/10.0.26100.0/km/hidport.h"

SCRIPTS = Path(__file__).resolve().parent
SOURCE = SCRIPTS.parents[1] / "src/platform/windows/virtual_keyboard"
DRIVER = SOURCE / "driver/farlink_keyboard.c"
INF = SOURCE / "driver/FarlinkKeyboard.inf"
SIGN = SCRIPTS / "sign_virtual_keyboard.ps1"
INPUTS = [DRIVER, INF, SOURCE / "virtual_keyboard_protocol.h", SIGN, Path(__file__)]


def fetch_kit(cache: Path) -> Path:
    kit = cache / f"wdk-{KIT_VERSION}"
    if (kit / KIT_HEADERS / "wdf.h").is_file() and (kit / KIT_HID).is_file():
        return kit
    kit.mkdir(parents=True, exist_ok=True)
    archive = kit / "wdk.nupkg"
    with urllib.request.urlopen(KIT_URL, timeout=300) as response, open(archive, "wb") as file:
        shutil.copyfileobj(response, file)
    digest = hashlib.sha256(archive.read_bytes()).hexdigest()
    if digest != KIT_SHA256:
        archive.unlink()
        raise SystemExit(f"Unverified Windows Driver Kit package: {digest}")
    with zipfile.ZipFile(archive) as package:
        for name in package.namelist():
            if name.startswith((KIT_HEADERS, KIT_LIBRARY)) or name == KIT_HID:
                package.extract(name, kit)
    archive.unlink()
    return kit


def msvc_environment() -> dict:
    """The environment of a Visual Studio x64 developer prompt."""
    vswhere = Path(os.environ["ProgramFiles(x86)"]) / "Microsoft Visual Studio/Installer/vswhere.exe"
    install = subprocess.run(
        [str(vswhere), "-latest", "-products", "*", "-requires",
         "Microsoft.VisualStudio.Component.VC.Tools.x86.x64", "-property", "installationPath"],
        check=True, capture_output=True, text=True).stdout.strip().splitlines()
    if not install:
        raise SystemExit("Visual Studio with the C++ tools was not found")
    vcvars = Path(install[0]) / "VC/Auxiliary/Build/vcvars64.bat"
    dump = subprocess.run(f'"{vcvars}" >nul && set', shell=True, check=True,
                          capture_output=True, text=True, errors="replace").stdout
    return dict(line.split("=", 1) for line in dump.splitlines() if "=" in line)


def find_tool(name: str, environment: dict) -> str:
    # Windows looks a program up on this process's PATH, not on the child's.
    search = next((value for key, value in environment.items() if key.upper() == "PATH"), None)
    tool = shutil.which(name, path=search)
    if not tool:
        raise SystemExit(f"{name} was not found")
    return tool


def run(command, environment):
    print("+", " ".join(map(str, command)), flush=True)
    subprocess.run([str(part) for part in command], check=True, env=environment)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--out", required=True, type=Path, help="package directory")
    parser.add_argument("--cache", type=Path, help="where the driver kit and objects are kept")
    parser.add_argument("--cc", help="compiler command instead of Visual Studio's cl")
    parser.add_argument("--ld", help="linker command instead of Visual Studio's link")
    arguments = parser.parse_args()
    out = arguments.out.resolve()
    cache = (arguments.cache or out.parent / ".virtual_keyboard").resolve()
    signs = os.name == "nt"

    outputs = [out / "FarlinkKeyboard.dll", out / "FarlinkKeyboard.inf"]
    if signs:
        outputs += [out / "FarlinkKeyboard.cat", out / "FarlinkKeyboard.cer"]
    newest_input = max(path.stat().st_mtime for path in INPUTS)
    if all(path.is_file() and path.stat().st_mtime >= newest_input for path in outputs):
        return 0

    kit = fetch_kit(cache)
    if arguments.cc and arguments.ld:
        environment = dict(os.environ)
        compiler, linker = shlex.split(arguments.cc), shlex.split(arguments.ld)
    else:
        environment = msvc_environment()
        compiler = [find_tool("cl", environment)]
        linker = [find_tool("link", environment)]

    cache.mkdir(parents=True, exist_ok=True)
    shutil.rmtree(out, ignore_errors=True)
    out.mkdir(parents=True)
    obj = cache / "farlink_keyboard.obj"
    # No /guard:cf: the user-mode driver host ends a driver whose control flow
    # table misses one of its callbacks, and the driver gains nothing from it.
    run(compiler + [
        "/nologo", "/c", "/O2", "/MT", "/GS", "/W4", "/WX",
        "/external:W0", "/external:env:INCLUDE",
        "/external:I", kit / KIT_HEADERS, "/external:I", (kit / KIT_HID).parent,
        "/DUNICODE", "/D_UNICODE", "/DUMDF_VERSION_MAJOR=2", "/DUMDF_VERSION_MINOR=15",
        f"/Fo{obj}",
        # A path that starts with a slash would read as an option.
        *(["--"] if DRIVER.as_posix().startswith("/") else []), DRIVER,
    ], environment)
    run(linker + [
        "/nologo", "/DLL", f"/OUT:{out / 'FarlinkKeyboard.dll'}",
        f"/IMPLIB:{cache / 'FarlinkKeyboard.lib'}",
        # The framework loads the driver through this entry of its stub.
        "/EXPORT:FxDriverEntryUm", "/SUBSYSTEM:WINDOWS", "/NXCOMPAT", "/DYNAMICBASE",
        "/OPT:REF", "/OPT:ICF", f"/LIBPATH:{kit / KIT_LIBRARY}", obj,
        "WdfDriverStubUm.lib", "ntdll.lib", "kernel32.lib", "advapi32.lib", "bcrypt.lib",
    ], environment)
    shutil.copyfile(INF, out / INF.name)

    if not signs:
        print("The package is unsigned: catalogs are written and signed on Windows only.")
        return 0
    # PowerShell 7 puts its own module directories on PSModulePath, which stops
    # Windows PowerShell 5.1 from mounting the Cert: drive.
    sign_environment = {
        key: value for key, value in os.environ.items() if key.upper() != "PSMODULEPATH"
    }
    run(["powershell.exe", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", SIGN,
         "-Package", out], sign_environment)
    return 0


if __name__ == "__main__":
    sys.exit(main())
