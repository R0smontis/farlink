import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/split_home/settings_page.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

const _rowTitle = '保存远端桌面预览图';
const _unavailable = '当前客户端不提供预览图保存设置。';

class _PreviewCore extends FarlinkController {
  _PreviewCore() : super(autoStartCore: false);

  final writes = <bool>[];
  int? reply = 0;
  bool reflectWrites = true;

  ToastMessage? get toast => state.latestToast;

  void publish(
    Object? enabled, {
    String platform = 'windows',
    bool live = true,
  }) {
    state = state.copyWith(
      snapshot: CoreSnapshot(
        coreLoaded: live,
        local: LocalDeviceState.fromJson({
          'platform': platform,
          'save_remote_previews': enabled,
        }),
      ),
    );
  }

  @override
  int? sendSaveRemotePreviewsRequest(bool enabled) {
    writes.add(enabled);
    if (reply == 0 && reflectWrites) publish(enabled);
    return reply;
  }

  @override
  Future<bool> updateSettings(Map<String, dynamic> patch) =>
      throw StateError('Preview saving must not use generic settings');
}

Finder get _switch => find.descendant(
  of: find.ancestor(of: find.text(_rowTitle), matching: find.byType(Row)).first,
  matching: find.byType(ShadSwitch),
);

Future<void> _mount(WidgetTester tester, _PreviewCore core) async {
  tester.view.physicalSize = const Size(960, 860);
  tester.view.devicePixelRatio = 1;
  addTearDown(tester.view.reset);
  await tester.pumpWidget(
    ProviderScope(
      overrides: [farlinkControllerProvider.overrideWith((_) => core)],
      child: ShadApp(
        theme: buildFarlinkTheme(Brightness.light),
        home: const SettingsPage(),
      ),
    ),
  );
  await tester.pumpAndSettle();
  await tester.ensureVisible(find.text(_rowTitle));
}

Future<void> _tap(WidgetTester tester) async {
  await tester.tap(_switch);
  await tester.pumpAndSettle();
}

void main() {
  test(
    'missing and malformed readback keep legacy default but no authority',
    () {
      final absent = LocalDeviceState.fromJson({});
      expect(absent.savedRemotePreviews, isNull);
      expect(absent.saveRemotePreviews, isTrue);
      for (final value in [null, 1, 'false', <String, bool>{}]) {
        final local = LocalDeviceState.fromJson({
          'save_remote_previews': value,
        });
        expect(local.savedRemotePreviews, isNull);
        expect(local.saveRemotePreviews, isTrue);
      }
      for (final value in [true, false]) {
        final local = LocalDeviceState.fromJson({
          'save_remote_previews': value,
        });
        expect(local.savedRemotePreviews, value);
        expect(local.saveRemotePreviews, value);
      }
    },
  );

  testWidgets('updates only after native readback and never sends a no-op', (
    tester,
  ) async {
    final core = _PreviewCore()..publish(true);
    await _mount(tester, core);
    expect(tester.widget<ShadSwitch>(_switch).value, isTrue);
    expect(core.setSaveRemotePreviews(true), isTrue);
    expect(core.writes, isEmpty);
    expect(core.toast, isNull);

    core.reply = -1;
    await _tap(tester);
    expect(tester.widget<ShadSwitch>(_switch).value, isTrue);
    expect(core.toast?.title, '无法保存预览图设置');
    expect(core.toast?.isError, isTrue);

    core.reply = 0;
    core.reflectWrites = false;
    await _tap(tester);
    expect(tester.widget<ShadSwitch>(_switch).value, isTrue);
    expect(core.toast?.title, '桌面核心未确认保存预览图设置');
    expect(core.toast?.isError, isTrue);

    core.reflectWrites = true;
    await _tap(tester);
    expect(tester.widget<ShadSwitch>(_switch).value, isFalse);
    expect(core.writes, [false, false, false]);
    expect(core.toast?.title, '已保存预览图设置');
    expect(core.toast?.isError, isFalse);

    await _tap(tester);
    expect(tester.widget<ShadSwitch>(_switch).value, isTrue);
    expect(core.writes.last, isTrue);
  });

  testWidgets('unavailable before readback, on legacy core and on mobile', (
    tester,
  ) async {
    final core = _PreviewCore();
    await _mount(tester, core);
    for (final (platform, live, setting) in [
      ('windows', false, true),
      ('windows', true, null),
      ('macos', true, 'false'),
      ('android', true, true),
      ('ios', true, false),
    ]) {
      core.publish(setting, platform: platform, live: live);
      await tester.pumpAndSettle();
      final isMobile = platform == 'android' || platform == 'ios';
      if (isMobile) {
        expect(find.text('保存远端桌面预览图'), findsNothing);
      } else {
        expect(find.text(_unavailable), findsOneWidget);
        expect(_switch, findsNothing);
      }
      expect(core.setSaveRemotePreviews(false), isFalse);
      expect(core.writes, isEmpty);
      expect(core.toast, isNull);
    }

    core.publish(false, platform: 'macos');
    await tester.pumpAndSettle();
    expect(find.text(_unavailable), findsNothing);
    expect(tester.widget<ShadSwitch>(_switch).value, isFalse);
    core.publish(null, platform: 'macos');
    await tester.pumpAndSettle();
    expect(_switch, findsNothing);
    expect(core.writes, isEmpty);
  });
}
