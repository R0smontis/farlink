import 'dart:convert';

import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/session/mobile_control_overlay.dart';
import 'package:farlink_app/ui/session/mobile_uu_keyboard.dart';
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

class _KeyboardController extends FarlinkController {
  _KeyboardController({bool readOnly = false}) : super(autoStartCore: false) {
    state = FarlinkAppState(
      snapshot: const CoreSnapshot(
        coreLoaded: true,
        local: LocalDeviceState(platform: 'android'),
      ),
      activeSessionId: 'pc',
      sessionOverrides: {
        'pc': RemoteSessionState(
          remoteId: 'pc',
          displayName: 'PC',
          platform: 'windows',
          status: 'connected',
          watchOnly: readOnly,
        ),
      },
    );
  }

  final events = <Object>[];

  @override
  void sendKey({required int keyCode, required bool isDown}) {
    events.add((keyCode, isDown));
  }

  @override
  void sendText(String text) => events.add(text);
}

Future<void> _tap(WidgetTester tester, String label) async {
  final target = find.text(label);
  await tester.ensureVisible(target);
  await tester.tap(target);
  await tester.pumpAndSettle();
}

Future<List<Object>> _open(WidgetTester tester, {bool readOnly = false}) async {
  final controller = _KeyboardController(readOnly: readOnly);
  final duration = ValueNotifier(Duration.zero);
  addTearDown(duration.dispose);
  await tester.pumpWidget(
    ProviderScope(
      overrides: [farlinkControllerProvider.overrideWith((_) => controller)],
      child: ShadApp(
        theme: buildFarlinkTheme(Brightness.dark),
        home: Focus(
          autofocus: true,
          child: Stack(
            children: [
              MobileRemoteControlOverlay(
                duration: duration,
                zoomScale: 1,
                touchTrackpadMode: false,
                onToggleTouchTrackpadMode: (_) {},
                onResetZoom: () {},
                onOpenTextInput: () => fail('Opened the local input dialog'),
                onDisconnect: () {},
              ),
            ],
          ),
        ),
      ),
    ),
  );
  await tester.pumpAndSettle();
  await _tap(tester, '键盘');
  return controller.events;
}

String _anchor(WidgetTester tester) =>
    tester.testTextInput.editingState!['text'] as String;

void _compose(WidgetTester tester, String prefix, String pending) {
  final text = prefix + pending;
  tester.testTextInput.updateEditingValue(
    TextEditingValue(
      text: text,
      selection: TextSelection.collapsed(offset: text.length),
      composing: TextRange(start: prefix.length, end: text.length),
    ),
  );
}

void main() {
  testWidgets('both Android entry points open the IME without a local editor', (
    tester,
  ) async {
    final events = await _open(tester);
    expect(tester.testTextInput.isVisible, isTrue);
    expect(find.byType(EditableText), findsNothing);
    expect(find.text('发送'), findsNothing);
    expect(find.text('输入法'), findsOneWidget);
    expect(find.text('快捷键'), findsOneWidget);
    expect(find.text('电脑键盘'), findsOneWidget);
    await tester.tap(find.byIcon(LucideIcons.x));
    await tester.pumpAndSettle();
    expect(tester.testTextInput.hasAnyClients, isFalse);
    for (final label in ['操作', '更多工具', '发送文字到远端']) {
      await _tap(tester, label);
    }
    expect(tester.testTextInput.isVisible, isTrue);
    expect(find.byType(EditableText), findsNothing);
    tester.testTextInput.enterText('中文');
    await tester.pump();
    expect(events, ['中文']);
  });

  testWidgets('only committed candidates and changed suffixes reach the host', (
    tester,
  ) async {
    final events = await _open(tester);
    final anchor = _anchor(tester);
    _compose(tester, anchor, 'n');
    _compose(tester, anchor, 'nihao');
    _compose(tester, anchor, 'ni');
    tester.testTextInput.enterText(anchor);
    await tester.pump();
    expect(events, isEmpty);
    _compose(tester, anchor, 'nihao');
    _compose(tester, '$anchor你', 'hao');
    await tester.pump();
    expect(events, ['你']);
    for (final value in [
      '你好',
      '你好',
      '你好好',
      '你好好👨‍👩‍👦',
      '你好好🙂',
      '你好好🙂  ',
    ]) {
      tester.testTextInput.enterText(anchor + value);
    }
    await tester.pump();
    expect(events, [
      '你',
      '好',
      '好',
      '👨‍👩‍👦',
      (8, true),
      (8, false),
      '🙂',
      '  ',
    ]);
  });

  testWidgets(
    'empty backspace, corrections, spaces and newlines keep their order',
    (tester) async {
      final events = await _open(tester);
      final ime = tester.testTextInput;
      final anchor = _anchor(tester);
      ime.enterText('');
      await tester.pump();
      expect(_anchor(tester), anchor);
      for (final value in ['teh', 'the', 'th', 'th \r\n中\n']) {
        ime.enterText(anchor + value);
      }
      await tester.pump();
      await ime.receiveAction(TextInputAction.newline);
      await tester.sendKeyEvent(LogicalKeyboardKey.backspace);
      await tester.sendKeyEvent(LogicalKeyboardKey.space);
      await tester.sendKeyEvent(LogicalKeyboardKey.enter);
      await tester.pump();
      expect(events, [
        (8, true),
        (8, false),
        'teh',
        (8, true),
        (8, false),
        (8, true),
        (8, false),
        'he',
        (8, true),
        (8, false),
        ' ',
        (13, true),
        (13, false),
        '中',
        (13, true),
        (13, false),
        (13, true),
        (13, false),
        (8, true),
        (8, false),
        (32, true),
        (32, false),
        (13, true),
        (13, false),
      ]);
      expect(ime.isVisible, isTrue);
    },
  );

  testWidgets('large commits fit native UTF-8 limit and keep surrogate pairs', (
    tester,
  ) async {
    final events = await _open(tester);
    final text = 'a${'🙂' * 5000}';
    final value = _anchor(tester) + text;
    tester.testTextInput.enterText(value);
    tester.testTextInput.enterText(value);
    await tester.pump();
    expect(events.join(), text);
    await tester.pump(const Duration(milliseconds: 500));
    expect(events.join(), text);
    for (final chunk in events.cast<String>()) {
      final bytes = utf8.encode(chunk);
      expect(bytes.length, lessThanOrEqualTo(16 * 1024));
      expect(utf8.decode(bytes), chunk);
    }
  });

  testWidgets('tabs discard pending input and release held modifiers', (
    tester,
  ) async {
    final events = await _open(tester);
    _compose(tester, _anchor(tester), 'pin');
    await _tap(tester, '快捷键');
    expect(tester.testTextInput.hasAnyClients, isFalse);
    await _tap(tester, 'Ctrl+C');
    await _tap(tester, '电脑键盘');
    await _tap(tester, 'Ctrl');
    await _tap(tester, '输入法');
    expect(tester.testTextInput.isVisible, isTrue);
    tester.testTextInput.enterText('${_anchor(tester)}字');
    await tester.pump();
    expect(events, [
      (17, true),
      (67, true),
      (67, false),
      (17, false),
      (17, true),
      (17, false),
      '字',
    ]);
  });

  testWidgets('system hide dismisses only the IME tab and permits reopening', (
    tester,
  ) async {
    addTearDown(tester.view.reset);
    tester.view.devicePixelRatio = 1;
    tester.view.physicalSize = const Size(800, 360);
    final events = await _open(tester);
    tester.view.viewInsets = const FakeViewPadding(bottom: 230);
    await tester.pumpAndSettle();
    final panel = find.byKey(const ValueKey('mobile-uu-keyboard'));
    expect(tester.getSize(panel).height, 41);
    expect(tester.getBottomLeft(panel).dy, 130);
    _compose(tester, _anchor(tester), 'ni');
    tester.view.resetViewInsets();
    await tester.pumpAndSettle();
    expect(panel, findsNothing);
    expect(tester.testTextInput.hasAnyClients, isFalse);
    await _tap(tester, '键盘');
    tester.view.viewInsets = const FakeViewPadding(bottom: 290);
    await tester.pumpAndSettle();
    await _tap(tester, '电脑键盘');
    tester.view.resetViewInsets();
    await tester.pumpAndSettle();
    expect(find.text('组合键模式'), findsOneWidget);
    expect(events, isEmpty);
  });

  testWidgets(
    'blur and connection closure discard composition and stale updates',
    (tester) async {
      final events = await _open(tester);
      _compose(tester, _anchor(tester), 'ni');
      FocusManager.instance.primaryFocus!.unfocus();
      await tester.pumpAndSettle();
      expect(tester.testTextInput.hasAnyClients, isFalse);
      await _tap(tester, '键盘');
      _compose(tester, _anchor(tester), 'hao');
      tester.testTextInput.closeConnection();
      await tester.pumpAndSettle();
      expect(find.text('键盘'), findsOneWidget);
      tester.testTextInput.enterText('迟到的提交');
      await tester.pump();
      expect(events, isEmpty);
    },
  );

  testWidgets('read-only sessions cannot open the Android keyboard', (
    tester,
  ) async {
    await _open(tester, readOnly: true);
    expect(tester.testTextInput.hasAnyClients, isFalse);
    expect(find.text('输入法'), findsNothing);
    for (final label in ['操作', '更多工具', '发送文字到远端']) {
      await _tap(tester, label);
    }
    expect(tester.testTextInput.hasAnyClients, isFalse);
  });

  testWidgets('backgrounding drops the pending candidate and closes the IME', (
    tester,
  ) async {
    final events = await _open(tester);
    _compose(tester, _anchor(tester), 'ni');
    await tester.sendKeyEvent(LogicalKeyboardKey.backspace);
    await tester.testTextInput.receiveAction(TextInputAction.newline);
    tester.binding.handleAppLifecycleStateChanged(AppLifecycleState.inactive);
    await tester.pumpAndSettle();
    tester.binding.handleAppLifecycleStateChanged(AppLifecycleState.resumed);
    await tester.pumpAndSettle();
    expect(tester.testTextInput.hasAnyClients, isFalse);
    expect(find.text('键盘'), findsOneWidget);
    expect(events, isEmpty);
  });

  testWidgets('non-Android keeps the explicit text submission workflow', (
    tester,
  ) async {
    final sent = <String>[];
    await tester.pumpWidget(
      ShadApp(
        theme: buildFarlinkTheme(Brightness.dark),
        home: Stack(
          children: [
            MobileUuKeyboardPanel(
              isMacHost: true,
              accent: const Color(0xFF38BDF8),
              onSendKey: (_, _) {},
              onSendText: sent.add,
              onClose: () {},
            ),
          ],
        ),
      ),
    );
    await tester.pumpAndSettle();
    expect(find.text('组合键模式'), findsOneWidget);
    await _tap(tester, '输入法');
    await tester.enterText(find.byType(EditableText), '文字');
    expect(sent, isEmpty);
    await _tap(tester, '发送');
    expect(sent, ['文字']);
  });
}
