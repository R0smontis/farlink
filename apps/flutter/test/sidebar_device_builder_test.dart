import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/main.dart';
import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/split_home/all_devices_page.dart';
import 'package:farlink_app/ui/split_home/device_home_page.dart';
import 'package:farlink_app/ui/split_home/favorites_page.dart';
import 'package:farlink_app/ui/split_home/remote_assist_page.dart';
import 'package:farlink_app/ui/split_home/settings_page.dart';
import 'package:farlink_app/ui/split_home/split_home_sidebar.dart';
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';

class _SidebarController extends FarlinkController {
  _SidebarController(this.count) : super(autoStartCore: false);

  final int count;

  void publish({bool online = false, bool reorder = false}) {
    state = state.copyWith(
      snapshot: CoreSnapshot(
        coreLoaded: true,
        local: const LocalDeviceState(platform: 'windows', deviceId: 'self'),
        devices: [
          for (var i = 0; i < count; i++)
            DeviceEntry(
              id: 'peer-${reorder && i < 2 ? 1 - i : i}',
              displayName: 'Saved peer ${reorder && i < 2 ? 1 - i : i}',
              platform: 'windows',
            ),
        ],
        account: AccountState(
          devices: [
            if (count > 0)
              AccountDeviceEntry(
                deviceId: 'peer-0',
                name: 'Account alias',
                platform: 'macos',
                publicKey: '',
                online: online,
                lastSeen: 0,
              ),
          ],
        ),
      ),
    );
  }
}

Finder get _sidebar => find.byType(SplitHomeSidebar);
Finder label(String text) =>
    find.descendant(of: _sidebar, matching: find.text(text));
Finder get _deviceRows => find.descendant(
  of: _sidebar,
  matching: find.byWidgetPredicate(
    (widget) => widget.runtimeType.toString() == '_SidebarDeviceRow',
  ),
);

Finder rowFor(String text) =>
    find.ancestor(of: label(text), matching: _deviceRows);

ScrollPosition _scroll(WidgetTester tester) => tester
    .state<ScrollableState>(
      find.descendant(of: _sidebar, matching: find.byType(Scrollable)),
    )
    .position;

Future<_SidebarController> _open(WidgetTester tester, int count) async {
  tester.view.physicalSize = const Size(1100, 750);
  tester.view.devicePixelRatio = 1;
  addTearDown(tester.view.reset);
  final controller = _SidebarController(count)
    ..publish()
    ..selectSection(HomeSection.remoteAssist);
  await tester.pumpWidget(
    ProviderScope(
      overrides: [farlinkControllerProvider.overrideWith((_) => controller)],
      child: const FarlinkApp(),
    ),
  );
  await tester.pumpAndSettle();
  return controller;
}

Future<void> _tap(WidgetTester tester, String title) async {
  await tester.tap(label(title));
  await tester.pumpAndSettle();
}

void main() {
  testWidgets('empty sidebar keeps group toggles and route shortcuts', (
    tester,
  ) async {
    await _open(tester, 0);
    expect(_deviceRows, findsNothing);
    expect(find.byType(RemoteAssistPage), findsOneWidget);
    await _tap(tester, '我的设备');
    expect(label('全部设备'), findsNothing);
    expect(label('开始协助'), findsOneWidget);
    await _tap(tester, '我的设备');
    await _tap(tester, '全部设备');
    expect(find.byType(AllDevicesPage), findsOneWidget);
    await _tap(tester, '远程协助');
    expect(label('开始协助'), findsNothing);
    expect(label('收藏设备'), findsNothing);
    await _tap(tester, '远程协助');
    await _tap(tester, '收藏设备');
    expect(find.byType(FavoritesPage), findsOneWidget);
    await _tap(tester, '设置');
    expect(find.byType(SettingsPage), findsOneWidget);
    await _tap(tester, '开始协助');
    expect(find.byType(RemoteAssistPage), findsOneWidget);
  });

  testWidgets(
    'four-device sidebar retains keyboard focus, selected style and reordering',
    (tester) async {
      final controller = await _open(tester, 4);
      expect(_deviceRows, findsNWidgets(4));
      await _tap(tester, 'Saved peer 0');
      expect(find.byType(DeviceHomePage), findsOneWidget);
      final selected = rowFor('Saved peer 0');
      final colorBox = find.descendant(
        of: selected,
        matching: find.byType(AnimatedContainer),
      );
      Color? selectedColor() =>
          (tester.widget<AnimatedContainer>(colorBox).decoration
                  as BoxDecoration)
              .color;
      expect(
        selectedColor(),
        FarlinkTokens.of(tester.element(selected)).sidebarSelectedBg,
      );
      final state = tester.state(selected);
      await tester.sendKeyEvent(LogicalKeyboardKey.tab);
      await tester.pumpAndSettle();
      final focus = FocusManager.instance.primaryFocus;

      controller.publish(online: true, reorder: true);
      await tester.pumpAndSettle();
      expect(FocusManager.instance.primaryFocus, same(focus));
      expect(tester.state(selected), same(state));
      expect(
        tester.getTopLeft(label('Saved peer 1')).dy,
        lessThan(tester.getTopLeft(label('Saved peer 0')).dy),
      );
      expect(
        selectedColor(),
        FarlinkTokens.of(tester.element(selected)).sidebarSelectedBg,
      );
      final tile = find.descendant(
        of: selected,
        matching: find.byType(PlatformRoundedTile),
      );
      expect(tester.widget<PlatformRoundedTile>(tile).active, isTrue);
      expect(label('Account alias'), findsNothing);

      await _tap(tester, '我的设备');
      expect(_deviceRows, findsNothing);
      await _tap(tester, '我的设备');
      expect(_deviceRows, findsNWidgets(4));
      expect(
        selectedColor(),
        FarlinkTokens.of(tester.element(selected)).sidebarSelectedBg,
      );
    },
  );

  testWidgets(
    '1000-device sidebar builds nearby configurations without changing scroll/routes',
    (tester) async {
      final controller = await _open(tester, 1000);
      final list = tester.widget<ListView>(
        find.descendant(of: _sidebar, matching: find.byType(ListView)),
      );
      expect(list.childrenDelegate, isA<SliverChildBuilderDelegate>());
      expect(list.childrenDelegate.estimatedChildCount, 1008);
      expect(_deviceRows.evaluate().length, lessThan(36));
      expect(label('Saved peer 999'), findsNothing);

      _scroll(tester).jumpTo(500);
      await tester.pumpAndSettle();
      controller.publish(online: true);
      await tester.pumpAndSettle();
      expect(_scroll(tester).pixels, 500);
      controller.selectSection(HomeSection.favorites);
      await tester.pumpAndSettle();
      expect(find.byType(FavoritesPage), findsOneWidget);
      expect(_scroll(tester).pixels, 500);
      controller.selectSection(HomeSection.remoteAssist);
      await tester.pumpAndSettle();
      expect(_scroll(tester).pixels, 500);

      for (
        var i = 0;
        i < 6 && label('收藏设备').hitTestable().evaluate().isEmpty;
        i++
      ) {
        final position = _scroll(tester);
        position.jumpTo(position.maxScrollExtent);
        await tester.pumpAndSettle();
      }
      expect(label('Saved peer 999').hitTestable(), findsOneWidget);
      expect(label('收藏设备').hitTestable(), findsOneWidget);
      final bottom = _scroll(tester).pixels;
      await _tap(tester, 'Saved peer 999');
      expect(
        tester.widget<DeviceHomePage>(find.byType(DeviceHomePage)).device.id,
        'peer-999',
      );
      expect(_scroll(tester).pixels, bottom);
      await _tap(tester, '收藏设备');
      expect(find.byType(FavoritesPage), findsOneWidget);
      expect(_scroll(tester).pixels, bottom);
      expect(_deviceRows.evaluate().length, lessThan(36));
    },
  );
}
