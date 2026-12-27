import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/core/local_preferences.dart';
import 'package:farlink_app/main.dart';
import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/split_home/all_devices_page.dart';
import 'package:farlink_app/ui/split_home/device_home_page.dart';
import 'package:farlink_app/ui/split_home/favorites_page.dart';
import 'package:farlink_app/ui/split_home/remote_assist_page.dart';
import 'package:farlink_app/ui/split_home/settings_page.dart';
import 'package:farlink_app/ui/split_home/split_home_sidebar.dart';
import 'package:farlink_app/ui/split_home/workspace_header.dart';
import 'package:farlink_app/ui/widgets/device_platform_icon.dart';
import 'package:farlink_app/ui/widgets/home_icon.dart';
import 'package:flutter/foundation.dart' show defaultTargetPlatform, TargetPlatform;
import 'package:flutter/gestures.dart' show PointerDeviceKind;
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart' show LucideIcons;

class _SidebarController extends FarlinkController {
  _SidebarController(this.count) : super(autoStartCore: false);

  final int count;

  void publish({
    bool online = false,
    bool reorder = false,
    String accountInfo = '',
    String recentInfo = '',
    String recentPlatform = 'windows',
  }) {
    state = state.copyWith(
      snapshot: CoreSnapshot(
        coreLoaded: true,
        local: const LocalDeviceState(
          platform: 'windows',
          deviceId: 'self',
          preferences: LocalPreferences(updateCheckStatus: 'idle'),
        ),
        devices: [
          for (var i = 0; i < count; i++)
            DeviceEntry(
              id: 'peer-${reorder && i < 2 ? 1 - i : i}',
              displayName: 'Saved peer ${reorder && i < 2 ? 1 - i : i}',
              platform: recentPlatform,
              deviceInfoJson: recentInfo,
            ),
        ],
        account: AccountState(
          devices: [
            if (count > 0)
              AccountDeviceEntry(
                deviceId: 'peer-0',
                name: 'Account alias',
                platform: 'macos',
                deviceInfoJson: accountInfo,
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
  testWidgets(
    'workspace title and empty space drag without stealing header clicks',
    (tester) async {
      const window = MethodChannel('window_manager');
      const native = MethodChannel('cn.farlink.app/native');
      final messenger = tester.binding.defaultBinaryMessenger;
      final calls = <String>[];
      for (final channel in [window, native]) {
        messenger.setMockMethodCallHandler(channel, (call) async {
          calls.add(call.method);
          if (call.method == 'isFullScreen' || call.method == 'isMaximized') {
            return false;
          }
          return null;
        });
        addTearDown(() => messenger.setMockMethodCallHandler(channel, null));
      }
      final ctrl = await _open(tester, 2);
      final header = find.byType(WorkspaceHeader);
      final rect = tester.getRect(header);
      Future<void> drag(Offset start) async {
        calls.clear();
        final mouse = await tester.startGesture(
          start,
          kind: PointerDeviceKind.mouse,
        );
        await mouse.moveBy(const Offset(6, 2));
        await tester.pump();
        await mouse.moveBy(const Offset(12, 3));
        await mouse.up();
        await tester.pumpAndSettle();
        expect(
          calls.where(
            (m) => m == 'startDragging' || m == 'startMainWindowDrag',
          ),
          hasLength(1),
          reason: 'drag at $start, calls $calls',
        );
      }

      await drag(rect.center);
      calls.clear();
      await tester.tapAt(rect.center);
      await tester.pump(const Duration(milliseconds: 80));
      await tester.tapAt(rect.center);
      await tester.pumpAndSettle();
      expect(calls, anyOf(contains('maximize'), contains('zoomMainWindow')));
      await drag(rect.topRight + const Offset(-174, 7));
      ctrl.selectDevice('peer-0');
      await tester.pumpAndSettle();
      await drag(
        tester.getCenter(
          find.descendant(of: header, matching: find.text('Saved peer 0')),
        ),
      );
      expect(find.byIcon(LucideIcons.menu), findsNothing);
      final server = find.descendant(
        of: header,
        matching: find.byKey(const ValueKey('home-status-button')),
      );
      await drag(tester.getCenter(server));
      expect(find.text('连接与本机状态'), findsNothing);
      calls.clear();
      await tester.tap(server);
      await tester.pump();
      await tester.pump(const Duration(milliseconds: 160));
      expect(find.text('连接与本机状态'), findsOneWidget);
      expect(find.text('受信任设备'), findsNothing);
      await tester.tapAt(rect.center);
      await tester.pumpAndSettle();
      expect(find.text('关于 Farlink'), findsNothing);
      expect(find.text('检查更新'), findsNothing);
      expect(calls, isNot(contains('startDragging')));
      expect(calls, isNot(contains('startMainWindowDrag')));
    },
  );

  test(
    'Windows icon uses the product name, never the shared kernel version',
    () {
      String icon(String os) =>
          DevicePlatformIcon.normalizePlatform('windows', osVersion: os);
      expect(icon('Microsoft Windows 10 Pro 64 位'), 'windows10');
      expect(icon('Windows 10 企业版'), 'windows10');
      expect(icon('Windows 11 Pro 64 位'), 'windows');
      expect(icon('Windows 10.0.22631'), 'windows');
      expect(icon('Windows Server 2022'), 'windows');
      expect(icon(''), 'windows');
      expect(DevicePlatformIcon.normalizePlatform('win10'), 'windows10');
      expect(DevicePlatformIcon.normalizePlatform('darwin'), 'macos');
    },
  );

  testWidgets(
    'device icon refreshes on version-only sync and falls back safely',
    (tester) async {
      final ctrl = await _open(tester, 1);
      final tile = find.descendant(
        of: _sidebar,
        matching: find.byType(PlatformRoundedTile),
      );
      final asset = find.descendant(of: tile, matching: find.byType(HomeIcon));
      final fallback = find.descendant(
        of: tile,
        matching: find.byType(DevicePlatformIcon),
      );
      void expectWindowsAsset() {
        expect(fallback, findsNothing);
        expect(asset, findsOneWidget);
        expect(tester.getSize(asset), const Size.square(20));
      }

      LinearGradient gradient() {
        final box = tester.widget<Container>(
          find.descendant(of: tile, matching: find.byType(Container)),
        );
        return (box.decoration as BoxDecoration).gradient as LinearGradient;
      }

      expectWindowsAsset();
      const win10 = '{"os_version":"Windows 10 Home 64 位"}';
      ctrl.publish(accountInfo: win10);
      await tester.pumpAndSettle();
      expect(asset, findsNothing);
      expect(
        tester.widget<DevicePlatformIcon>(fallback).osVersion,
        'Windows 10 Home 64 位',
      );
      final panes = find.descendant(
        of: fallback,
        matching: find.byType(CustomPaint),
      );
      expect(panes, findsOneWidget);
      final offline = gradient();

      ctrl.publish(accountInfo: '{"os_version":"Windows 11 Pro 64 位"}');
      await tester.pumpAndSettle();
      expectWindowsAsset();
      ctrl.publish(recentInfo: '{');
      await tester.pumpAndSettle();
      expectWindowsAsset();
      ctrl.publish(recentInfo: win10, online: true);
      await tester.pumpAndSettle();
      expect(asset, findsNothing);
      expect(panes, findsOneWidget);
      expect(gradient().colors, isNot(offline.colors));

      ctrl.publish(recentPlatform: 'other');
      await tester.pumpAndSettle();
      expect(asset, findsNothing);
      expect(
        find.descendant(
          of: fallback,
          matching: find.byIcon(LucideIcons.monitor),
        ),
        findsOneWidget,
      );
      expect(gradient().colors, offline.colors);
    },
  );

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
    expect(label('局域网 / IP 直连'), findsNothing);
    expect(find.byKey(const ValueKey('lan-connect')), findsNothing);
    expect(find.text('IP 直连'), findsNothing);
    await tester.enterText(find.byType(EditableText), '192.0.2.5');
    await tester.pump();
    await tester.ensureVisible(find.text('连接'));
    await tester.tap(find.text('连接'));
    await tester.pumpAndSettle();
    expect(find.text('连接到 192.0.2.5:52888'), findsOneWidget);
    await tester.tap(find.text('取消'));
    await tester.pumpAndSettle();
    expect(find.text('局域网 / IP 直连'), findsNothing);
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
      // Windows and macOS include spacing in the navigation rows.
      final inlineSpacing =
          defaultTargetPlatform == TargetPlatform.macOS ||
          defaultTargetPlatform == TargetPlatform.windows;
      expect(
        list.childrenDelegate.estimatedChildCount,
        inlineSpacing ? 1005 : 1008,
      );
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
    variant: const TargetPlatformVariant({
      TargetPlatform.linux, TargetPlatform.macOS, TargetPlatform.windows,
    }),
  );
}
