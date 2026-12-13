import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/split_home/settings_page.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

const sharingRow = '向直连设备提供本机唤醒地址';
const unsupported = '当前核心不支持设置唤醒地址分享。';
const reset = '恢复默认（开启）';

class WakeSettingsController extends FarlinkController {
  WakeSettingsController(
    bool? sharing, {
    bool coreLoaded = true,
    String platform = 'windows',
  }) : super(autoStartCore: false) {
    setSnapshot(sharing, coreLoaded: coreLoaded, platform: platform);
  }

  bool accept = true;
  final calls = <Map<String, dynamic>>[];

  void setSnapshot(
    bool? sharing, {
    bool coreLoaded = true,
    String platform = 'windows',
  }) {
    state = FarlinkAppState(
      snapshot: CoreSnapshot(
        coreLoaded: coreLoaded,
        local: LocalDeviceState(platform: platform, shareLanWakeMac: sharing),
      ),
    );
  }

  @override
  Future<bool> updateSettings(Map<String, dynamic> patch) async {
    calls.add(patch);
    if (accept) {
      setSnapshot(patch['share_lan_wake_mac'] as bool);
    }
    return accept;
  }
}

Future<void> openSettings(
  WidgetTester tester,
  WakeSettingsController ctrl,
) async {
  tester.view.physicalSize = const Size(960, 760);
  tester.view.devicePixelRatio = 1;
  addTearDown(tester.view.reset);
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
}

Finder wakeSwitch() => find.descendant(
  of: find
      .ancestor(of: find.text(sharingRow), matching: find.byType(Row))
      .first,
  matching: find.byType(ShadSwitch),
);

void main() {
  test('a strict snapshot boolean is distinct from absent or malformed', () {
    for (final entry in <Object?, bool?>{
      null: null,
      true: true,
      false: false,
      'true': null,
      1: null,
    }.entries) {
      expect(
        LocalDeviceState.fromJson({'share_lan_wake_mac': entry.key})
            .shareLanWakeMac,
        entry.value,
      );
    }
  });

  testWidgets('shows only saved state and reset writes explicit true', (
    tester,
  ) async {
    final ctrl = WakeSettingsController(true);
    await openSettings(tester, ctrl);
    final sw = wakeSwitch();
    expect(tester.widget<ShadSwitch>(sw).value, isTrue);
    ctrl.accept = false;
    await tester.tap(sw);
    await tester.pumpAndSettle();
    expect(ctrl.calls, [
      {'share_lan_wake_mac': false},
    ]);
    expect(tester.widget<ShadSwitch>(sw).value, isTrue);
    expect(find.text(reset), findsNothing);
    ctrl.accept = true;
    await tester.tap(sw);
    await tester.pumpAndSettle();
    expect(tester.widget<ShadSwitch>(sw).value, isFalse);
    await tester.tap(find.text(reset));
    await tester.pumpAndSettle();
    expect(ctrl.calls.last, {'share_lan_wake_mac': true});
    expect(tester.widget<ShadSwitch>(sw).value, isTrue);
  });

  for (final (sharing, coreLoaded, platform) in <(bool?, bool, String)>[
    (null, true, 'windows'),
    (true, false, 'windows'),
    (true, true, 'android'),
  ]) {
    testWidgets('unsupported ($sharing, $coreLoaded, $platform) cannot write', (
      tester,
    ) async {
      final ctrl = WakeSettingsController(
        sharing,
        coreLoaded: coreLoaded,
        platform: platform,
      );
      await openSettings(tester, ctrl);
      if (platform == 'android') {
        expect(find.text('向直连设备提供本机唤醒地址'), findsNothing);
        expect(find.text(reset), findsNothing);
      } else {
        final sw = wakeSwitch();
        expect(tester.widget<ShadSwitch>(sw).enabled, isFalse);
        expect(find.text(unsupported), findsOneWidget);
        expect(find.text(reset), findsNothing);
        await tester.tap(sw, warnIfMissed: false);
        await tester.pumpAndSettle();
      }
      expect(await ctrl.setShareLanWakeMac(true), isFalse);
      expect(ctrl.calls, isEmpty);
    });
  }
}
