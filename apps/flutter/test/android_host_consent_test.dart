import 'dart:async';

import 'package:farlink_app/ui/dialogs/android_host_consent.dart';
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:prism_ui/prism_ui.dart' as prism;
import 'package:shadcn_ui/shadcn_ui.dart' show ShadApp;

const _channel = MethodChannel('cn.farlink.app/host-consent');

Future<void> _mount(
  WidgetTester tester, {
  Size size = const Size(384, 853),
  bool dark = false,
}) async {
  tester.view.devicePixelRatio = 1;
  tester.view.physicalSize = size;
  addTearDown(tester.view.reset);
  if (dark) {
    tester.platformDispatcher.platformBrightnessTestValue = Brightness.dark;
    addTearDown(tester.platformDispatcher.clearPlatformBrightnessTestValue);
  }
  await tester.pumpWidget(
    ShadApp(
      builder: (_, child) => AndroidConsentTheme(child: child!),
      home: const AndroidHostConsent(child: SizedBox.expand()),
    ),
  );
  await tester.pumpAndSettle();
}

Future<Object?> _call(
  WidgetTester tester,
  String method, [
  Map<String, Object>? args,
]) {
  final reply = Completer<Object?>();
  unawaited(
    tester.binding.defaultBinaryMessenger.handlePlatformMessage(
      _channel.name,
      _channel.codec.encodeMethodCall(
        MethodCall(method, {
          'token': 7,
          'peer': 'MacBook Pro',
          'canControl': true,
          ...?args,
        }),
      ),
      (bytes) => reply.complete(
        bytes == null ? null : _channel.codec.decodeEnvelope(bytes),
      ),
    ),
  );
  return reply.future;
}

void main() {
  testWidgets(
    'uses the upstream Prism route, defaults to viewing and waits for the exit animation',
    (tester) async {
      await _mount(tester);
      var answered = false;
      final answer = _call(tester, 'show')..then((_) => answered = true);
      await tester.pumpAndSettle();
      final dialog = find.byType(prism.AlertDialog);
      expect(dialog, findsOneWidget);
      expect(tester.getSize(dialog).width, lessThanOrEqualTo(384));
      final route = ModalRoute.of(tester.element(dialog))!;
      expect(route, isA<prism.AlertMotionRouteMixin>());
      expect(route.barrierDismissible, isFalse);
      expect(find.byType(prism.TextButton), findsNWidgets(2));
      expect(find.text('仅观看'), findsOneWidget);
      await tester.tapAt(const Offset(1, 2));
      await tester.pumpAndSettle();
      expect(dialog, findsOneWidget);
      await tester.tap(find.text('仅观看'));
      await tester.pump(const Duration(milliseconds: 40));
      expect(answered, isFalse);
      await tester.pumpAndSettle();
      expect(await answer, 'view');
    },
  );

  testWidgets(
    'playback capture is opt-in per connection and independent of control',
    (tester) async {
      await _mount(tester);
      for (final watch in [true, false]) {
        final reply = _call(tester, 'show', {
          'watch': watch,
          'canAudio': true,
          'enhanced': true,
        });
        await tester.pumpAndSettle();
        final audio = find.byKey(const ValueKey('host-audio-consent'));
        expect(tester.widget<prism.Checkbox>(audio).value, isFalse);
        await tester.tap(audio);
        await tester.pumpAndSettle();
        expect(find.textContaining('需额外授权'), findsOneWidget);
        if (!watch) {
          await tester.tap(find.byType(prism.Checkbox).last);
          await tester.pumpAndSettle();
        }
        await tester.tap(find.text(watch ? '仅观看' : '允许控制'));
        await tester.pumpAndSettle();
        expect(await reply, watch ? 'view_audio' : 'control_audio');
      }
    },
  );

  testWidgets('only an explicit checkbox selection can return control', (
    tester,
  ) async {
    await _mount(tester, dark: true);
    final answer = _call(tester, 'show', {'enhanced': true});
    await tester.pumpAndSettle();
    expect(
      prism.Theme.of(tester.element(find.byType(prism.AlertDialog))).brightness,
      Brightness.dark,
    );
    expect(find.text('允许控制'), findsNothing);
    await tester.tap(find.byType(prism.Checkbox));
    await tester.pumpAndSettle();
    await tester.tap(find.text('允许控制'));
    await tester.pumpAndSettle();
    expect(await answer, 'control');
  });

  testWidgets(
    'watch, missing permission and resume keep the offered choices distinct',
    (tester) async {
      await _mount(tester, size: const Size(853, 320));
      final viewer = _call(tester, 'show', {'watch': true});
      await tester.pumpAndSettle();
      expect(find.byType(prism.Checkbox), findsNothing);
      expect(find.text('去设置'), findsNothing);
      await tester.tap(find.text('拒绝'));
      await tester.pumpAndSettle();
      expect(await viewer, 'cancel');

      final unavailable = _call(tester, 'show', {
        'canControl': false,
        'inputLabel': 'Farlink 测试版远程输入',
      });
      await tester.pumpAndSettle();
      expect(find.byType(prism.Checkbox), findsNothing);
      await tester.tap(find.text('去设置'));
      await tester.pumpAndSettle();
      expect(await unavailable, 'settings');

      final resume = _call(tester, 'show', {'resume': true});
      await tester.pumpAndSettle();
      expect(find.text('重新允许控制'), findsOneWidget);
      await tester.tap(find.text('保持仅观看'));
      await tester.pumpAndSettle();
      expect(await resume, 'cancel');
    },
  );

  testWidgets(
    'replacing the navigator on app lock cancels the native request',
    (tester) async {
      await _mount(tester);
      Object? result = 'pending';
      unawaited(_call(tester, 'show').then((value) => result = value));
      await tester.pumpAndSettle();
      await tester.tap(find.byType(prism.Checkbox));
      await tester.pumpAndSettle();
      expect(find.text('允许控制'), findsOneWidget);
      await tester.pumpWidget(const SizedBox.shrink());
      await tester.pumpAndSettle();
      expect(result, isNull);

      await _mount(tester);
      final next = _call(tester, 'show', {'token': 8});
      await tester.pumpAndSettle();
      expect(find.text('仅观看'), findsOneWidget);
      await tester.tap(find.text('拒绝'));
      await tester.pumpAndSettle();
      expect(await next, 'cancel');
    },
  );

  testWidgets(
    'a timeout dismisses only the matching invitation, even before the first frame',
    (tester) async {
      await _mount(tester);
      final response = _call(tester, 'show');
      await tester.pumpAndSettle();
      await _call(tester, 'dismiss', {'token': 6});
      await tester.pumpAndSettle();
      expect(find.byType(prism.AlertDialog), findsOneWidget);
      await _call(tester, 'dismiss');
      await tester.pumpAndSettle();
      expect(await response, isNull);
      final next = _call(tester, 'show');
      await _call(tester, 'dismiss');
      await tester.pumpAndSettle();
      expect(await next, isNull);
      expect(find.byType(prism.AlertDialog), findsNothing);
      expect(find.byType(AndroidHostConsent), findsOneWidget);
    },
  );
}
