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
    final top = (y < midY ? colorShift : colorShift + 2);
    result.fillRange(y * width, y * width + midX, _primaries[top % 4].$1);
    result.fillRange(
      y * width + midX,
      (y + 1) * width,
      _primaries[(top + 1) % 4].$1,
    );
  }
  for (var y = 0; y < height; y += 2) {
    for (var x = 0; x < width; x += 2) {
      final quadrant = (y < midY ? 0 : 2) + (x < midX ? 0 : 1);
      final (_, u, v) = _primaries[(quadrant + colorShift) % 4];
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
  SmokeFrame frame,
});

Future<void> _emitBurst(_Burst command) async {
  // Deterministic finite worker; application shutdown never has to wait for
  // an unbounded callback source. Parent waits for the first frame to ensure
  // that unregister overlaps an active producer.
  for (var i = 0; i < 24; i++) {
    sendSmokeFrame(command.target, command.remoteId, (
      width: command.frame.width,
      height: command.frame.height,
      colorShift: i % 4,
    ), i + 100);
    if (i == 0) command.feedback.send(1);
    await Future<void>.delayed(const Duration(milliseconds: 16));
  }
}

class SmokeBurst {
  SmokeBurst._();

  final _first = Completer<bool>();
  final _exited = Completer<void>();
  Object? _error;

  static Future<SmokeBurst> start(
    (int, int) target,
    String remoteId,
    SmokeFrame frame,
  ) async {
    final burst = SmokeBurst._();
    final feedback = ReceivePort();
    feedback.listen((Object? message) {
      if (message == null) {
        if (!burst._first.isCompleted) burst._first.complete(false);
        burst._exited.complete();
        feedback.close();
      } else if (message is List<Object?>) {
        burst._error = message.first;
      } else if (message == 1 && !burst._first.isCompleted) {
        burst._first.complete(true);
      }
    });
    try {
      await Isolate.spawn(
        _emitBurst,
        (
          feedback: feedback.sendPort,
          target: target,
          remoteId: remoteId,
          frame: frame,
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

  Future<void> finish() async {
    await _exited.future.timeout(const Duration(seconds: 5));
    if (_error != null) throw StateError('Producer failed: $_error');
  }
}
