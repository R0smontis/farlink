// Synthetic source for the alternate desktop texture smoke entrypoint only.
import 'dart:async';
import 'dart:ffi' as ffi;
import 'dart:isolate';
import 'dart:typed_data';

import 'package:ffi/ffi.dart';

// Matches FarlinkVideoFrameCallback and farlink_core_set_video_frame_callback.
typedef SmokeFrameCallback =
    ffi.Void Function(
      ffi.Pointer<ffi.Void>,
      ffi.Pointer<ffi.Char>,
      ffi.Int32,
      ffi.Int32,
      ffi.Pointer<ffi.Uint8>,
      ffi.Size,
      ffi.Pointer<ffi.Void>,
      ffi.Uint64,
    );
typedef SmokeFrameCallbackDart =
    void Function(
      ffi.Pointer<ffi.Void>,
      ffi.Pointer<ffi.Char>,
      int,
      int,
      ffi.Pointer<ffi.Uint8>,
      int,
      ffi.Pointer<ffi.Void>,
      int,
    );
typedef SmokeCallbackSetter =
    ffi.Void Function(
      ffi.Pointer<ffi.Void>,
      ffi.Pointer<ffi.NativeFunction<SmokeFrameCallback>>,
      ffi.Pointer<ffi.Void>,
    );

class SmokeTextureSource {
  SmokeTextureSource() {
    _setter = ffi.NativeCallable<SmokeCallbackSetter>.listener(_capture);
    _setter.keepIsolateAlive = false;
  }

  void _capture(
    ffi.Pointer<ffi.Void> core,
    ffi.Pointer<ffi.NativeFunction<SmokeFrameCallback>> callback,
    ffi.Pointer<ffi.Void> userData,
  ) {
    if (core.address != coreAddress) return;
    if (callback == ffi.nullptr) {
      if (!_detached.isCompleted) _detached.complete();
    } else if (!_attached.isCompleted) {
      _attached.complete((callback.address, userData.address));
    }
  }

  // The runner stores and forwards this opaque value to the fake setter; it
  // never calls into FarlinkCore or dereferences the allocated byte.
  final _opaqueCore = calloc<ffi.Uint8>();
  final _attached = Completer<(int, int)>();
  final _detached = Completer<void>();
  late final ffi.NativeCallable<SmokeCallbackSetter> _setter;

  int get coreAddress => _opaqueCore.address;
  int get setterAddress => _setter.nativeFunction.address;
  Future<(int, int)> get attached => _attached.future;
  Future<void> get detached => _detached.future;

  // Only after all producer isolates exit and unregister completes.
  void close() {
    _setter.close();
    calloc.free(_opaqueCore);
  }
}

typedef SmokeFrame = ({int width, int height, int colorShift});

// These two permutations are not any of the four normal rotations.
const smokeTerminalPattern = 4;
const smokeAlternateTerminalPattern = 5;

int smokeColorIndex(int quadrant, int colorShift) => switch (colorShift) {
  smokeTerminalPattern => 3 - quadrant,
  smokeAlternateTerminalPattern => quadrant ^ 1,
  _ => (quadrant + colorShift) % 4,
};

const _primaries = <(int, int, int)>[
  (82, 90, 240), // Red
  (145, 54, 34), // Green
  (41, 240, 110), // Blue
  (235, 128, 128), // White
];

Uint8List makeSmokeNv12(SmokeFrame frame) {
  final (:width, :height, :colorShift) = frame;
  if (width < 4 || height < 4 || width.isOdd || height.isOdd) {
    throw ArgumentError('Expected positive, even smoke fixture dimensions');
  }
  final pixels = width * height;
  final result = Uint8List(pixels + pixels ~/ 2);
  final midX = (width ~/ 4) * 2;
  final midY = (height ~/ 4) * 2;
  for (var y = 0; y < height; y++) {
    final row = y < midY ? 0 : 2;
    final left = _primaries[smokeColorIndex(row, colorShift)].$1;
    final right = _primaries[smokeColorIndex(row + 1, colorShift)].$1;
    result.fillRange(y * width, y * width + midX, left);
    result.fillRange(y * width + midX, (y + 1) * width, right);
  }
  for (var y = 0; y < height; y += 2) {
    for (var x = 0; x < width; x += 2) {
      final quadrant = (y < midY ? 0 : 2) + (x < midX ? 0 : 1);
      final (_, u, v) = _primaries[smokeColorIndex(quadrant, colorShift)];
      final offset = pixels + y ~/ 2 * width + x;
      result[offset] = u;
      result[offset + 1] = v;
    }
  }
  return result;
}

/// Allocates a short-lived packed NV12 input and calls the real runner ABI.
/// There is no CVPixelBuffer here; macOS exercises its packed fallback.
void sendSmokeFrame(
  (int, int) target,
  String remoteId,
  SmokeFrame frame,
  int sequence,
) {
  final bytes = makeSmokeNv12(frame);
  final storage = calloc<ffi.Uint8>(bytes.length);
  final remote = remoteId.toNativeUtf8(allocator: calloc);
  try {
    storage.asTypedList(bytes.length).setAll(0, bytes);
    final (callback, userData) = target;
    ffi.Pointer<ffi.NativeFunction<SmokeFrameCallback>>.fromAddress(
      callback,
    ).asFunction<SmokeFrameCallbackDart>()(
      ffi.Pointer<ffi.Void>.fromAddress(userData),
      remote.cast<ffi.Char>(),
      frame.width,
      frame.height,
      storage,
      bytes.length,
      ffi.nullptr,
      sequence,
    );
  } finally {
    calloc.free(remote);
    calloc.free(storage);
  }
}

typedef _Burst = ({
  SendPort feedback,
  (int, int) target,
  String remoteId,
  List<SmokeFrame> frames,
  Duration spacing,
});

Future<void> _emitBurst(_Burst command) async {
  // Finite worker. The paced mode gives unregister an opportunity to overlap;
  // the rapid mode adds no timer between its synchronous FFI calls.
  for (var i = 0; i < command.frames.length; i++) {
    sendSmokeFrame(
      command.target,
      command.remoteId,
      command.frames[i],
      i + 100,
    );
    if (i == 0) command.feedback.send(true);
    if (command.spacing > Duration.zero) {
      await Future<void>.delayed(command.spacing);
    }
  }
  command.feedback.send((returned: command.frames.length));
}

class SmokeBurst {
  SmokeBurst._();

  final _first = Completer<bool>();
  final _exited = Completer<void>();
  Object? _error;
  int? _returned;

  static Future<SmokeBurst> start(
    (int, int) target,
    String remoteId,
    SmokeFrame frame,
  ) => _start(
    target,
    remoteId,
    List.generate(
      24,
      (i) => (width: frame.width, height: frame.height, colorShift: i % 4),
    ),
    const Duration(milliseconds: 16),
  );

  static Future<SmokeBurst> startChurn(
    (int, int) target,
    String remoteId,
    List<SmokeFrame> frames,
  ) => _start(target, remoteId, frames, Duration.zero);

  static Future<SmokeBurst> _start(
    (int, int) target,
    String remoteId,
    List<SmokeFrame> frames,
    Duration spacing,
  ) async {
    if (frames.isEmpty) throw ArgumentError.value(frames, 'frames', 'empty');
    final burst = SmokeBurst._();
    final feedback = ReceivePort();
    feedback.listen((Object? message) {
      if (message == null) {
        if (!burst._first.isCompleted) burst._first.complete(false);
        burst._exited.complete();
        feedback.close();
      } else if (message is List<Object?>) {
        burst._error = message.first;
      } else if (message == true && !burst._first.isCompleted) {
        burst._first.complete(true);
      } else if (message case (returned: final int returned)) {
        burst._returned = returned;
      }
    });
    try {
      await Isolate.spawn(
        _emitBurst,
        (
          feedback: feedback.sendPort,
          target: target,
          remoteId: remoteId,
          frames: frames,
          spacing: spacing,
        ),
        onError: feedback.sendPort,
        onExit: feedback.sendPort,
      );
    } catch (_) {
      feedback.close();
      rethrow;
    }
    return burst;
  }

  Future<void> firstFrame() async {
    final delivered = await _first.future.timeout(const Duration(seconds: 5));
    if (_error != null) throw StateError('Producer failed: $_error');
    if (!delivered) throw StateError('Producer exited before its first frame.');
  }

  // This counts calls that returned, not frames accepted or presented.
  Future<int> finish() async {
    // Do not time out and then re-enable registration: a stale isolate could
    // still be inside a callback and (on macOS) resolve a reused remote ID.
    await _exited.future;
    if (_error != null) throw StateError('Producer failed: $_error');
    return _returned ?? (throw StateError('Missing producer completion.'));
  }
}

/// Test-only gate for one *manual* OS minimization, separate from hiding a
/// Texture widget. A restore before producer completion invalidates the run.
class SmokeMinimizeGate {
  final _minimized = Completer<void>();
  final _restored = Completer<void>();
  bool _started = false;

  Future<void> get minimized => _minimized.future;
  Future<void> get restored => _restored.future;

  void observeMinimize() {
    if (!_minimized.isCompleted) _minimized.complete();
  }

  void observeRestore() {
    if (_minimized.isCompleted && !_restored.isCompleted) _restored.complete();
  }

  bool _isObservedMinimized(bool nativeMinimized) =>
      nativeMinimized && _minimized.isCompleted && !_restored.isCompleted;

  bool claimOneFrame(bool nativeMinimized) {
    if (_started || !_isObservedMinimized(nativeMinimized)) return false;
    _started = true;
    return true;
  }

  bool confirmsReturnedFrame(bool nativeMinimized, int returned) =>
      _started && returned == 1 && _isObservedMinimized(nativeMinimized);
}
