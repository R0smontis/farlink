import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/main.dart';
import 'package:farlink_app/ui/session/floating_ball.dart';
import 'package:flutter/foundation.dart';
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

const _ctrl = LogicalKeyboardKey.controlLeft;
const _slash = LogicalKeyboardKey.backslash;
const _rightAlt = LogicalKeyboardKey.altRight;

class _Controller extends FarlinkController {
  _Controller({bool fullscreen = true, bool mobile = false})
    : super(autoStartCore: false) {
    show(fullscreen: fullscreen, mobile: mobile);
  }

  final input = <(int, bool)>[];
  int releases = 0;

  void show({
    bool fullscreen = true,
    bool watchOnly = false,
    bool mobile = false,
  }) {
    final peer = RemoteSessionState(
      remoteId: 'toolbar-peer',
      displayName: 'Test host',
      status: 'connected',
      width: 1280,
      height: 720,
      watchOnly: watchOnly,
    );
    state = FarlinkAppState(
      activeSessionId: peer.remoteId,
      activeTextureId: 10,
      fullscreen: fullscreen,
      snapshot: CoreSnapshot(
        local: LocalDeviceState(platform: mobile ? 'android' : 'windows'),
        sessions: mobile ? const [] : [peer],
      ),
      sessionOverrides: mobile ? {peer.remoteId: peer} : const {},
    );
  }

  void end() {
    releaseSessionInput();
    state = const FarlinkAppState();
  }

  @override
  Future<void> setFullscreen(bool enabled) async {
    state = state.copyWith(fullscreen: enabled);
  }

  @override
  void sendKey({required int keyCode, required bool isDown}) {
    input.add((keyCode, isDown));
    super.sendKey(keyCode: keyCode, isDown: isDown);
  }

  @override
  void releaseSessionInput() {
    releases++;
    super.releaseSessionInput();
  }
}

Future<FocusNode> _mount(
  WidgetTester tester,
  _Controller ctrl, {
  FocusNode? otherFocus,
  ValueChanged<KeyEvent>? otherKey,
}) async {
  tester.view.physicalSize = const Size(1050, 760);
  tester.view.devicePixelRatio = 1;
  addTearDown(tester.view.reset);
  await tester.pumpWidget(
    Stack(
      textDirection: TextDirection.ltr,
      children: [
        ProviderScope(
          overrides: [farlinkControllerProvider.overrideWith((_) => ctrl)],
          child: const FarlinkApp(),
        ),
        if (otherFocus != null)
          Focus(
            focusNode: otherFocus,
            onKeyEvent: (_, event) {
              otherKey?.call(event);
              return KeyEventResult.ignored;
            },
            child: const SizedBox.shrink(),
          ),
      ],
    ),
  );
  await tester.pumpAndSettle();
  return FocusManager.instance.primaryFocus!;
}

bool _toolbarVisible(WidgetTester tester) {
  final topBar = find.byWidgetPredicate(
    (widget) =>
        widget.runtimeType.toString() == '_SessionTopBar' ||
        widget.runtimeType.toString() == '_MacFullscreenNotchTopBar',
  );
  return tester.getTopLeft(topBar).dy >= 0;
}

Future<void> _shortcut(WidgetTester tester) async {
  await tester.sendKeyDownEvent(_ctrl);
  await tester.sendKeyEvent(_slash);
  await tester.sendKeyUpEvent(_ctrl);
  await tester.pumpAndSettle();
}

void main() {
  testWidgets(
    'fullscreen shortcut toggles the same toolbar as its visible menu hint',
    variant: const TargetPlatformVariant({
      TargetPlatform.windows,
      TargetPlatform.macOS,
    }),
    (tester) async {
      final ctrl = _Controller();
      await _mount(tester, ctrl);
      final isMac = defaultTargetPlatform == TargetPlatform.macOS;
      expect(_toolbarVisible(tester), isMac);
      if (isMac) {
        // On macOS fullscreen, the info-only notch top bar remains permanently
        // pinned while all interactive controls move into the floating ball.
        expect(
          find.byWidgetPredicate(
            (w) => w.runtimeType.toString() == '_MacFullscreenNotchTopBar',
          ),
          findsOneWidget,
        );
        await tester.tap(
          find.descendant(
            of: find.byType(FloatingBallOverlay),
            matching: find.byType(ShadButton),
          ),
        );
        await tester.pumpAndSettle();
        await tester.tap(find.text('工具'));
        await tester.pumpAndSettle();
        expect(find.text('⌃\\'), findsOneWidget);
        return;
      }

      await tester.sendKeyDownEvent(_ctrl);
      await tester.sendKeyDownEvent(_slash);
      await tester.pumpAndSettle();
      expect(_toolbarVisible(tester), isTrue);
      await tester.sendKeyRepeatEvent(_slash);
      await tester.sendKeyRepeatEvent(_slash);
      await tester.sendKeyUpEvent(_ctrl);
      await tester.sendKeyUpEvent(_slash);
      await tester.pumpAndSettle();
      expect(_toolbarVisible(tester), isTrue);
      // Control reaches the host as it is pressed; the backslash never does.
      expect(ctrl.input, [(0xa2, true)]);

      await tester.tap(
        find.descendant(
          of: find.byType(FloatingBallOverlay),
          matching: find.byType(ShadButton),
        ),
      );
      await tester.pumpAndSettle();
      await tester.tap(find.text('工具'));
      await tester.pumpAndSettle();
      expect(find.text('Ctrl+\\'), findsOneWidget);
      final beforeMenuChord = ctrl.input.length;
      await _shortcut(tester);
      expect(ctrl.input, hasLength(beforeMenuChord));
      expect(_toolbarVisible(tester), isTrue);
      await tester.tap(find.text('显示工具栏'));
      await tester.pumpAndSettle();
      expect(_toolbarVisible(tester), isFalse);

      await tester.sendKeyEvent(LogicalKeyboardKey.escape);
      await tester.pumpAndSettle();
      await _shortcut(tester);
      expect(_toolbarVisible(tester), isTrue);
    },
  );

  testWidgets(
    'focus and viewing transitions never release a locally consumed backslash remotely',
    variant: const TargetPlatformVariant({TargetPlatform.windows}),
    (tester) async {
      final ctrl = _Controller();
      final away = FocusNode(debugLabel: 'Outside remote viewport');
      final outside = <KeyEvent>[];
      final remoteFocus = await _mount(
        tester,
        ctrl,
        otherFocus: away,
        otherKey: outside.add,
      );
      await tester.sendKeyDownEvent(_ctrl);
      await tester.sendKeyDownEvent(_slash);
      await tester.pumpAndSettle();
      expect(_toolbarVisible(tester), isTrue);

      final beforeBlur = ctrl.releases;
      away.requestFocus();
      await tester.pump();
      expect(away.hasPrimaryFocus, isTrue);
      expect(ctrl.releases, beforeBlur + 1);
      remoteFocus.requestFocus();
      await tester.pump();
      expect(remoteFocus.hasPrimaryFocus, isTrue);
      await tester.sendKeyRepeatEvent(_slash);
      await tester.sendKeyUpEvent(_slash);
      await tester.sendKeyUpEvent(_ctrl);
      expect(ctrl.input.where((event) => event.$1 == 0xdc), isEmpty);
      expect(_toolbarVisible(tester), isTrue);

      // This local control still works in watch-only, and changing the mode
      // before lifting the key doesn't turn its release into remote input.
      ctrl.show(watchOnly: true);
      await tester.pumpAndSettle();
      final beforeWatch = ctrl.input.length;
      await tester.sendKeyDownEvent(_ctrl);
      await tester.sendKeyDownEvent(_slash);
      await tester.pumpAndSettle();
      expect(_toolbarVisible(tester), isFalse);
      ctrl.show();
      await tester.pumpAndSettle();
      await tester.sendKeyRepeatEvent(_slash);
      await tester.sendKeyUpEvent(_slash);
      await tester.sendKeyUpEvent(_ctrl);
      expect(ctrl.input.skip(beforeWatch).where((e) => e.$1 == 0xdc), isEmpty);

      // Lift the local key while focus is elsewhere. A subsequent physical
      // stroke is still fresh instead of being lost to the old key lease.
      await tester.sendKeyDownEvent(_ctrl);
      await tester.sendKeyDownEvent(_slash);
      await tester.pumpAndSettle();
      expect(_toolbarVisible(tester), isTrue);
      away.requestFocus();
      await tester.pump();
      await tester.sendKeyUpEvent(_slash);
      await tester.sendKeyUpEvent(_ctrl);
      final beforeAwayChord = ctrl.input.length;
      outside.clear();
      await _shortcut(tester);
      expect(outside.map((event) => event.logicalKey), [
        _ctrl,
        _slash,
        _slash,
        _ctrl,
      ]);
      expect(ctrl.input, hasLength(beforeAwayChord));
      expect(_toolbarVisible(tester), isTrue);
      remoteFocus.requestFocus();
      await tester.pump();
      await _shortcut(tester);
      expect(_toolbarVisible(tester), isFalse);

      await tester.pumpWidget(const SizedBox.shrink());
      away.dispose();
    },
  );

  testWidgets(
    'leaving fullscreen or recreating the view does not swallow a new remote stroke',
    variant: const TargetPlatformVariant({TargetPlatform.windows}),
    (tester) async {
      final ctrl = _Controller();
      await _mount(tester, ctrl);
      await tester.sendKeyDownEvent(_ctrl);
      await tester.sendKeyDownEvent(_slash);
      await tester.pumpAndSettle();
      expect(_toolbarVisible(tester), isTrue);

      // Use the existing local Ctrl+Alt+Enter exit while backslash is held.
      await tester.sendKeyDownEvent(LogicalKeyboardKey.altLeft);
      await tester.sendKeyEvent(LogicalKeyboardKey.enter);
      await tester.sendKeyUpEvent(LogicalKeyboardKey.altLeft);
      await tester.pumpAndSettle();
      await tester.sendKeyRepeatEvent(_slash);
      await tester.sendKeyUpEvent(_slash);
      expect(ctrl.input.where((event) => event.$1 == 0xdc), isEmpty);
      await tester.sendKeyEvent(_slash);
      await tester.sendKeyUpEvent(_ctrl);
      expect(ctrl.input.where((event) => event.$1 == 0xdc), [
        (0xdc, true),
        (0xdc, false),
      ]);

      ctrl.show();
      await tester.pumpAndSettle();
      await tester.sendKeyDownEvent(_ctrl);
      await tester.sendKeyDownEvent(_slash);
      ctrl.end();
      await tester.pumpAndSettle();
      await tester.sendKeyUpEvent(_slash);
      await tester.sendKeyUpEvent(_ctrl);

      ctrl.show(fullscreen: false);
      await tester.pumpAndSettle();
      ctrl.input.clear();
      await _shortcut(tester);
      expect(ctrl.input, [
        (0xa2, true),
        (0xdc, true),
        (0xdc, false),
        (0xa2, false),
      ]);
    },
  );

  testWidgets(
    'synthetic sync and AltGr do not pin a Windows fullscreen toolbar',
    variant: const TargetPlatformVariant({TargetPlatform.windows}),
    (tester) async {
      final ctrl = _Controller();
      await _mount(tester, ctrl);
      final keys = HardwareKeyboard.instance;
      await tester.sendKeyDownEvent(_ctrl);
      keys.handleKeyEvent(
        const KeyDownEvent(
          physicalKey: PhysicalKeyboardKey.backslash,
          logicalKey: _slash,
          timeStamp: Duration.zero,
          synthesized: true,
        ),
      );
      keys.handleKeyEvent(
        const KeyUpEvent(
          physicalKey: PhysicalKeyboardKey.backslash,
          logicalKey: _slash,
          timeStamp: Duration.zero,
          synthesized: true,
        ),
      );
      await tester.sendKeyUpEvent(_ctrl);
      await tester.pumpAndSettle();
      expect(_toolbarVisible(tester), isFalse);
      expect(ctrl.input, [(0xa2, true), (0xa2, false)]);

      ctrl.input.clear();
      await tester.sendKeyDownEvent(_ctrl);
      await tester.sendKeyDownEvent(_rightAlt);
      await tester.sendKeyEvent(_slash);
      await tester.sendKeyUpEvent(_rightAlt);
      await tester.sendKeyUpEvent(_ctrl);
      await tester.pumpAndSettle();
      expect(_toolbarVisible(tester), isFalse);
      expect(ctrl.input, [
        (0xa2, true),
        (0xa5, true),
        (0xdc, true),
        (0xdc, false),
        (0xa5, false),
        (0xa2, false),
      ]);
    },
  );

  for (final (platform, fullscreen, mobile) in [
    (TargetPlatform.windows, false, false),
    (TargetPlatform.android, true, true),
    (TargetPlatform.linux, true, false),
  ]) {
    testWidgets(
      'ordinary Control+backslash stays remote ($platform, fullscreen=$fullscreen)',
      variant: TargetPlatformVariant({platform}),
      (tester) async {
        final ctrl = _Controller(fullscreen: fullscreen, mobile: mobile);
        await _mount(tester, ctrl);
        await _shortcut(tester);
        expect(ctrl.input, [
          (0xa2, true),
          (0xdc, true),
          (0xdc, false),
          (0xa2, false),
        ]);
        if (!mobile) {
          expect(_toolbarVisible(tester), !fullscreen);
        }
      },
    );
  }
}
