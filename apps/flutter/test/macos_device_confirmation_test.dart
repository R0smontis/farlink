import 'dart:async';

import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/main.dart';
import 'package:farlink_app/ui/dialogs/device_confirmation.dart';
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';

import '../tool/preview/controller.dart';

class _Controller extends PreviewController {
  final actions = <(String, bool)>[];

  @override
  Future<bool> sendDevicePowerAction(
    DeviceEntry device, {
    required bool reboot,
    String password = '',
    bool rememberPassword = false,
  }) async {
    actions.add((device.id, reboot));
    return true;
  }
}

void main() {
  final mac = TargetPlatformVariant.only(TargetPlatform.macOS);
  const native = MethodChannel('cn.farlink.app/native');
  testWidgets(
    'Home power waits for explicit confirmation on the same Mac view and device',
    (tester) async {
      final messenger = tester.binding.defaultBinaryMessenger;
      final requests = <Map>[];
      final replies = <Completer<Map?>>[];
      messenger.setMockMethodCallHandler(native, (call) async {
        if (call.method != 'showDeviceConfirmation') return null;
        requests.add(call.arguments as Map);
        final reply = Completer<Map?>();
        replies.add(reply);
        return reply.future;
      });
      addTearDown(() => messenger.setMockMethodCallHandler(native, null));
      tester.view.physicalSize = const Size(1840, 1360);
      tester.view.devicePixelRatio = 2;
      addTearDown(tester.view.reset);
      final ctrl = _Controller();
      await tester.pumpWidget(
        ProviderScope(
          overrides: [farlinkControllerProvider.overrideWith((_) => ctrl)],
          child: const FarlinkApp(),
        ),
      );
      await tester.pumpAndSettle();
      Future<void> tap(String label) async {
        await tester.tap(find.text(label));
        await tester.pump();
      }

      await tap('关机');
      await tap('重启');
      expect(requests.single['title'], '被控端关机');
      expect(requests.single['message'], '请确保已保存所有工作，确定关机吗？');
      expect(requests.single['viewId'], tester.view.viewId);
      expect(requests.single['allowSuppression'], false);
      expect(find.text('取消'), findsNothing);
      expect(ctrl.actions, isEmpty);
      replies.single.complete(null);
      await tester.pumpAndSettle();
      expect(ctrl.actions, isEmpty);

      await tap('重启');
      expect(requests.last['title'], '被控端重启');
      replies.last.complete({'confirmed': true});
      await tester.pumpAndSettle();
      expect(ctrl.actions, [('120010001', true)]);

      await tap('关机');
      ctrl.selectDevice('120010002');
      await tester.pump();
      replies.last.complete({'confirmed': true});
      await tester.pumpAndSettle();
      expect(ctrl.actions, hasLength(1));
      await tap('关机');
      replies.last.completeError(PlatformException(code: 'window_closed'));
      await tester.pumpAndSettle();
      expect(ctrl.actions, hasLength(1));
      expect(find.text('取消'), findsNothing);
      await tester.pumpWidget(const SizedBox());
    },
    variant: mac,
  );

  testWidgets(
    'A closed view cannot authorize a pending action or disable future prompts',
    (tester) async {
      final messenger = tester.binding.defaultBinaryMessenger;
      final answer = Completer<Map>();
      messenger.setMockMethodCallHandler(native, (call) async {
        expect((call.arguments as Map)['allowSuppression'], true);
        return answer.future;
      });
      addTearDown(() => messenger.setMockMethodCallHandler(native, null));
      await tester.pumpWidget(const SizedBox());
      final result = showDeviceConfirmation(
        context: tester.element(find.byType(SizedBox)),
        title: '断开远程连接',
        message: '断开？',
        onSuppress: (_) => fail('Stale sheet changed preferences'),
        fallback: (_) => throw StateError('Unexpected fallback'),
      );
      await tester.pumpWidget(const Placeholder());
      answer.complete({'confirmed': true, 'suppress': true});
      await tester.pump();
      expect(await result, false);
    },
    variant: mac,
  );
}
