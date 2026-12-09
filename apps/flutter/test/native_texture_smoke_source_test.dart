import 'dart:async';
import 'dart:ffi' as ffi;
import 'dart:typed_data';

import 'package:ffi/ffi.dart';
import 'package:flutter_test/flutter_test.dart';

import '../tool/native_texture_smoke_source.dart';

typedef _SetterDart =
    void Function(
      ffi.Pointer<ffi.Void>,
      ffi.Pointer<ffi.NativeFunction<SmokeFrameCallback>>,
      ffi.Pointer<ffi.Void>,
    );

void main() {
  test('fixture has a packed Y/UV layout and even quadrant boundaries', () {
    const frame = (width: 134, height: 74, colorShift: 0);
    final bytes = makeSmokeNv12(frame);
    const pixels = 134 * 74;
    expect(bytes.length, pixels * 3 ~/ 2);
    expect(bytes[0], 82);
    expect(bytes[65], 82);
    expect(bytes[66], 145);
    expect(bytes[73 * 134 + 133], 235);
    expect(bytes.sublist(pixels, pixels + 2), [90, 240]);
    expect(bytes.sublist(pixels + 66, pixels + 68), [54, 34]);
    expect(bytes.sublist(bytes.length - 2), [128, 128]);
    expect(
      () => makeSmokeNv12((width: 133, height: 74, colorShift: 0)),
      throwsArgumentError,
    );
  });

  test('synthetic setter and packed callback honor the runner ABI', () async {
    const frame = (width: 128, height: 72, colorShift: 2);
    final source = SmokeTextureSource();
    var calls = 0;
    void receiveFrame(
      ffi.Pointer<ffi.Void> token,
      ffi.Pointer<ffi.Char> remote,
      int width,
      int height,
      ffi.Pointer<ffi.Uint8> pixels,
      int size,
      ffi.Pointer<ffi.Void> pixelBuffer,
      int sequence,
    ) {
      calls++;
      expect(token.address, 64);
      expect(remote.cast<Utf8>().toDartString(), 'smoke-test');
      expect((width, height), (frame.width, frame.height));
      expect(pixelBuffer, ffi.nullptr);
      expect(sequence, 82);
      expect(
        Uint8List.fromList(pixels.asTypedList(size)),
        makeSmokeNv12(frame),
      );
    }

    final callback = ffi.NativeCallable<SmokeFrameCallback>.isolateLocal(
      receiveFrame,
    );
    final setter =
        ffi.Pointer<ffi.NativeFunction<SmokeCallbackSetter>>.fromAddress(
          source.setterAddress,
        ).asFunction<_SetterDart>();
    final core = ffi.Pointer<ffi.Void>.fromAddress(source.coreAddress);
    try {
      setter(
        core,
        callback.nativeFunction,
        ffi.Pointer<ffi.Void>.fromAddress(64),
      );
      final target = await source.attached.timeout(const Duration(seconds: 5));
      sendSmokeFrame(target, 'smoke-test', frame, 82);
      expect(calls, 1);
      setter(core, ffi.nullptr, ffi.nullptr);
      await source.detached.timeout(const Duration(seconds: 5));
    } finally {
      callback.close();
      source.close();
    }
  });

  test('finite producer executes all callbacks on an isolate', () async {
    final delivered = Completer<void>();
    final sequences = <int>[];
    // Listener runs asynchronously, so it must not dereference the borrowed
    // frame or remote ID after the synchronous callback has returned.
    void receiveMetadata(
      ffi.Pointer<ffi.Void> _,
      ffi.Pointer<ffi.Char> _,
      int _,
      int _,
      ffi.Pointer<ffi.Uint8> _,
      int size,
      ffi.Pointer<ffi.Void> _,
      int sequence,
    ) {
      expect(size, 74 * 134 * 3 ~/ 2);
      sequences.add(sequence);
      if (sequences.length == 24) delivered.complete();
    }

    final callback = ffi.NativeCallable<SmokeFrameCallback>.listener(
      receiveMetadata,
    );
    SmokeBurst? burst;
    try {
      burst = await SmokeBurst.start(
        (callback.nativeFunction.address, 0),
        'burst-test',
        (width: 74, height: 134, colorShift: 0),
      );
      await burst.firstFrame();
      await burst.finish();
      await delivered.future.timeout(const Duration(seconds: 5));
      expect(sequences, List.generate(24, (i) => i + 100));
    } finally {
      await burst?.finish();
      callback.close();
    }
  });
}
