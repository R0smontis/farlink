"""Cross-build the standalone x64 Windows UI host from a Flutter checkout."""

import argparse
from concurrent.futures import ThreadPoolExecutor
import json
from pathlib import Path
import subprocess
from urllib.parse import unquote, urlparse


APP = Path(__file__).resolve().parents[3]
WIN = APP / 'windows'
RUNNER = WIN / 'runner'


def plugin_dirs():
    config = APP / '.dart_tool/package_config.json'
    packages = json.loads(config.read_text(encoding='utf-8'))['packages']
    roots = {item['name']: item['rootUri'] for item in packages}

    def windows_dir(package):
        url = urlparse(roots[package])
        if url.scheme not in ('file', ''):
            raise ValueError('Expected a local dependency: ' + package)
        return (config.parent / unquote(url.path) / 'windows').resolve(strict=True)

    return (windows_dir('window_manager'), windows_dir('screen_retriever_windows'),
            windows_dir('url_launcher_windows'))


def main():
    args = argparse.ArgumentParser(description=__doc__)
    args.add_argument('--engine', required=True, type=Path,
                      help='Flutter windows-x64 debug engine with cpp_client_wrapper')
    args.add_argument('--sdk', required=True, type=Path, help='xwin splat directory')
    args.add_argument('--out', type=Path, default=APP / 'build/windows-preview')
    options = args.parse_args()
    sdk, engine = options.sdk.resolve(), options.engine.resolve()
    wrapper = engine / 'cpp_client_wrapper'
    out = options.out.resolve()
    out.mkdir(exist_ok=True, parents=True)
    wm, screen, launcher = plugin_dirs()
    repo = APP.parents[1]
    includes = [
        WIN, RUNNER, engine, wrapper / 'include', repo / 'core/farlink_core/include',
        repo / 'apps/desktop/src', wm / 'include', screen / 'include', launcher / 'include',
    ]
    system_headers = [sdk / 'crt/include'] + [
        sdk / 'sdk/include' / folder for folder in ('ucrt', 'um', 'shared', 'winrt', 'cppwinrt')
    ]
    shared = [
        'clang-cl', '--target=x86_64-pc-windows-msvc', '/std:c++17', '/O1', '/EHsc',
        '/MT', '/utf-8', '/W2', '/c', '/DNOMINMAX', '/DUNICODE', '/D_UNICODE',
        '/D_WIN32_WINNT=0x0A00', '/DFARLINK_UI_PREVIEW', '/DFLUTTER_PLUGIN_IMPL',
        '/D_SILENCE_CXX17_CODECVT_HEADER_DEPRECATION_WARNING', '/D_CRT_SECURE_NO_WARNINGS',
        *('/I' + str(p) for p in includes), *('/imsvc' + str(p) for p in system_headers),
    ]
    # Deliberately exclude the production runner, service, tray and core DLL.
    sources = [
        Path(__file__).with_name('preview_main.cpp').resolve(),
        RUNNER / 'win32_window.cpp', RUNNER / 'utils.cpp', RUNNER / 'farlink_native_plugin.cpp',
        WIN / 'flutter/generated_plugin_registrant.cc', wm / 'window_manager_plugin.cpp',
        screen / 'screen_retriever_windows_plugin.cpp',
        screen / 'screen_retriever_windows_plugin_c_api.cpp',
        *(launcher / (name + '.cpp') for name in (
            'url_launcher_windows', 'url_launcher_plugin', 'messages.g', 'system_apis')),
        *(wrapper / (name + '.cc') for name in (
            'core_implementations', 'standard_codec', 'plugin_registrar',
            'flutter_engine', 'flutter_view_controller')),
    ]

    def compile_source(source):
        obj = out / (source.stem + '.obj')
        subprocess.run([*shared, '/Fo' + str(obj), '--', source], check=True)
        return obj

    with ThreadPoolExecutor(max_workers=5) as pool:
        objects = list(pool.map(compile_source, sources))
    rc = out / 'preview.rc'
    rc.write_text(f'101 ICON "{RUNNER}/resources/app_icon.ico"\n'
                  f'1 24 "{RUNNER}/runner.exe.manifest"\n', encoding='utf-8')
    resources = out / 'preview.res'
    subprocess.run(['llvm-rc', '/no-preprocess', '/FO', resources, rc], check=True)
    libs = ('kernel32 user32 gdi32 dwmapi advapi32 shell32 ole32 oleaut32 uuid comdlg32 '
            'shcore imm32 dcomp dxgi d3d11 d3dcompiler version winmm propsys shlwapi '
            'comctl32 windowscodecs crypt32').split()
    exe = out / 'FarlinkHomePreview.exe'
    subprocess.run([
        'lld-link', '/machine:x64', '/subsystem:windows', '/manifest:no', '/opt:ref,icf',
        '/out:' + str(exe), *objects, resources, engine / 'flutter_windows.dll.lib',
        *('/libpath:' + str(sdk / path / 'x86_64') for path in (
            'crt/lib', 'sdk/lib/um', 'sdk/lib/ucrt')),
        *(name + '.lib' for name in libs),
    ], check=True)
    print(exe)


if __name__ == '__main__':
    main()
