import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/core/foreground_shortcuts.dart';
import 'package:farlink_app/core/session_media.dart';
import 'package:farlink_app/main.dart';
import 'package:flutter/gestures.dart';
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';

const _option = LogicalKeyboardKey.altLeft;
const _tab = LogicalKeyboardKey.tab;
const _command = LogicalKeyboardKey.metaLeft;
const _control = LogicalKeyboardKey.controlRight;
const _peer = 'windows-peer';

class _KeyboardController extends FarlinkController {
  _KeyboardController({bool swap = false, this.shortcuts = ForegroundShortcuts.defaults})
    : super(autoStartCore: false) {
    show(swap: swap);
  }

  final ForegroundShortcuts shortcuts;
  final wire = <(String, int, bool)>[];
  final viewportFocus = <(String, bool)>[];
  final pointer = <(int, int)>[];
  bool get fullscreen => state.fullscreen;

  void show({bool swap = false, bool watch = false, String id = _peer, int binding = 1}) {
    final peer = RemoteSessionState(
      remoteId: id,
      displayName: 'Windows test fixture',
      status: 'connected',
      platform: 'windows',
      width: 1280,
      height: 720,
      ctrlCommandSwap: swap,
      watchOnly: watch,
      media: SessionMediaState(binding: binding),
    );
    state = FarlinkAppState(
      activeSessionId: id,
      activeTextureId: 1,
      snapshot: CoreSnapshot(
        coreLoaded: true,
        local: LocalDeviceState(platform: 'macos', foregroundShortcuts: shortcuts),
        sessions: [peer],
      ),
    );
  }

  void disconnectNotice() => state = const FarlinkAppState();

  @override
  void sendDesktopKeyEdge(String remoteId, int keyCode, bool isDown) {
    wire.add((remoteId, keyCode, isDown));
  }

  @override
  void sendMouse({
    required int actionFlag,
    required double normX,
    required double normY,
    double dx = 0,
    double dy = 0,
    double wheelY = 0,
  }) {
    pointer.add((actionFlag, wire.length));
  }

  @override
  void setSessionViewportFocused(String remoteId, bool focused) {
    viewportFocus.add((remoteId, focused));
  }

  @override
  Future<void> setFullscreen(bool enabled) async {
    state = state.copyWith(fullscreen: enabled);
  }
}

Future<FocusNode> _mount(WidgetTester tester, _KeyboardController ctrl, {FocusNode? outside}) async {
  tester.view.physicalSize = const Size(1024, 768);
  tester.view.devicePixelRatio = 1;
  addTearDown(tester.view.reset);
  await tester.pumpWidget(
    Stack(textDirection: TextDirection.ltr, children: [
      ProviderScope(
        overrides: [farlinkControllerProvider.overrideWith((_) => ctrl)],
        child: const FarlinkApp(),
      ),
      if (outside != null) Focus(focusNode: outside, child: const SizedBox.shrink()),
    ]),
  );
  await tester.pumpAndSettle();
  return FocusManager.instance.primaryFocus!;
}

Future<void> _chord(WidgetTester tester, LogicalKeyboardKey modifier, LogicalKeyboardKey key) async {
  await tester.sendKeyDownEvent(modifier);
  await tester.sendKeyEvent(key);
  await tester.sendKeyUpEvent(modifier);
}

void main() {
  const mac = TargetPlatformVariant({TargetPlatform.macOS});

  testWidgets('Option+Tab is sent as ordered Windows Alt and Tab edges', variant: mac, (tester) async {
    final ctrl = _KeyboardController();
    await _mount(tester, ctrl);
    await tester.sendKeyDownEvent(_option);
    expect(ctrl.wire, [(_peer, 0xa4, true)]);
    await tester.sendKeyEvent(_tab);
    await tester.sendKeyUpEvent(_option);
    expect(ctrl.wire, [(_peer, 0xa4, true), (_peer, 9, true), (_peer, 9, false), (_peer, 0xa4, false)]);
  });

  testWidgets('a held modifier reaches the host on press and stays down until released', variant: mac, (tester) async {
    final ctrl = _KeyboardController();
    await _mount(tester, ctrl);
    final mouse = TestPointer(1, PointerDeviceKind.mouse);
    final center = tester.getCenter(find.byType(Texture));
    await tester.sendKeyDownEvent(_option);
    expect(ctrl.wire, [(_peer, 0xa4, true)]);
    await tester.sendEventToBinding(mouse.hover(center));
    await tester.sendEventToBinding(mouse.down(center));
    await tester.sendEventToBinding(mouse.up());
    expect(ctrl.wire, [(_peer, 0xa4, true)]);
    await tester.sendKeyUpEvent(_option);
    expect(ctrl.pointer, [(0, 1), (1, 1), (2, 1)]);
    expect(ctrl.wire, [(_peer, 0xa4, true), (_peer, 0xa4, false)]);
  });

  testWidgets('swap change while held pairs old ups and maps the next stroke', variant: mac, (tester) async {
    final ctrl = _KeyboardController(swap: true);
    await _mount(tester, ctrl);
    await tester.sendKeyDownEvent(_command);
    await tester.sendKeyDownEvent(_control);
    await tester.sendKeyEvent(LogicalKeyboardKey.keyC);
    ctrl.show(swap: false);
    await tester.sendKeyUpEvent(_control);
    await tester.sendKeyUpEvent(_command);
    await _chord(tester, _command, LogicalKeyboardKey.keyC);
    expect(ctrl.wire, [
      (_peer, 0xa2, true), (_peer, 0x5c, true),
      (_peer, 0x43, true), (_peer, 0x43, false),
      (_peer, 0x5c, false), (_peer, 0xa2, false),
      (_peer, 0x5b, true), (_peer, 0x43, true),
      (_peer, 0x43, false), (_peer, 0x5b, false),
    ]);
  });

  testWidgets('focus and watch transitions release held input and retire stray ups', variant: mac, (tester) async {
    final ctrl = _KeyboardController(swap: true);
    final outside = FocusNode();
    final viewport = await _mount(tester, ctrl, outside: outside);
    expect(ctrl.viewportFocus.last, (_peer, true));
    await tester.sendKeyDownEvent(_option);
    await tester.sendKeyDownEvent(_tab);
    outside.requestFocus();
    await tester.pump();
    expect(ctrl.viewportFocus.last, (_peer, false));
    await tester.tapAt(tester.getCenter(find.byType(Texture)));
    await tester.pump();
    expect(viewport.hasPrimaryFocus, isTrue);
    await tester.sendKeyUpEvent(_tab);
    await tester.sendKeyUpEvent(_option);
    expect(ctrl.wire, [
      (_peer, 0xa4, true), (_peer, 9, true),
      (_peer, 0xe8, true), (_peer, 0xe8, false),
      (_peer, 0xa4, false), (_peer, 9, false),
    ]);

    ctrl.wire.clear();
    await tester.sendKeyDownEvent(_command);
    await tester.sendKeyDownEvent(LogicalKeyboardKey.keyC);
    ctrl.show(swap: true, watch: true);
    await tester.pump();
    expect(ctrl.viewportFocus.last, (_peer, false));
    ctrl.show(swap: true);
    await tester.pump();
    await tester.sendKeyUpEvent(_command);
    await tester.sendKeyUpEvent(LogicalKeyboardKey.keyC);
    expect(ctrl.wire, [(_peer, 0xa2, true), (_peer, 0x43, true), (_peer, 0xa2, false), (_peer, 0x43, false)]);
    await tester.pumpWidget(const SizedBox.shrink());
    outside.dispose();
  });

  testWidgets('disconnect and peer switch never release a key onto another peer', variant: mac, (tester) async {
    final ctrl = _KeyboardController(swap: true);
    await _mount(tester, ctrl);
    await tester.sendKeyDownEvent(_command);
    await tester.sendKeyDownEvent(LogicalKeyboardKey.keyC);
    ctrl.show(id: 'other-peer');
    await tester.pump();
    await tester.sendKeyUpEvent(_command);
    await tester.sendKeyUpEvent(LogicalKeyboardKey.keyC);
    await tester.sendKeyDownEvent(_option);
    await tester.sendKeyDownEvent(_tab);
    ctrl.disconnectNotice();
    await tester.pump();
    await tester.sendKeyUpEvent(_option);
    await tester.sendKeyUpEvent(_tab);
    expect(ctrl.wire, [
      (_peer, 0xa2, true), (_peer, 0x43, true), (_peer, 0xa2, false), (_peer, 0x43, false),
      ('other-peer', 0xa4, true), ('other-peer', 9, true),
      ('other-peer', 0xa4, false), ('other-peer', 9, false),
    ]);
    expect(ctrl.viewportFocus, [(_peer, true), (_peer, false), ('other-peer', true), ('other-peer', false)]);
  });

  testWidgets('same-device reconnect retires a modifier held on the previous connection', variant: mac, (tester) async {
    final ctrl = _KeyboardController();
    await _mount(tester, ctrl);
    await tester.sendKeyDownEvent(_option);
    ctrl.show(binding: 2);
    await tester.pump();
    ctrl.wire.clear();
    await tester.sendKeyUpEvent(_option);
    expect(ctrl.wire, isEmpty);

    await _chord(tester, _option, _tab);
    expect(ctrl.wire, [(_peer, 0xa4, true), (_peer, 9, true), (_peer, 9, false), (_peer, 0xa4, false)]);
  });

  testWidgets('local shortcuts keep their main key here and let go of the forwarded modifiers', variant: mac, (tester) async {
    final ctrl = _KeyboardController(
      swap: true,
      shortcuts: ForegroundShortcuts.fromCore({
        'fullscreen': [5, 9], // Ctrl+Shift+F
        'local': [[8, 14]], // Command+K
      })!,
    );
    await _mount(tester, ctrl);
    await _chord(tester, _command, LogicalKeyboardKey.keyQ);
    await _chord(tester, _command, LogicalKeyboardKey.keyK);
    expect(ctrl.wire, [
      (_peer, 0xa2, true), (_peer, 0xa2, false),
      (_peer, 0xa2, true), (_peer, 0xa2, false),
    ]);
    ctrl.wire.clear();
    await tester.sendKeyDownEvent(_command);
    await tester.sendKeyEvent(LogicalKeyboardKey.keyK);
    await tester.sendKeyEvent(LogicalKeyboardKey.keyC);
    await tester.sendKeyUpEvent(_command);
    expect(ctrl.wire, [
      (_peer, 0xa2, true), (_peer, 0xa2, false),
      (_peer, 0xa2, true), (_peer, 0x43, true), (_peer, 0x43, false), (_peer, 0xa2, false),
    ]);
    ctrl.wire.clear();
    await tester.sendKeyDownEvent(_control);
    await tester.sendKeyDownEvent(LogicalKeyboardKey.shiftLeft);
    await tester.sendKeyEvent(LogicalKeyboardKey.keyF);
    await tester.sendKeyUpEvent(LogicalKeyboardKey.shiftLeft);
    await tester.sendKeyUpEvent(_control);
    expect(ctrl.fullscreen, isTrue);
    // The swapped Control is the host's Win key: the unassigned key in between
    // keeps its release from opening the Start menu.
    expect(ctrl.wire, [
      (_peer, 0x5c, true), (_peer, 0xa0, true),
      (_peer, 0xe8, true), (_peer, 0xe8, false),
      (_peer, 0x5c, false), (_peer, 0xa0, false),
    ]);
  });

  testWidgets('inactive app releases and refuses keyboard input until resumed', variant: mac, (tester) async {
    final ctrl = _KeyboardController();
    await _mount(tester, ctrl);
    await tester.sendKeyDownEvent(_option);
    await tester.sendKeyDownEvent(_tab);
    tester.binding.handleAppLifecycleStateChanged(AppLifecycleState.inactive);
    await tester.sendKeyEvent(LogicalKeyboardKey.keyC);
    tester.binding.handleAppLifecycleStateChanged(AppLifecycleState.resumed);
    await tester.sendKeyUpEvent(_option);
    await tester.sendKeyUpEvent(_tab);
    expect(ctrl.wire, [
      (_peer, 0xa4, true), (_peer, 9, true),
      (_peer, 0xe8, true), (_peer, 0xe8, false),
      (_peer, 0xa4, false), (_peer, 9, false),
    ]);
  });

  testWidgets('a Win key held across app deactivation is released without a Start menu tap', variant: mac, (tester) async {
    final ctrl = _KeyboardController();
    await _mount(tester, ctrl);
    await tester.sendKeyDownEvent(_command);
    tester.binding.handleAppLifecycleStateChanged(AppLifecycleState.inactive);
    tester.binding.handleAppLifecycleStateChanged(AppLifecycleState.resumed);
    await tester.sendKeyUpEvent(_command);
    expect(ctrl.wire, [
      (_peer, 0x5b, true),
      (_peer, 0xe8, true), (_peer, 0xe8, false),
      (_peer, 0x5b, false),
    ]);
  });
}
