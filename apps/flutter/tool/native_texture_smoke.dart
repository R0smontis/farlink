// Run with: flutter run -d windows|macos -t tool/native_texture_smoke.dart
import 'dart:async';
import 'dart:io';

import 'package:farlink_app/core/native_bridge.dart';
// Keep the alternate runner usable at the app's minimum Flutter version.
// ignore: deprecated_member_use
import 'package:flutter/material.dart';
import 'package:window_manager/window_manager.dart';

import 'native_texture_smoke_source.dart';

void main() {
  runApp(const MaterialApp(home: _SmokeWindow()));
}

class _Inconclusive implements Exception {
  const _Inconclusive(this.reason);
  final String reason;
}

class _SmokeWindow extends StatefulWidget {
  const _SmokeWindow();

  @override
  State<_SmokeWindow> createState() => _SmokeWindowState();
}

class _SmokeWindowState extends State<_SmokeWindow> with WindowListener {
  static const _remote = 'farlink-texture-smoke';
  static const _deadline = Duration(seconds: 5);
  static const _churnFrames = 97;
  static const _sizes = [(128, 72), (74, 134), (134, 74)];
  static const _colors = [
    Color(0xffdc2b37),
    Color(0xff35b255),
    Color(0xff2f5de4),
    Color(0xfff8f8f8),
  ];
  final _supported = Platform.isWindows || Platform.isMacOS;
  SmokeTextureSource? _source;
  (int, int)? _target;
  int? _textureId;
  int? _retiredTextureId;
  int _stage = 0;
  int _registrations = 0;
  int _races = 0;
  bool _busy = false;
  bool _textureHidden = false;
  int _completedChurns = 0;
  int? _terminalFixture;
  SmokeMinimizeGate? _minimizeGate;
  bool _needsVisibleBaseline = false;
  String _status = 'Register to show the four-color fixture.';

  SmokeFrame get _frame => _frameAt(_stage, pattern: _terminalFixture);

  static SmokeFrame _frameAt(int stage, {int? pattern}) => (
    width: _sizes[stage % _sizes.length].$1,
    height: _sizes[stage % _sizes.length].$2,
    colorShift: pattern ?? stage % 4,
  );

  Future<void> _run(Future<void> Function() action) async {
    if (_busy) return;
    setState(() => _busy = true);
    try {
      await action();
    } on _Inconclusive catch (error) {
      _status = 'INCONCLUSIVE: ${error.reason}';
      debugPrint('native texture smoke: $_status');
    } catch (error, stack) {
      _status = 'FAIL: $error';
      debugPrint('native texture smoke: $error\n$stack');
    } finally {
      if (mounted) setState(() => _busy = false);
    }
  }

  Future<void> _register() async {
    final source = SmokeTextureSource();
    _source = source;
    final id = await FarlinkNativeBridge.registerVideoTexture(
      remoteId: _remote,
      coreHandleAddress: source.coreAddress,
      videoCallbackSetterAddress: source.setterAddress,
    ).timeout(_deadline);
    if (id == null || id < 0) {
      source.close();
      _source = null;
      throw StateError('Native texture registration returned $id.');
    }
    if (mounted) {
      setState(() {
        // A new source should not look like the previous registration.
        if (_registrations > 0) _stage++;
        _terminalFixture = null;
        _textureId = id;
        _retiredTextureId = null;
      });
    }
    _target = await source.attached.timeout(_deadline);
    _registrations++;
    await WidgetsBinding.instance.endOfFrame.timeout(_deadline);
    _submit();
  }

  void _submit() {
    final target = _target;
    if (target == null) throw StateError('No video callback installed.');
    sendSmokeFrame(target, _remote, _frame, _stage + 1);
    _needsVisibleBaseline = false;
    _status = 'Submitted frame; compare the texture to the reference.';
  }

  Future<void> _resize() async {
    setState(() {
      _stage++;
      _terminalFixture = null;
    });
    await WidgetsBinding.instance.endOfFrame.timeout(_deadline);
    _submit();
  }

  Future<void> _hiddenChurn() async {
    final target = _target;
    if (target == null) throw StateError('No video callback installed.');
    final firstStage = _stage + 1;
    final terminal = _completedChurns.isEven
        ? smokeTerminalPattern
        : smokeAlternateTerminalPattern;
    final frames = List.generate(
      _churnFrames,
      (i) => _frameAt(
        firstStage + i,
        pattern: i + 1 == _churnFrames ? terminal : null,
      ),
    );
    setState(() {
      _textureHidden = true;
      _status = 'Texture hidden; running the finite producer.';
    });
    try {
      // The texture stays registered, but has no Flutter widget consumer.
      await WidgetsBinding.instance.endOfFrame.timeout(_deadline);
      final burst = await SmokeBurst.startChurn(target, _remote, frames);
      final returned = await burst.finish();
      if (returned != frames.length) {
        throw StateError('Expected ${frames.length} callbacks, got $returned.');
      }
      _stage += frames.length;
      _terminalFixture = terminal;
      _completedChurns++;
      // Do not send a fresh frame on show: the retained newest one is the check.
      _status =
          '$returned producer callbacks returned while the Texture widget '
          'was hidden. Verify the last frame after restoring (no new submit).';
    } finally {
      if (mounted) setState(() => _textureHidden = false);
    }
  }

  @override
  void onWindowMinimize() => _minimizeGate?.observeMinimize();

  @override
  void onWindowRestore() => _minimizeGate?.observeRestore();

  Future<void> _manualMinimizeTail() async {
    if (_needsVisibleBaseline) {
      throw const _Inconclusive(
        'Reset with Resize + change colors and verify the visible reference '
        'before arming again.',
      );
    }
    final target = _target;
    if (target == null) throw StateError('No video callback installed.');
    Future<bool> nativeMinimized() async {
      try {
        return await windowManager.isMinimized().timeout(_deadline);
      } catch (_) {
        throw const _Inconclusive(
          'Window manager cannot confirm native state.',
        );
      }
    }

    try {
      await windowManager.ensureInitialized().timeout(_deadline);
    } catch (_) {
      throw const _Inconclusive('Native window-manager plugin unavailable.');
    }
    if (await nativeMinimized()) {
      throw const _Inconclusive('Restore the window before arming the test.');
    }
    if (!mounted) return;
    final gate = SmokeMinimizeGate();
    _minimizeGate = gate;
    windowManager.addListener(this);
    final terminal = _terminalFixture == smokeTerminalPattern
        ? smokeAlternateTerminalPattern
        : smokeTerminalPattern;
    final next = _frameAt(_stage + 1, pattern: terminal);
    setState(() {
      _status =
          'Minimize this window manually. Restore only after the console '
          'says “one callback returned”.';
    });
    try {
      await gate.minimized.timeout(
        const Duration(seconds: 45),
        onTimeout: () => throw const _Inconclusive('No native minimize event.'),
      );
      if (!gate.claimOneFrame(await nativeMinimized())) {
        throw const _Inconclusive('Native minimize was not held before send.');
      }
      // A failed attempt may still have changed the native texture. Do not
      // let its same-colored frame masquerade as the next attempt's result.
      _needsVisibleBaseline = true;
      final exited = SmokeBurst.startChurn(target, _remote, [
        next,
      ]).then((burst) => burst.finish());
      final int returned;
      try {
        returned = await exited.timeout(_deadline);
      } on TimeoutException {
        const message =
            'The producer did not exit in time. Restore the window; '
            'this attempt is inconclusive and controls stay disabled until '
            'the old producer exits. Close the smoke app if it is stuck.';
        debugPrint('native texture smoke: $message');
        if (mounted) setState(() => _status = message);
        // Don't free the callback or enable another attempt while its isolate
        // may still be inside native code. Timeout is not cancellation.
        try {
          await exited;
        } catch (_) {
          // The attempt is already invalid; it is now safe to offer a retry.
        }
        throw const _Inconclusive('Timed out waiting for the producer.');
      }
      // Query the OS immediately after the isolate reported exit. The restore
      // event also invalidates an observed restore/re-minimize in between.
      if (!gate.confirmsReturnedFrame(await nativeMinimized(), returned)) {
        throw const _Inconclusive(
          'Expected one callback returned within one observed minimize.',
        );
      }
      _stage++;
      _terminalFixture = terminal;
      debugPrint(
        'native texture smoke: one callback returned while minimized. '
        'Restore now; no extra frame will be sent.',
      );
      // No Flutter endOfFrame wait during minimize: that could be suspended.
      await gate.restored.timeout(
        const Duration(seconds: 60),
        onTimeout: () => throw const _Inconclusive('No native restore event.'),
      );
      _status =
          'Restored with no new producer frame. Compare the final '
          'color order to the reference.';
    } finally {
      _minimizeGate = null;
      windowManager.removeListener(this);
    }
  }

  Future<void> _unregister({required bool race}) async {
    final source = _source;
    if (source == null) return;
    final target = _target;
    SmokeBurst? burst;
    try {
      if (race && target != null) {
        burst = await SmokeBurst.start(target, _remote, _frame);
        await burst.firstFrame();
      }
      await FarlinkNativeBridge.unregisterVideoTexture(
        _remote,
      ).timeout(_deadline);
      if (Platform.isWindows) await source.detached.timeout(_deadline);
      if (mounted) {
        setState(() {
          // Keep the deregistered Texture mounted: an unknown registry ID
          // should become blank even when late callbacks arrive.
          _retiredTextureId = _textureId;
          _textureId = null;
        });
      }
      _target = null;
      if (race && target != null) {
        // One callback guaranteed to arrive after removal, plus any remaining
        // finite background calls. Re-register only after the old burst exits.
        sendSmokeFrame(target, _remote, _frame, 999);
      }
    } finally {
      await burst?.finish();
    }
    source.close();
    _source = null;
    if (race) _races++;
    _status = race
        ? 'Unregistered during producer activity; late callback returned.'
        : 'Unregistered; register again to check recovery.';
  }

  @override
  Widget build(BuildContext context) {
    final (:width, :height, :colorShift) = _frame;
    final canRegister = _supported && !_busy && _source == null;
    final canSend = _supported && !_busy && _target != null;
    final canUnregister = _supported && !_busy && _source != null;
    final previewId = _textureId ?? _retiredTextureId;
    Widget preview(Widget child) => SizedBox(
      width: 210,
      height: 180,
      child: Center(
        child: AspectRatio(aspectRatio: width / height, child: child),
      ),
    );

    return Scaffold(
      appBar: AppBar(title: const Text('Farlink native texture smoke')),
      body: ListView(
        padding: const EdgeInsets.all(20),
        children: [
          Text(_supported ? _status : 'This test requires Windows or macOS.'),
          Text(
            'Texture: ${_textureId ?? "none"}  •  Source: $width×$height'
            '  •  Registrations: $_registrations  •  Unregister races: $_races',
          ),
          const SizedBox(height: 12),
          Wrap(
            spacing: 12,
            runSpacing: 8,
            children: [
              FilledButton(
                onPressed: canRegister ? () => _run(_register) : null,
                child: const Text('Register'),
              ),
              FilledButton(
                onPressed: canSend ? () => _run(_resize) : null,
                child: const Text('Resize + change colors'),
              ),
              OutlinedButton(
                onPressed: canSend ? () => _run(_hiddenChurn) : null,
                child: const Text('Hide texture + rapid resize burst'),
              ),
              OutlinedButton(
                onPressed: canSend ? () => _run(_manualMinimizeTail) : null,
                child: const Text('Arm one frame while minimized'),
              ),
              OutlinedButton(
                onPressed: canUnregister
                    ? () => _run(() => _unregister(race: false))
                    : null,
                child: const Text('Unregister'),
              ),
              OutlinedButton(
                onPressed: canSend
                    ? () => _run(() => _unregister(race: true))
                    : null,
                child: const Text('Race producer + unregister'),
              ),
            ],
          ),
          const SizedBox(height: 18),
          Wrap(
            spacing: 30,
            runSpacing: 12,
            children: [
              Column(
                children: [
                  const Text('Expected color order (not exact shades)'),
                  preview(
                    Column(
                      children: [
                        for (var row = 0; row < 2; row++)
                          Expanded(
                            child: Row(
                              children: [
                                for (var col = 0; col < 2; col++)
                                  Expanded(
                                    child: ColoredBox(
                                      color:
                                          _colors[smokeColorIndex(
                                            row * 2 + col,
                                            colorShift,
                                          )],
                                    ),
                                  ),
                              ],
                            ),
                          ),
                      ],
                    ),
                  ),
                ],
              ),
              Column(
                children: [
                  Text(
                    _retiredTextureId == null
                        ? 'Real Flutter external texture'
                        : 'Retired texture (must remain blank)',
                  ),
                  preview(
                    ColoredBox(
                      color: const Color(0xff171717),
                      child: previewId == null || _textureHidden
                          ? null
                          : Texture(
                              textureId: previewId,
                              filterQuality: FilterQuality.none,
                            ),
                    ),
                  ),
                ],
              ),
            ],
          ),
        ],
      ),
    );
  }
}
