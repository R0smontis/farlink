import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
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
  }) {
    state = FarlinkAppState(
      snapshot: CoreSnapshot(
        coreLoaded: coreLoaded,
        local: LocalDeviceState(
          platform: platform,
          captureSleepProtection: protection,
        ),
      ),
    );
  }

  @override
  Future<bool> updateSettings(Map<String, dynamic> patch) async {
    throw StateError('sleep readback must not write a setting');
  }
}

void main() {
  testWidgets(
    'capture sleep result is read-only and does not promise sleep state',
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
      final readback = find
          .ancestor(of: statusTitle, matching: find.byType(Row))
          .first;
      expect(statusTitle, findsOneWidget);
      expect(
        find.descendant(of: readback, matching: find.byType(ShadSwitch)),
        findsNothing,
      );
      expect(find.text('本客户端当前未请求阻止系统休眠。'), findsOneWidget);
      await tester.tap(statusTitle);
      await tester.pumpAndSettle();

      ctrl.displayStatus(CaptureSleepProtection.requestAccepted);
      await tester.pumpAndSettle();
      expect(find.text('系统已接受本次采集的休眠保护请求。实际休眠仍由系统决定。'), findsOneWidget);

      ctrl.displayStatus(CaptureSleepProtection.requestUnconfirmed);
      await tester.pumpAndSettle();
      expect(find.text('本客户端未能确认系统接受休眠保护请求。'), findsOneWidget);

      ctrl.displayStatus(
        CaptureSleepProtection.requestAccepted,
        coreLoaded: false,
      );
      await tester.pumpAndSettle();
      expect(find.text('当前客户端无法报告休眠保护请求状态。'), findsOneWidget);

      ctrl.displayStatus(
        CaptureSleepProtection.requestAccepted,
        platform: 'android',
      );
      await tester.pumpAndSettle();
      expect(find.text('当前客户端无法报告休眠保护请求状态。'), findsOneWidget);
    },
  );
}
