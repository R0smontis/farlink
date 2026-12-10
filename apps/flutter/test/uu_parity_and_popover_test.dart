import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/split_home/device_home_page.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

class _ParityTestController extends FarlinkController {
  _ParityTestController() : super(autoStartCore: false);
}

void main() {
  test('theme configures zero popover padding, none decoration, and snappy durations', () {
    final theme = buildFarlinkTheme(Brightness.light);
    expect(theme.popoverTheme.padding, EdgeInsets.zero);
    expect(theme.popoverTheme.decoration, ShadDecoration.none);
    expect(theme.popoverTheme.effects, isNotNull);
    final popFade = theme.popoverTheme.effects!.first;
    expect(popFade, isA<FadeEffect>());
    expect((popFade as FadeEffect).duration!.inMilliseconds, lessThanOrEqualTo(120));

    final dialogIn = theme.primaryDialogTheme.animateIn!.first;
    expect(dialogIn, isA<FadeEffect>());
    expect((dialogIn as FadeEffect).duration!.inMilliseconds, lessThanOrEqualTo(120));

    final alertIn = theme.alertDialogTheme.animateIn!.first;
    expect(alertIn, isA<FadeEffect>());
    expect((alertIn as FadeEffect).duration!.inMilliseconds, lessThanOrEqualTo(120));
  });

  testWidgets(
    'DeviceHomePage treats LAN devices as online and renders enter desktop CTA',
    (tester) async {
      final ctrl = _ParityTestController();
      const lanDevice = DeviceEntry(
        id: 'lan-desktop',
        displayName: 'DESKTOP-RC43HCL',
        lan: true,
        endpoint: '192.168.1.64:52888',
        lanAddress: '192.168.1.64',
        lanPort: 52888,
        online: false,
        presenceKnown: false,
        platform: 'windows',
      );

      await tester.pumpWidget(
        ProviderScope(
          overrides: [farlinkControllerProvider.overrideWith((_) => ctrl)],
          child: ShadApp(
            theme: buildFarlinkTheme(Brightness.light),
            builder: (_, inner) => FarlinkThemeScope(
              tokens: FarlinkTokens.light,
              accent: FarlinkAccent.signalOrange,
              child: inner ?? const SizedBox.shrink(),
            ),
            home: DeviceHomePage(
              device: lanDevice,
              onEnterDesktop: () {},
              onWatchMode: () {},
              onFileTransfer: () {},
              onPortForward: () {},
              onOpenMoreTools: () {},
              onAddQuickLaunch: () {},
            ),
          ),
        ),
      );
      await tester.pumpAndSettle();

      expect(find.text('进入桌面'), findsOneWidget);
      expect(find.text('尝试连接'), findsNothing);
    },
  );
}
