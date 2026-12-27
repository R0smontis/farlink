"""Run Flutter in a separate, prebuilt Windows preview host. No live core."""
import base64
import json
import os
from pathlib import Path
import queue
import subprocess
import sys
import threading
import time

PROJECT = Path(__file__).resolve().parents[1]
ENTRY = 'tool/windows_preview.dart'


def sources():
    """Watch the UI sources, not generated files or the build cache."""
    try:
        result = {}
        for folder in ('lib', 'tool'):
            for path in (PROJECT / folder).rglob('*.dart'):
                info = path.stat()
                result[path] = (info.st_mtime_ns, info.st_size)
        return result
    except FileNotFoundError:  # a save via atomic rename
        return None


def run(root):
    import msvcrt

    os.chdir(PROJECT)
    host = root / 'preview' / 'FarlinkHomePreview.exe'
    engine = root / 'flutter' / 'bin'
    if not host.is_file() or not (engine / 'flutter.bat').is_file():
        raise SystemExit('Missing preview host or Flutter SDK in ' + str(root))
    for folder in ('cache/pub', 'tmp', 'logs'):
        (root / folder).mkdir(parents=True, exist_ok=True)
    os.environ.update(
        FLUTTER_ROOT=str(root / 'flutter'),
        FLUTTER_SUPPRESS_ANALYTICS='true',
        PUB_CACHE=str(root / 'cache/pub'),
        TEMP=str(root / 'tmp'),
        TMP=str(root / 'tmp'),
        PATH=str(engine) + os.pathsep + os.environ['PATH'],
    )
    flutter = [str(engine / 'flutter.bat'), '--no-version-check']
    media = f'PREVIEW_MEDIA={PROJECT / ".dart_tool" / "preview-media"}'
    define = base64.b64encode(media.encode()).decode()
    lock = (root / 'tmp/preview.lock').open('a+b')
    lock.seek(0)
    try:
        msvcrt.locking(lock.fileno(), msvcrt.LK_NBLCK, 1)
    except OSError:
        raise SystemExit('Preview already running.')
    log = (root / 'logs' / 'preview.log').open('w', encoding='utf-8')

    def report(message):
        line = time.strftime('%H:%M:%S') + '  ' + str(message)
        print(line, flush=True)
        print(line, file=log, flush=True)

    report('Building Windows UI preview...')
    seen = sources() or {}
    last_compile_ns = time.time_ns()
    subprocess.run([
        *flutter, 'assemble', f'--output={host.parent / "data"}',
        '-dBuildMode=debug', '-dTargetPlatform=windows-x64',
        f'-dTargetFile={ENTRY}', f'-dDartDefines={define}',
        'debug_bundle_windows-x64_assets',
    ], check=True)
    proc = subprocess.Popen([
        *flutter, 'run', '--machine', '--no-pub', '--debug', '--hot',
        '-d', 'windows', '-t', ENTRY, f'--dart-define={media}',
        f'--use-application-binary={host}',
    ], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, stdin=subprocess.PIPE,
       text=True, encoding='utf-8', errors='replace', bufsize=1)
    lines = queue.Queue()

    def read_output():
        for line in proc.stdout:
            lines.put(line.strip())
        lines.put(None)

    threading.Thread(target=read_output, daemon=True).start()
    app_id = None
    ready = False
    pending = None
    next_id = 0
    change = None
    next_check = 0
    restart = False
    closing = False
    try:
        while True:
            try:
                line = lines.get(timeout=.10)
            except queue.Empty:
                line = ''
            if line is None:
                break
            if line:
                try:
                    batch = json.loads(line)
                except ValueError:
                    report(line)
                    continue
                for event in batch if isinstance(batch, list) else []:
                    if not isinstance(event, dict):
                        continue
                    name = event.get('event')
                    fields = event.get('params') or {}
                    if name == 'app.start':
                        app_id = fields['appId']
                        report('Starting ' + fields.get('deviceId', 'Windows'))
                    elif name == 'app.started':
                        ready = True
                        report('Ready | Save a Dart file = reload | r reload | R restart | q quit')
                    elif name == 'app.debugPort':
                        # Keep the local VM URL in this console only.
                        print('Dart VM: ' + str(fields.get('wsUri', '')), flush=True)
                    elif name in ('app.log', 'daemon.logMessage'):
                        report(fields.get('log') or fields.get('message', ''))
                    elif name == 'app.stop':
                        report('Preview closed.')
                    elif pending is not None and event.get('id') == pending:
                        result = event.get('result')
                        if 'error' in event or (isinstance(result, dict) and result.get('code', 0)):
                            report('Reload failed: ' + str(event.get('error', result)))
                        elif not closing:
                            report('Flutter: ' + str(result))
                        pending = None
            now = time.monotonic()
            if now >= next_check:
                next_check = now + .45
                current = sources()
                if current is not None and current != seen:
                    # Flutter's incremental compiler ignores timestamps older than
                    # its last build. A restored file can carry its original mtime.
                    for path, stamp in current.items():
                        if seen.get(path) == stamp or stamp[0] > last_compile_ns:
                            continue
                        try:
                            os.utime(path, None)
                            current[path] = (path.stat().st_mtime_ns, stamp[1])
                        except OSError:
                            restart = True
                    seen = current
                    change = now + .40
            if sys.stdin.isatty() and msvcrt.kbhit():
                key = msvcrt.getwch()
                if key in ('r', 'R', 'q'):
                    closing = key == 'q'
                    restart = key == 'R'
                    change = now
            if not (app_id and ready and pending is None and change and now >= change):
                continue
            next_id += 1
            pending = next_id
            last_compile_ns = time.time_ns()
            params = {'appId': app_id}
            if not closing:
                params['fullRestart'] = restart
            command = {'id': next_id, 'method': 'app.stop' if closing else 'app.restart',
                       'params': params}
            report('Stopping...' if closing else 'Restarting...' if restart else 'Reloading...')
            proc.stdin.write(json.dumps([command]) + '\n')
            proc.stdin.flush()
            change = None
            restart = False
    finally:
        proc.stdin.close()
        log.close()
        lock.close()
    return proc.wait()


if __name__ == '__main__':
    if os.name != 'nt' or len(sys.argv) != 2:
        raise SystemExit('Usage: python tool/run_windows_preview.py E:\\FarlinkDev')
    sys.exit(run(Path(sys.argv[1]).resolve()))
