import 'dart:async';

import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/core/foreground_shortcuts.dart';
import 'package:farlink_app/core/session_media.dart';
import 'package:farlink_app/main.dart';
import 'package:farlink_app/ui/session/remote_key_code.dart';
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
  final commits = <Map<String, dynamic>>[];
  final viewportFocus = <(String, bool)>[];
  final capture = <bool>[];
  final captureBindings = <int>[];
  @override
  Map<String, dynamic>? sendSessionMediaRequest(String remoteId, Map<String, dynamic> request) {
    if (request['op'] == 'session_text') {
      commits.add(request);
      return {'ok': true};
    }
    if (request['op'] != 'pointer_capture') return null;
    capture.add(request['enabled'] as bool);
    captureBindings.add(request['media_binding'] as int);
    return {'ok': true};
  }
  final pointer = <(int, int)>[];
  bool get fullscreen => state.fullscreen;

  void show({bool swap = false, bool watch = false, String id = _peer, int binding = 1, bool auto = false, bool menu = false, int? editor}) {
    final peer = RemoteSessionState(
      remoteId: id,
      displayName: 'Windows test fixture',
      status: 'connected',
      platform: editor == null ? 'windows' : 'android',
      androidEditor: editor ?? 0,
      width: 1280,
      height: 720,
      ctrlCommandSwap: swap,
      watchOnly: watch,
      supportsRelativeMouse: auto,
      cursor: auto && !menu
          ? const RemoteCursorState(visible: false, hiddenByHost: true)
          : RemoteCursorState.initial,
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

  testWidgets('desktop IME commits only the selected candidate into the same Android editor',
      variant: const TargetPlatformVariant({TargetPlatform.macOS, TargetPlatform.windows}),
      (tester) async {
    final ctrl = _KeyboardController();
    await _mount(tester, ctrl);
    expect(tester.testTextInput.hasAnyClients, isFalse);
    ctrl.show(editor: 7);
    await tester.pump();
    expect(tester.testTextInput.hasAnyClients, isTrue);
    void edit(String text, [int? mark]) {
      tester.testTextInput.updateEditingValue(TextEditingValue(
        text: text, selection: TextSelection.collapsed(offset: text.length),
        composing: mark == null ? TextRange.empty : TextRange(start: mark, end: text.length),
      ));
    }
    await tester.sendKeyEvent(LogicalKeyboardKey.keyZ);
    edit('zhong', 0);
    await tester.pump();
    await tester.sendKeyEvent(LogicalKeyboardKey.space);
    await tester.sendKeyEvent(LogicalKeyboardKey.backspace);
    expect(ctrl.commits, isEmpty);
    expect(ctrl.wire, isEmpty);
    edit('中wen', 1);
    edit('中文');
    edit('中文');
    await tester.pump();
    expect(ctrl.commits.map((c) => c['text']), ['中', '文']);
    expect(ctrl.commits.first, {
      'op': 'session_text', 'media_binding': 1, 'editor': 7, 'text': '中',
    });
    await tester.sendKeyEvent(LogicalKeyboardKey.backspace);
    expect(ctrl.wire, [(_peer, 8, true), (_peer, 8, false)]);
    edit('中文pin', 2);
    await tester.pump();
    ctrl.show(editor: 8);
    await tester.pump();
    expect(ctrl.commitAndroidText(_peer, 1, 7, '旧'), isFalse);
    edit('新');
    await tester.pump();
    expect(ctrl.commits.map((c) => c['text']), ['中', '文', '新']);
    expect(ctrl.commits.last['editor'], 8);
    ctrl.show(editor: 8, watch: true);
    await tester.pump();
    expect(tester.testTextInput.hasAnyClients, isFalse);
    expect(ctrl.commitAndroidText(_peer, 1, 8, '拒绝'), isFalse);
    ctrl.show(editor: 0, binding: 2);
    await tester.pump();
    ctrl.wire.clear();
    await tester.sendKeyEvent(LogicalKeyboardKey.keyW);
    expect(ctrl.wire, [(_peer, 0x57, true), (_peer, 0x57, false)]);
  });

  test('function keys and consumer HID codes keep their own usage page', () {
    for (var n = 0; n < 12; n++) {
      expect(remoteKeyCode(PhysicalKeyboardKey(0x00070068 + n)), 0x7c + n);
    }
    expect(remoteKeyCode(const PhysicalKeyboardKey(0x000c00e2)), 0xad);
    expect(remoteKeyCode(const PhysicalKeyboardKey(0x000c00ea)), 0xae);
    expect(remoteKeyCode(const PhysicalKeyboardKey(0x000c00e9)), 0xaf);
    expect(remoteKeyCode(PhysicalKeyboardKey.altLeft), 0xa4);
    expect(remoteKeyCode(PhysicalKeyboardKey.numpadBackspace), 0x08);
    expect(remoteKeyCode(PhysicalKeyboardKey.numpadClear), 0x0c);
    expect(remoteKeyCode(const PhysicalKeyboardKey(0x000d00e2)), isNull);
    expect(remoteKeyCode(PhysicalKeyboardKey.power), isNull);
  });

  testWidgets('Windows sends both edges through the keyboard event pipeline',
      variant: const TargetPlatformVariant({TargetPlatform.windows}), (tester) async {
    final ctrl = _KeyboardController();
    await _mount(tester, ctrl);
    for (final (key, physical, code) in const [
      (LogicalKeyboardKey.browserBack, PhysicalKeyboardKey.browserBack, 0xa6),
      (LogicalKeyboardKey.mediaPlayPause, PhysicalKeyboardKey.mediaPlayPause, 0xb3),
      (LogicalKeyboardKey.launchMail, PhysicalKeyboardKey.launchMail, 0xb4),
      (LogicalKeyboardKey.audioVolumeMute, PhysicalKeyboardKey.audioVolumeMute, 0xad),
      (LogicalKeyboardKey.numpadComma, PhysicalKeyboardKey.numpadComma, 0x6c),
      (LogicalKeyboardKey.help, PhysicalKeyboardKey.help, 0x2f),
    ]) {
      await tester.sendKeyEvent(key, physicalKey: physical);
      expect(ctrl.wire, [(_peer, code, true), (_peer, code, false)]);
      ctrl.wire.clear();
    }
  });

  testWidgets('extended keys preserve both edges at the viewport',
      variant: const TargetPlatformVariant({TargetPlatform.windows}), (tester) async {
    final ctrl = _KeyboardController();
    final focus = await _mount(tester, ctrl);
    // Flutter's raw Windows test simulator lacks some media and IME keys.
    // Exercise the actual focused handler with their physical HID codes.
    for (final (key, physical, code) in const [
      (LogicalKeyboardKey.browserBack, PhysicalKeyboardKey.browserBack, 0xa6),
      (LogicalKeyboardKey.browserForward, PhysicalKeyboardKey.browserForward, 0xa7),
      (LogicalKeyboardKey.browserRefresh, PhysicalKeyboardKey.browserRefresh, 0xa8),
      (LogicalKeyboardKey.browserStop, PhysicalKeyboardKey.browserStop, 0xa9),
      (LogicalKeyboardKey.browserSearch, PhysicalKeyboardKey.browserSearch, 0xaa),
      (LogicalKeyboardKey.browserFavorites, PhysicalKeyboardKey.browserFavorites, 0xab),
      (LogicalKeyboardKey.browserHome, PhysicalKeyboardKey.browserHome, 0xac),
      (LogicalKeyboardKey.audioVolumeMute, PhysicalKeyboardKey.audioVolumeMute, 0xad),
      (LogicalKeyboardKey.audioVolumeDown, PhysicalKeyboardKey.audioVolumeDown, 0xae),
      (LogicalKeyboardKey.audioVolumeUp, PhysicalKeyboardKey.audioVolumeUp, 0xaf),
      (LogicalKeyboardKey.mediaTrackNext, PhysicalKeyboardKey.mediaTrackNext, 0xb0),
      (LogicalKeyboardKey.mediaTrackPrevious, PhysicalKeyboardKey.mediaTrackPrevious, 0xb1),
      (LogicalKeyboardKey.mediaStop, PhysicalKeyboardKey.mediaStop, 0xb2),
      (LogicalKeyboardKey.mediaPlayPause, PhysicalKeyboardKey.mediaPlayPause, 0xb3),
      (LogicalKeyboardKey.launchMail, PhysicalKeyboardKey.launchMail, 0xb4),
      (LogicalKeyboardKey.launchMediaPlayer, PhysicalKeyboardKey.mediaSelect, 0xb5),
      (LogicalKeyboardKey.launchApplication1, PhysicalKeyboardKey.launchApp1, 0xb6),
      (LogicalKeyboardKey.launchApplication2, PhysicalKeyboardKey.launchApp2, 0xb7),
      (LogicalKeyboardKey.f13, PhysicalKeyboardKey.f13, 0x7c),
      (LogicalKeyboardKey.f24, PhysicalKeyboardKey.f24, 0x87),
      (LogicalKeyboardKey.contextMenu, PhysicalKeyboardKey.contextMenu, 0x5d),
      (LogicalKeyboardKey.numpadEqual, PhysicalKeyboardKey.numpadEqual, 0x92),
      (LogicalKeyboardKey.numpadComma, PhysicalKeyboardKey.numpadComma, 0x6c),
      (LogicalKeyboardKey.help, PhysicalKeyboardKey.help, 0x2f),
      (LogicalKeyboardKey.convert, PhysicalKeyboardKey.convert, 0x1c),
      (LogicalKeyboardKey.nonConvert, PhysicalKeyboardKey.nonConvert, 0x1d),
      (LogicalKeyboardKey.lang1, PhysicalKeyboardKey.lang1, 0x15),
      (LogicalKeyboardKey.lang2, PhysicalKeyboardKey.lang2, 0x19),
    ]) {
      focus.onKeyEvent!(focus, KeyDownEvent(
        physicalKey: physical, logicalKey: key, timeStamp: Duration.zero,
      ));
      focus.onKeyEvent!(focus, KeyUpEvent(
        physicalKey: physical, logicalKey: key, timeStamp: const Duration(milliseconds: 1),
      ));
      expect(ctrl.wire, [(_peer, code, true), (_peer, code, false)]);
      ctrl.wire.clear();
    }
  });

  testWidgets('intercepted media repeats and forced releases stay on the original peer',
      variant: const TargetPlatformVariant({TargetPlatform.windows}), (tester) async {
    final ctrl = _KeyboardController();
    await _mount(tester, ctrl);
    const channel = MethodChannel('cn.farlink.app/native');
    Future<void> edge(int vk, bool down, {bool forced = false}) async {
      final message = channel.codec.encodeMethodCall(MethodCall('onInterceptedKey', {
        'vk': vk, 'down': down, 'forced': forced,
      }));
      await tester.binding.defaultBinaryMessenger.handlePlatformMessage(
        channel.name, message, (_) {},
      );
    }
    await edge(0xaf, true);
    await edge(0xaf, true);
    await edge(0xaf, false, forced: true);
    await edge(0xaf, false);
    await edge(0xb3, true);
    ctrl.show(id: 'other-peer');
    await tester.pump();
    await edge(0xb3, false);
    expect(ctrl.wire, [
      (_peer, 0xaf, true), (_peer, 0xaf, true), (_peer, 0xaf, false),
      (_peer, 0xb3, true), (_peer, 0xb3, false),
    ]);
  });

  testWidgets('Option+Tab is sent as ordered Windows Alt and Tab edges', variant: mac, (tester) async {
    final ctrl = _KeyboardController();
    await _mount(tester, ctrl);
    await tester.sendKeyDownEvent(_option);
    expect(ctrl.wire, [(_peer, 0xa4, true)]);
    await tester.sendKeyEvent(_tab);
    await tester.sendKeyUpEvent(_option);
    expect(ctrl.wire, [(_peer, 0xa4, true), (_peer, 9, true), (_peer, 9, false), (_peer, 0xa4, false)]);
  });

  testWidgets('Alt clicks are absolute until the drag ends, then recapture', variant: mac, (tester) async {
    const channel = MethodChannel('cn.farlink.app/native');
    final messenger = tester.binding.defaultBinaryMessenger;
    messenger.setMockMethodCallHandler(channel, (call) async =>
        call.method == 'setPointerLock' ? true : null);
    addTearDown(() => messenger.setMockMethodCallHandler(channel, null));
    final ctrl = _KeyboardController()..show(auto: true);
    await _mount(tester, ctrl);
    final mouse = TestPointer(42, PointerDeviceKind.mouse);
    const point = Offset(425, 320);
    await tester.sendEventToBinding(mouse.hover(point));
    expect(ctrl.capture.last, isTrue);
    await tester.sendKeyDownEvent(_option);
    await tester.pump();
    expect(ctrl.capture.last, isFalse);
    await tester.sendEventToBinding(mouse.down(point));
    await tester.sendKeyUpEvent(_option);
    expect(ctrl.capture.last, isFalse);
    await tester.sendEventToBinding(mouse.up());
    await tester.pump();
    expect(ctrl.capture.last, isTrue);
    expect(ctrl.pointer.map((e) => e.$1), containsAllInOrder([1, 2]));
    expect(ctrl.wire, [(_peer, 0xa4, true), (_peer, 0xa4, false)]);
    await tester.sendKeyDownEvent(_control);
    await tester.sendKeyDownEvent(_option);
    await tester.pump();
    await tester.sendKeyUpEvent(_option);
    await tester.sendKeyUpEvent(_control);
    expect(ctrl.capture.last, isFalse);
    await tester.sendEventToBinding(mouse.down(point));
    await tester.sendEventToBinding(mouse.up());
    await tester.pump();
    expect(ctrl.capture.last, isTrue);
  });

  testWidgets('Alt up cannot send stale absolute menu coordinates into a game', variant: mac, (tester) async {
    const channel = MethodChannel('cn.farlink.app/native');
    final messenger = tester.binding.defaultBinaryMessenger;
    messenger.setMockMethodCallHandler(channel, (call) async =>
        call.method == 'setPointerLock' ? true : null);
    addTearDown(() => messenger.setMockMethodCallHandler(channel, null));
    final ctrl = _KeyboardController()..show(auto: true);
    await _mount(tester, ctrl);
    final mouse = TestPointer(72, PointerDeviceKind.mouse);
    await tester.sendEventToBinding(mouse.hover(const Offset(410, 344)));
    await tester.pump();
    expect(ctrl.capture.last, isTrue);
    await tester.sendKeyDownEvent(_option);
    ctrl.show(auto: true, menu: true);
    await tester.pump();
    await tester.sendEventToBinding(mouse.hover(const Offset(810, 500)));
    expect(ctrl.capture.last, isFalse);
    await tester.sendKeyUpEvent(_option);
    await tester.pump();
    expect(ctrl.capture.last, isTrue);
    ctrl.pointer.clear();
    await tester.sendEventToBinding(mouse.hover(const Offset(840, 520)));
    expect(ctrl.pointer, isEmpty);
    // A genuine menu that remains visible must regain absolute control.
    await tester.pump(const Duration(milliseconds: 200));
    expect(ctrl.capture.last, isFalse);
    await tester.sendEventToBinding(mouse.hover(const Offset(880, 520)));
    expect(ctrl.pointer.last.$1, 0);
  });

  testWidgets('rapid Alt release survives a delayed unlock in auto mode', variant: mac, (tester) async {
    const channel = MethodChannel('cn.farlink.app/native');
    final messenger = tester.binding.defaultBinaryMessenger;
    final unlock = Completer<bool>();
    final requests = <bool>[];
    messenger.setMockMethodCallHandler(channel, (call) async {
      if (call.method != 'setPointerLock') return null;
      final lock = call.arguments['enabled'] as bool;
      requests.add(lock);
      return lock || await unlock.future;
    });
    addTearDown(() => messenger.setMockMethodCallHandler(channel, null));
    final ctrl = _KeyboardController()..show(auto: true);
    await _mount(tester, ctrl);
    final mouse = TestPointer(53, PointerDeviceKind.mouse);
    const point = Offset(394, 314);
    await tester.sendEventToBinding(mouse.hover(point));
    await tester.pump();
    await tester.sendKeyDownEvent(_option);
    await tester.sendEventToBinding(mouse.down(point));
    expect(ctrl.capture.last, isFalse);
    await tester.sendEventToBinding(mouse.up());
    await tester.sendKeyUpEvent(_option);
    await tester.pump();
    expect(requests, [true, false, true]);
    unlock.complete(true);
    await tester.pump();
    expect(ctrl.capture.last, isTrue);
    ctrl.pointer.clear();
    await tester.sendEventToBinding(mouse.hover(const Offset(400, 320)));
    expect(ctrl.pointer, isEmpty);
  });

  testWidgets('old capture callbacks cannot take over a replacement session', variant: mac, (tester) async {
    const channel = MethodChannel('cn.farlink.app/native');
    final messenger = tester.binding.defaultBinaryMessenger;
    final firstLock = Completer<bool>();
    var pending = true;
    messenger.setMockMethodCallHandler(channel, (call) async {
      if (call.method != 'setPointerLock') return null;
      if (pending && call.arguments['enabled'] == true) {
        pending = false;
        return firstLock.future;
      }
      return true;
    });
    addTearDown(() => messenger.setMockMethodCallHandler(channel, null));
    final ctrl = _KeyboardController()..show(auto: true);
    await _mount(tester, ctrl);
    final mouse = TestPointer(73, PointerDeviceKind.mouse);
    await tester.sendEventToBinding(mouse.hover(const Offset(425, 320)));
    await tester.pump();
    expect(ctrl.captureBindings.last, 1);
    ctrl.show(auto: true, binding: 2);
    await tester.pumpAndSettle();
    expect(ctrl.captureBindings.last, 2);
    final requests = ctrl.capture.length;
    firstLock.complete(false);
    await tester.pump();
    expect(ctrl.capture.length, requests);
    expect(ctrl.capture.last, isTrue);
  });

  testWidgets('held keys repeat until release without repeating modifiers', variant: mac, (tester) async {
    final ctrl = _KeyboardController();
    await _mount(tester, ctrl);
    const key = LogicalKeyboardKey.arrowLeft;
    await tester.sendKeyDownEvent(LogicalKeyboardKey.shiftLeft);
    await tester.sendKeyRepeatEvent(LogicalKeyboardKey.shiftLeft);
    await tester.sendKeyDownEvent(key);
    await tester.sendKeyRepeatEvent(key);
    await tester.sendKeyRepeatEvent(key);
    await tester.sendKeyUpEvent(key);
    await tester.sendKeyUpEvent(LogicalKeyboardKey.shiftLeft);
    ctrl.repeatKey(0x25);
    expect(ctrl.wire.where((e) => e.$2 == 0x25).map((e) => e.$3), [true, true, true, false]);
    expect(ctrl.wire, hasLength(6));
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

  for (final swap in [false, true]) {
    testWidgets('Command releases missing chord ups before its own up (swap=$swap)',
        variant: mac, (tester) async {
      final ctrl = _KeyboardController(swap: swap);
      await _mount(tester, ctrl);
      const c = LogicalKeyboardKey.keyC;
      const v = LogicalKeyboardKey.keyV;
      final modifier = swap ? 0xa2 : 0x5b;
      await tester.sendKeyDownEvent(_command);
      await tester.sendKeyDownEvent(c);
      await tester.sendKeyDownEvent(v);
      await tester.sendKeyUpEvent(_command);
      expect(ctrl.wire, [
        (_peer, modifier, true), (_peer, 0x43, true), (_peer, 0x56, true),
        (_peer, 0x43, false), (_peer, 0x56, false), (_peer, modifier, false),
      ]);
      ctrl.wire.clear();
      await tester.sendKeyRepeatEvent(v);
      await tester.sendKeyUpEvent(v);
      await tester.sendKeyUpEvent(c);
      await tester.sendKeyEvent(v);
      expect(ctrl.wire, [(_peer, 0x56, true), (_peer, 0x56, false)]);
    });
  }

  testWidgets('only the last Command releases chord keys and a previously held key survives',
      variant: mac, (tester) async {
    final ctrl = _KeyboardController();
    await _mount(tester, ctrl);
    const w = LogicalKeyboardKey.keyW;
    const right = LogicalKeyboardKey.metaRight;
    const arrow = LogicalKeyboardKey.arrowLeft;
    await tester.sendKeyDownEvent(w);
    await tester.sendKeyDownEvent(right);
    await tester.sendKeyDownEvent(arrow);
    await tester.sendKeyDownEvent(_command);
    ctrl.wire.clear();
    await tester.sendKeyUpEvent(_command);
    expect(ctrl.wire, [(_peer, 0x5b, false)]);
    await tester.sendKeyUpEvent(right);
    await tester.sendKeyUpEvent(arrow);
    await tester.sendKeyRepeatEvent(w);
    await tester.sendKeyUpEvent(w);
    expect(ctrl.wire, [
      (_peer, 0x5b, false), (_peer, 0x25, false), (_peer, 0x5c, false),
      (_peer, 0x57, true), (_peer, 0x57, false),
    ]);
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
