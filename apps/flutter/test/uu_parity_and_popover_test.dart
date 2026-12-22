import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/dialogs/more_tools_dialog.dart';
import 'package:farlink_app/ui/split_home/device_home_page.dart';
import 'package:flutter/gestures.dart' show PointerDeviceKind;
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

class _ParityTestController extends FarlinkController {
  _ParityTestController() : super(autoStartCore: false);
}

void main() {
  testWidgets('More Tools highlights only available actions in neutral gray', (tester) async {
    var calls = 0;
    void action() => calls++;
    await tester.pumpWidget(ShadApp(
      theme: buildFarlinkTheme(Brightness.light),
      home: MoreToolsDialog(
        device: const DeviceEntry(
          id: 'offline', displayName: 'Offline', online: false, presenceKnown: true,
        ),
        canWakeOverride: false,
        onFileTransfer: action,
        onPortForward: action,
        onWatchMode: action,
        onWake: action,
        onCopyEndpoint: action,
      ),
    ));
    await tester.pumpAndSettle();
    expect(find.text('连接后开启防窥'), findsNothing);
    Color? background(String label) {
      final tile = find.ancestor(of: find.text(label), matching: find.byType(Container)).first;
      return (tester.widget<Container>(tile).decoration! as BoxDecoration).color;
    }

    final mouse = await tester.createGesture(kind: PointerDeviceKind.mouse);
    await mouse.addPointer(location: Offset.zero);
    for (final label in ['文件传输', '观看模式', '端口映射', '远程开机']) {
      final before = background(label);
      await mouse.moveTo(tester.getCenter(find.text(label)));
      await tester.pumpAndSettle();
      expect(background(label), before);
      await tester.tap(find.text(label));
      expect(calls, 0);
    }
    await mouse.moveTo(tester.getCenter(find.text('复制设备地址')));
    await tester.pumpAndSettle();
    expect(background('复制设备地址'), FarlinkTokens.light.softButtonHoverBg);
    await mouse.removePointer();
  });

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
