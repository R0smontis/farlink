import 'dart:async';

import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/main.dart';
import 'package:farlink_app/ui/widgets/home_icon.dart';
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';

import '../tool/preview/controller.dart';

void main() {
  testWidgets(
    'AppKit menu anchor, cancel, stale selection and delete confirmation',
    (tester) async {
      const native = MethodChannel('cn.farlink.app/native');
      final messenger = tester.binding.defaultBinaryMessenger;
      final selections = <Completer<String?>>[];
      final requests = <Map>[];
      messenger.setMockMethodCallHandler(native, (call) async {
        // This test exercises an older runner with only the menu bridge.
        if (call.method == 'showDeviceConfirmation') {
          throw MissingPluginException();
        }
        if (call.method != 'showDeviceActionMenu') return null;
        requests.add(call.arguments as Map);
        final selection = Completer<String?>();
        selections.add(selection);
        return selection.future;
      });
      addTearDown(() => messenger.setMockMethodCallHandler(native, null));
      tester.view.physicalSize = const Size(1840, 1360);
      tester.view.devicePixelRatio = 2;
      addTearDown(tester.view.reset);
      final ctrl = PreviewController();
      await tester.pumpWidget(
        ProviderScope(
          overrides: [farlinkControllerProvider.overrideWith((_) => ctrl)],
          child: const FarlinkApp(),
        ),
      );
      await tester.pumpAndSettle();
      final more = find.byWidgetPredicate(
        (w) => w is HomeIcon && w.glyph == HomeGlyph.titleMore,
      );
      final center = tester.getCenter(more);
      await tester.tap(more);
      await tester.pump();
      final anchor = requests.single;
      expect(anchor['x'], closeTo(center.dx, 1));
      expect(anchor['y'], closeTo(center.dy + 15, 1));
      expect((anchor['items'] as List).map((e) => e['id']), [
        'favorite',
        'rename',
        'preferences',
        'delete',
      ]);
      selections.single.complete(null);
      await tester.pumpAndSettle();
      expect(find.text('删除设备'), findsNothing);
      await tester.tap(more);
      await tester.pump();
      ctrl.selectDevice('120010002');
      await tester.pump();
      selections.last.complete('rename');
      await tester.pumpAndSettle();
      expect(find.text('修改设备备注'), findsNothing);
      await tester.tap(more);
      await tester.pump();
      selections.last.complete('rename');
      await tester.pumpAndSettle();
      expect(find.text('修改设备备注'), findsOneWidget);
      await tester.tap(find.text('取消'));
      await tester.pumpAndSettle();
      await tester.tap(more);
      await tester.pump();
      selections.last.complete('delete');
      await tester.pumpAndSettle();
      expect(find.text('取消'), findsOneWidget);
      await tester.tap(find.text('取消'));
      await tester.pumpAndSettle();
      expect(find.text('Mac mini'), findsWidgets);
      await tester.pumpWidget(const SizedBox());
    },
    variant: TargetPlatformVariant.only(TargetPlatform.macOS),
  );
}
