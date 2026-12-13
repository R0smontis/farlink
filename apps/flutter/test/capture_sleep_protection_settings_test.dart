import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/core/local_preferences.dart';
import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/split_home/settings_page.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

class SleepStatusController extends FarlinkController {
  SleepStatusController() : super(autoStartCore: false);

  void displayStatus(
    CaptureSleepProtection protection, {
    String platform = 'windows',
    bool coreLoaded = true,
    bool clearCapturePreference = false,
    bool? capturePreventSleep,
  }) {
    final previous = state.snapshot.local.preferences.capturePreventSleep;
    final savedPreference = clearCapturePreference
        ? null
        : (capturePreventSleep ?? previous ?? false);
    state = FarlinkAppState(
      snapshot: CoreSnapshot(
        coreLoaded: coreLoaded,
        local: LocalDeviceState(
          platform: platform,
          captureSleepProtection: protection,
          preferences: LocalPreferences(
            capturePreventSleep: savedPreference,
          ),
        ),
      ),
    );
  }

  final writes = <bool>[];
  bool reflectWrites = true;

  @override
  int? sendLocalPreference(Map<String, Object?> patch) {
    final value = patch['capture_prevent_sleep'];
    if (value is! bool) return -2;
    writes.add(value);
    if (reflectWrites) {
      displayStatus(
        state.snapshot.local.captureSleepProtection,
        capturePreventSleep: value,
      );
    }
    return 0;
  }
}

void main() {
  testWidgets(
    'capture sleep preference follows native readback without promising system keep-alive',
    (tester) async {
      tester.view.physicalSize = const Size(960, 760);
      tester.view.devicePixelRatio = 1;
      addTearDown(tester.view.reset);
      final ctrl = SleepStatusController()
        ..displayStatus(CaptureSleepProtection.notRequested);
      await tester.pumpWidget(
        ProviderScope(
          overrides: [farlinkControllerProvider.overrideWith((_) => ctrl)],
          child: ShadApp(
            theme: buildFarlinkTheme(Brightness.light),
            home: const SettingsPage(),
          ),
        ),
      );
      await tester.pumpAndSettle();

      final statusTitle = find.text('桌面采集的休眠保护');
      final readback = find.ancestor(
        of: statusTitle,
        matching: find.byWidgetPredicate(
          (widget) => widget is Row &&
              widget.children.any((child) => child is ShadSwitch),
        ),
      );
      final sleepSwitch = find.descendant(
        of: readback,
        matching: find.byType(ShadSwitch),
      );
      expect(statusTitle, findsOneWidget);
      expect(sleepSwitch, findsOneWidget);
      expect(tester.widget<ShadSwitch>(sleepSwitch).value, isFalse);
      expect(find.text('当前未请求阻止系统休眠。'), findsOneWidget);
      await tester.tap(sleepSwitch);
      await tester.pumpAndSettle();
      expect(ctrl.writes, [true]);
      expect(tester.widget<ShadSwitch>(sleepSwitch).value, isTrue);
      expect(find.text('当前未请求阻止系统休眠。'), findsOneWidget);

      ctrl.displayStatus(CaptureSleepProtection.requestAccepted);
      await tester.pumpAndSettle();
      expect(find.text('系统已接受本次采集的休眠保护请求。'), findsOneWidget);

      ctrl.reflectWrites = false;
      await tester.tap(sleepSwitch);
      await tester.pumpAndSettle();
      expect(ctrl.writes, [true, false]);
      expect(tester.widget<ShadSwitch>(sleepSwitch).value, isTrue);
      ctrl.reflectWrites = true;
      await tester.tap(sleepSwitch);
      await tester.pumpAndSettle();
      expect(tester.widget<ShadSwitch>(sleepSwitch).value, isFalse);

      ctrl.displayStatus(CaptureSleepProtection.requestUnconfirmed);
      await tester.pumpAndSettle();
      expect(find.text('无法确认系统已接受休眠保护请求。'), findsOneWidget);
      expect(find.text('系统已接受本次采集的休眠保护请求。'), findsNothing);

      ctrl.displayStatus(
        CaptureSleepProtection.unsupported,
        coreLoaded: false,
        clearCapturePreference: true,
      );
      await tester.pumpAndSettle();
      expect(find.text('当前客户端无法报告休眠保护请求状态。'), findsOneWidget);
      expect(sleepSwitch, findsNothing);

      ctrl.displayStatus(
        CaptureSleepProtection.unsupported,
        platform: 'android',
        clearCapturePreference: true,
      );
      await tester.pumpAndSettle();
      // Mobile settings hide desktop-host-only capture sleep protection entirely.
      expect(find.text('桌面采集的休眠保护'), findsNothing);
    },
  );
}
