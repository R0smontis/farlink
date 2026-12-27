import 'dart:async';
import 'dart:ui' show ViewFocusDirection, ViewFocusEvent, ViewFocusState;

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
      Iterable<(String, String)> symbols(Map request) =>
          (request['items'] as List).map(
            (e) => (e['id'] as String, e['symbol'] as String),
          );
      const deviceActions = [
        ('rename', 'pencil'),
        ('preferences', 'gearshape'),
        ('delete', 'trash'),
      ];
      expect(symbols(anchor), deviceActions);
      selections.single.complete(null);
      await tester.pumpAndSettle();
      expect(find.text('删除设备'), findsNothing);
      // Wake stays in the device toolbar, even on a saved offline device.
      ctrl.selectDevice('120010003');
      await tester.pumpAndSettle();
      await tester.tap(more);
      await tester.pump();
      expect(symbols(requests.last), deviceActions);
      expect(find.text('远程开机'), findsOneWidget);
      selections.last.complete(null);
      await tester.pumpAndSettle();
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

  for (final dark in [false, true]) {
    testWidgets(
      'Mac title and toolbar follow only the main view focus, dark=$dark',
      (tester) async {
        const native = MethodChannel('cn.farlink.app/native');
        final messenger = tester.binding.defaultBinaryMessenger;
        final reply = Completer<bool>();
        final selection = Completer<String?>();
        messenger.setMockMethodCallHandler(native, (call) async {
          if (call.method == 'isMainWindowKey') return reply.future;
          if (call.method == 'showDeviceActionMenu') return selection.future;
          return null;
        });
        addTearDown(() => messenger.setMockMethodCallHandler(native, null));
        tester.view.physicalSize = const Size(1840, 1360);
        tester.view.devicePixelRatio = 2;
        addTearDown(tester.view.reset);
        if (!dark) reply.complete(false);
        final ctrl = PreviewController();
        if (dark) ctrl.setThemeMode(FarlinkThemeMode.dark);
        await tester.pumpWidget(
          ProviderScope(
            overrides: [farlinkControllerProvider.overrideWith((_) => ctrl)],
            child: const FarlinkApp(),
          ),
        );
        await tester.pumpAndSettle();
        Finder icon(HomeGlyph glyph) =>
            find.byWidgetPredicate((w) => w is HomeIcon && w.glyph == glyph);
        final ink = dark ? const Color(0xffffffff) : const Color(0xff000000);
        void expectInk(double strength) {
          for (final glyph in [
            HomeGlyph.titleMore,
            HomeGlyph.server,
            HomeGlyph.account,
          ]) {
            final tint = tester.widget<HomeIcon>(icon(glyph)).color!;
            final opacity = strength * (glyph == HomeGlyph.server ? .6 : 1);
            expect(tint, ink.withValues(alpha: opacity), reason: glyph.name);
          }
        }

        Future<void> focus(bool key, {bool other = false}) async {
          tester.binding.handleViewFocusChanged(
            ViewFocusEvent(
              viewId: tester.view.viewId + (other ? 1 : 0),
              state: key ? ViewFocusState.focused : ViewFocusState.unfocused,
              direction: ViewFocusDirection.undefined,
            ),
          );
          await tester.pumpAndSettle();
        }

        if (!dark) expectInk(.5);
        await focus(true);
        if (dark) {
          // A late startup query must not undo the newer focus event.
          reply.complete(false);
          await tester.pumpAndSettle();
        }
        expectInk(1);
        await focus(false, other: true);
        expectInk(1);
        await focus(false);
        expectInk(.5);
        await focus(true, other: true);
        expectInk(.5);
        await focus(true);
        expectInk(1);
        await tester.tap(icon(HomeGlyph.titleMore));
        await tester.pump();
        await focus(false);
        expectInk(1);
        selection.complete(null);
        await tester.pumpAndSettle();
        expectInk(.5);
        await tester.pumpWidget(const SizedBox());
      },
      variant: TargetPlatformVariant.only(TargetPlatform.macOS),
    );
  }
}
