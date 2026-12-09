import 'dart:async';

import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/main.dart';
import 'package:flutter/foundation.dart';
import 'package:flutter/services.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

class _WindowController extends FarlinkController {
  _WindowController({bool mobile = false}) : super(autoStartCore: false) {
    const peer = RemoteSessionState(
      remoteId: 'window-peer',
      displayName: 'Test host',
      status: 'connected',
      width: 1280,
      height: 720,
      displayCount: 2,
    );
    state = FarlinkAppState(
      activeSessionId: peer.remoteId,
      activeTextureId: 10,
      snapshot: CoreSnapshot(
        local: LocalDeviceState(platform: mobile ? 'android' : 'windows'),
        sessions: mobile ? const [] : [peer],
      ),
      sessionOverrides: mobile ? {peer.remoteId: peer} : const {},
    );
  }

  Completer<void>? pending;
  final windowCommands = <bool>[];
  final keys = <(int, bool)>[];

  FarlinkAppState get current => state;

  @override
  Future<void> setSmallWindowMode(bool enabled) async {
    windowCommands.add(enabled);
    state = state.copyWith(smallWindowMode: enabled);
    await pending?.future;
  }

  @override
  Future<void> setFullscreen(bool enabled) async {
    state = state.copyWith(fullscreen: enabled);
  }

  @override
  void sendKey({required int keyCode, required bool isDown}) {
    keys.add((keyCode, isDown));
    super.sendKey(keyCode: keyCode, isDown: isDown);
  }
}

const _ctrl = LogicalKeyboardKey.controlLeft;
const _alt = LogicalKeyboardKey.altLeft;
const _u = LogicalKeyboardKey.keyU;

Future<void> _mount(WidgetTester tester, _WindowController ctrl) async {
  tester.view.physicalSize = const Size(1000, 740);
  tester.view.devicePixelRatio = 1;
  addTearDown(tester.view.reset);
  await tester.pumpWidget(
    ProviderScope(
      overrides: [farlinkControllerProvider.overrideWith((_) => ctrl)],
      child: const FarlinkApp(),
    ),
  );
  await tester.pumpAndSettle();
}

Future<void> _pressModifiers(WidgetTester tester) async {
  await tester.sendKeyDownEvent(_ctrl);
  await tester.sendKeyDownEvent(_alt);
}

Future<void> _releaseModifiers(WidgetTester tester) async {
  await tester.sendKeyUpEvent(_alt);
  await tester.sendKeyUpEvent(_ctrl);
}

void main() {
  testWidgets(
    'windowed shortcut enters/restores once and uses the existing toolbar action',
    variant: const TargetPlatformVariant({
      TargetPlatform.windows,
      TargetPlatform.macOS,
    }),
    (tester) async {
      final ctrl = _WindowController();
      await _mount(tester, ctrl);
      final hint = defaultTargetPlatform == TargetPlatform.macOS
          ? '⌃⌥U'
          : 'Ctrl+Alt+U';

      await tester.tap(find.text('控制中心'));
      await tester.pumpAndSettle();
      await tester.tap(find.text('窗口'));
      await tester.pumpAndSettle();
      expect(find.text(hint), findsOneWidget);
      await _pressModifiers(tester);
      await tester.sendKeyEvent(_u);
      await _releaseModifiers(tester);
      expect(ctrl.windowCommands, isEmpty);
      expect(ctrl.keys, isEmpty);
      await tester.sendKeyEvent(LogicalKeyboardKey.escape);
      await tester.pumpAndSettle();

      // Ignore the old menu-close Escape release; start a fresh input trace.
      ctrl.keys.clear();
      final firstCommand = Completer<void>();
      ctrl.pending = firstCommand;
      await _pressModifiers(tester);
      await tester.sendKeyDownEvent(_u);
      await tester.sendKeyRepeatEvent(_u);
      await tester.sendKeyUpEvent(_u);
      // A distinct press during the native operation must not overlap it.
      await tester.sendKeyEvent(_u);
      expect(ctrl.windowCommands, [true]);
      expect(ctrl.current.smallWindowMode, isTrue);
      firstCommand.complete();
      ctrl.pending = null;
      await tester.pumpAndSettle();

      // A fresh U press now restores; no U down, repeat, or up went remotely.
      await tester.sendKeyDownEvent(_u);
      await tester.sendKeyRepeatEvent(_u);
      await tester.sendKeyUpEvent(_u);
      await _releaseModifiers(tester);
      await tester.pumpAndSettle();
      expect(ctrl.windowCommands, [true, false]);
      expect(ctrl.current.smallWindowMode, isFalse);
      expect(ctrl.keys, [
        (0xa2, true),
        (0xa4, true),
        (0xa4, false),
        (0xa2, false),
      ]);
      expect(HardwareKeyboard.instance.isControlPressed, isFalse);
      expect(HardwareKeyboard.instance.isAltPressed, isFalse);

      await tester.sendKeyEvent(_u);
      expect(ctrl.keys.sublist(ctrl.keys.length - 2), [
        (0x55, true),
        (0x55, false),
      ]);

      await _pressModifiers(tester);
      await tester.sendKeyEvent(_u);
      await _releaseModifiers(tester);
      await tester.pumpAndSettle();
      expect(ctrl.current.smallWindowMode, isTrue);
      await tester.tap(find.byIcon(LucideIcons.maximize2));
      await tester.pumpAndSettle();
      expect(ctrl.windowCommands, [true, false, true, false]);
      expect(ctrl.current.smallWindowMode, isFalse);
    },
  );

  testWidgets(
    'existing fullscreen shortcut and remote U are unchanged in fullscreen',
    variant: const TargetPlatformVariant({TargetPlatform.windows}),
    (tester) async {
      final ctrl = _WindowController();
      await _mount(tester, ctrl);
      await _pressModifiers(tester);
      await tester.sendKeyEvent(LogicalKeyboardKey.enter);
      await tester.pumpAndSettle();
      expect(ctrl.current.fullscreen, isTrue);
      expect(ctrl.keys.where((event) => event.$1 == 0x0d), isEmpty);

      await tester.sendKeyEvent(_u);
      await _releaseModifiers(tester);
      expect(ctrl.windowCommands, isEmpty);
      expect(ctrl.keys.where((event) => event.$1 == 0x55), [
        (0x55, true),
        (0x55, false),
      ]);
    },
  );

  testWidgets(
    'Windows AltGr-shaped input stays remote instead of resizing locally',
    variant: const TargetPlatformVariant({TargetPlatform.windows}),
    (tester) async {
      final ctrl = _WindowController();
      await _mount(tester, ctrl);

      // Windows can provide a synthetic Ctrl before right Alt for AltGr.
      const rightAlt = LogicalKeyboardKey.altRight;
      await tester.sendKeyDownEvent(_ctrl);
      await tester.sendKeyDownEvent(rightAlt);
      await tester.sendKeyEvent(_u, character: 'ú');
      await tester.sendKeyUpEvent(rightAlt);
      await tester.sendKeyUpEvent(_ctrl);
      expect(ctrl.windowCommands, isEmpty);
      expect(ctrl.keys, [
        (0xa2, true),
        (0xa5, true),
        (0x55, true),
        (0x55, false),
        (0xa5, false),
        (0xa2, false),
      ]);
    },
  );

  for (final (mobile, platform) in [
    (true, TargetPlatform.android),
    (false, TargetPlatform.linux),
  ]) {
    testWidgets(
      '${mobile ? 'Mobile' : 'Unsupported desktop platform'} keeps U remote',
      variant: TargetPlatformVariant({platform}),
      (tester) async {
        final ctrl = _WindowController(mobile: mobile);
        await _mount(tester, ctrl);
        await _pressModifiers(tester);
        await tester.sendKeyEvent(_u);
        await _releaseModifiers(tester);
        expect(ctrl.windowCommands, isEmpty);
        expect(ctrl.keys.where((event) => event.$1 == 0x55), [
          (0x55, true),
          (0x55, false),
        ]);
      },
    );
  }
}
