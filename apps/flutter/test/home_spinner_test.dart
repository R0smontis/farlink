import 'dart:async';

import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/dialogs/quick_launch_picker_dialog.dart';
import 'package:farlink_app/ui/widgets/home_spinner.dart';
import 'package:flutter/foundation.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

final _spinner = find.byType(HomeSpinner);

Matrix4 _rotation(WidgetTester tester) => tester
    .widget<Transform>(
      find.descendant(of: _spinner, matching: find.byType(Transform)),
    )
    .transform;

void main() {
  testWidgets('spinner respects motion settings and hidden routes', (
    tester,
  ) async {
    const label = '正在查找设备';
    Future<void> show({bool reduceMotion = false, bool visible = true}) =>
        tester.pumpWidget(
          MediaQuery(
            data: MediaQueryData(
              size: const Size(900, 600),
              disableAnimations: reduceMotion,
            ),
            child: Directionality(
              textDirection: TextDirection.ltr,
              child: TickerMode(
                enabled: visible,
                child: const Center(child: HomeSpinner(semanticLabel: label)),
              ),
            ),
          ),
        );

    await show(reduceMotion: true);
    expect(tester.getSize(_spinner), const Size.square(16));
    expect(tester.getSemantics(_spinner).label, label);
    expect(tester.getSemantics(_spinner).flagsCollection.isLiveRegion, isTrue);
    final start = _rotation(tester);
    await tester.pump(const Duration(milliseconds: 150));
    expect(_rotation(tester), start);

    await show();
    await tester.pump(const Duration(milliseconds: 150));
    expect(_rotation(tester), isNot(start));
    await tester.pump(const Duration(seconds: 2));
    final later = _rotation(tester);
    await tester.pump(const Duration(milliseconds: 150));
    expect(_rotation(tester), isNot(later));
    await show(visible: false);
    final hidden = _rotation(tester);
    await tester.pump(const Duration(milliseconds: 150));
    expect(_rotation(tester), hidden);
    await show();
    await tester.pump(const Duration(milliseconds: 150));
    expect(_rotation(tester), isNot(hidden));

    await show(reduceMotion: true);
    final stopped = _rotation(tester);
    await tester.pump(const Duration(seconds: 1));
    expect(_rotation(tester), stopped);
    expect(tester.binding.hasScheduledFrame, isFalse);
    await show();
    await tester.pumpWidget(const SizedBox.shrink());
    expect(tester.binding.transientCallbackCount, 0);
  });

  testWidgets(
    'quick launch rotates only while waiting for the app list',
    (tester) async {
      final embedded = defaultTargetPlatform == TargetPlatform.android;
      tester.view.devicePixelRatio = 1;
      tester.view.physicalSize = Size(embedded ? 390 : 960, 760);
      addTearDown(tester.view.reset);
      const cancellation = Duration(milliseconds: 100);
      late StreamController<List<RemoteInstalledApp>> scan;
      var failOnStart = false;
      final picker = QuickLaunchPickerDialog(
        device: const DeviceEntry(id: 'test', displayName: 'Test'),
        embedded: embedded,
        loadApps: () {
          if (failOnStart) throw StateError('scan unavailable');
          scan = StreamController<List<RemoteInstalledApp>>(
            onCancel: () => Future<void>.delayed(cancellation),
          );
          return scan.stream;
        },
      );
      await tester.pumpWidget(
        ShadApp(
          theme: buildFarlinkTheme(Brightness.light),
          home: embedded ? picker : const Text('Home'),
        ),
      );
      if (!embedded) {
        showShadDialog<void>(
          context: tester.element(find.text('Home')),
          builder: (_) => picker,
        );
      }
      await tester.pump();
      await tester.pump(const Duration(milliseconds: 400));
      expect(tester.getSize(_spinner), const Size.square(26));
      const message = '正在扫描被控端已安装应用与图标…';
      expect(
        tester.getSemantics(find.text(message)).flagsCollection.isLiveRegion,
        isTrue,
      );
      expect(find.bySemanticsLabel('加载中'), findsNothing);
      final initial = _rotation(tester);
      await tester.pump(const Duration(milliseconds: 120));
      expect(_rotation(tester), isNot(initial));

      await tester.tap(find.text('手动添加'));
      await tester.pumpAndSettle();
      expect(_spinner, findsNothing);
      await tester.tap(find.text('返回应用列表'));
      await tester.pump();
      expect(_spinner, findsOneWidget);
      scan.add(const [RemoteInstalledApp(name: 'Mail', path: '/Apps/Mail')]);
      await tester.pumpAndSettle();
      expect(_spinner, findsNothing);
      expect(find.text('Mail'), findsOneWidget);

      final old = scan;
      await tester.tap(find.text('刷新'));
      await tester.pump();
      expect(old.hasListener, isFalse);
      expect(scan, same(old));
      expect(_spinner, findsOneWidget);
      await tester.pump(cancellation);
      expect(scan, isNot(same(old)));
      expect(_spinner, findsOneWidget);
      final closed = scan.close();
      await tester.pumpAndSettle();
      await closed;
      expect(_spinner, findsNothing);
      expect(find.textContaining('未获取到被控端的应用列表'), findsOneWidget);

      await tester.tap(find.text('刷新'));
      await tester.pump();
      expect(_spinner, findsOneWidget);
      scan.addError(StateError('scan failed'));
      await tester.pumpAndSettle();
      expect(_spinner, findsNothing);
      expect(find.textContaining('未获取到被控端的应用列表'), findsOneWidget);

      failOnStart = true;
      await tester.tap(find.text('刷新'));
      await tester.pumpAndSettle();
      expect(_spinner, findsNothing);
      expect(find.text('刷新'), findsOneWidget);
    },
    variant: const TargetPlatformVariant({
      TargetPlatform.macOS,
      TargetPlatform.windows,
      TargetPlatform.android,
    }),
  );
}
