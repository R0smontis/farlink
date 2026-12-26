import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/main.dart';
import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/split_home/all_devices_page.dart';
import 'package:farlink_app/ui/split_home/device_home_page.dart';
import 'package:farlink_app/ui/split_home/favorites_page.dart';
import 'package:farlink_app/ui/split_home/split_home_sidebar.dart';
import 'package:flutter/foundation.dart' show defaultTargetPlatform, TargetPlatform;
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

class _DevicesController extends FarlinkController {
  _DevicesController(this.count) : super(autoStartCore: false);

  final int count;

  void publish({bool online = false, bool reorder = false}) {
    final order = List<int>.generate(count, (i) => i);
    if (reorder) {
      // Keep all profiles, but make the second computer precede the first.
      final index = count - 3;
      order.removeAt(index);
      order.insert(0, index);
    }
    state = state.copyWith(
      snapshot: CoreSnapshot(
        coreLoaded: true,
        local: const LocalDeviceState(
          deviceId: 'self',
          platform: 'windows',
          lanListening: true,
          lanAddress: '192.0.2.2',
          lanPort: 52888,
        ),
        devices: [
          for (final i in order)
            DeviceEntry(
              id: 'peer-$i',
              displayName: 'Saved alias $i',
              platform: i == count - 1
                  ? 'ios'
                  : i == count - 2
                  ? 'android'
                  : 'windows',
            ),
        ],
        account: AccountState(
          devices: [
            AccountDeviceEntry(
              deviceId: 'peer-0',
              name: 'Account alias',
              platform: 'macos',
              publicKey: '',
              online: online,
              lastSeen: 1,
            ),
          ],
        ),
      ),
    );
  }
}

Finder get _page => find.byType(AllDevicesPage);

Finder _card(String id, {bool local = false, bool skipOffstage = true}) =>
    find.descendant(
      of: _page,
      matching: find.byWidgetPredicate(
        (widget) =>
            widget is AllDevicesCardRow &&
            widget.device.id == id &&
            widget.isLocal == local,
        skipOffstage: skipOffstage,
      ),
      skipOffstage: skipOffstage,
    );

Finder _cards() => find.descendant(
  of: _page,
  matching: find.byType(AllDevicesCardRow, skipOffstage: false),
  skipOffstage: false,
);

ScrollPosition _scroll(WidgetTester tester, Finder region) => tester
    .state<ScrollableState>(
      find.descendant(of: region, matching: find.byType(Scrollable)),
    )
    .position;

Future<_DevicesController> _open(
  WidgetTester tester,
  int count, {
  Size size = const Size(1100, 750),
}) async {
  tester.view.physicalSize = size;
  tester.view.devicePixelRatio = 1;
  addTearDown(tester.view.reset);
  final controller = _DevicesController(count)
    ..publish()
    ..selectSection(HomeSection.allDevices);
  await tester.pumpWidget(
    ProviderScope(
      overrides: [farlinkControllerProvider.overrideWith((_) => controller)],
      child: const FarlinkApp(),
    ),
  );
  await tester.pumpAndSettle();
  return controller;
}

void main() {
  testWidgets(
    'All Devices builds only nearby rows on mount or presence change',
    (tester) async {
      final controller = await _open(tester, 1000);
      final mounted = _cards().evaluate().length;

      var builds = 0;
      final old = debugOnRebuildDirtyWidget;
      debugOnRebuildDirtyWidget = (element, builtOnce) {
        old?.call(element, builtOnce);
        if (element.widget is AllDevicesCardRow) builds++;
      };
      addTearDown(() => debugOnRebuildDirtyWidget = old);

      final first = _card('peer-0');
      final firstState = tester.state(first);
      controller.publish(online: true);
      await tester.pumpAndSettle();
      final presenceBuilds = builds;
      expect(tester.widget<AllDevicesCardRow>(first).device.online, isTrue);
      expect(tester.state(first), same(firstState));
      expect(find.text('Account alias'), findsNothing);

      final sidebar = _scroll(tester, find.byType(SplitHomeSidebar));
      sidebar.jumpTo(500);
      await tester.pumpAndSettle();
      final list = _scroll(tester, _page);
      final extent = list.maxScrollExtent;
      // Each platform has a distinct row pitch. Include the viewport and
      // allow for the small, fixed number of group headings and local rows.
      final pitch = switch (defaultTargetPlatform) {
        TargetPlatform.windows => 60.0,
        TargetPlatform.macOS => 64.0,
        _ => 72.0,
      };
      expect(
        extent + list.viewportDimension,
        inInclusiveRange(1000 * pitch, 1000 * pitch + 600),
      );
      expect(
        tester.getSize(first).height,
        defaultTargetPlatform == TargetPlatform.linux ? 62 : 56,
      );
      list.jumpTo(extent);
      await tester.pumpAndSettle();
      final atEnd = _cards().evaluate().length;
      expect(_card('peer-999').hitTestable(), findsOneWidget);
      expect(find.text('手机/平板').hitTestable(), findsOneWidget);
      controller.publish();
      await tester.pumpAndSettle();
      expect(_scroll(tester, _page).pixels, extent);
      expect(_card('peer-999').hitTestable(), findsOneWidget);

      controller.selectSection(HomeSection.favorites);
      await tester.pumpAndSettle();
      expect(find.byType(FavoritesPage), findsOneWidget);
      expect(_scroll(tester, find.byType(SplitHomeSidebar)).pixels, 500);
      controller.selectSection(HomeSection.allDevices);
      await tester.pumpAndSettle();
      expect(_scroll(tester, _page).pixels, 0);
      expect(_scroll(tester, find.byType(SplitHomeSidebar)).pixels, 500);

      expect(
        mounted,
        lessThan(25),
        reason: 'initial card mounts, extent=$extent',
      );
      expect(
        presenceBuilds,
        lessThan(25),
        reason: 'cards built for one presence update',
      );
      expect(atEnd, lessThan(25), reason: 'card mounts at end of scroll');
    },
    variant: const TargetPlatformVariant({
      TargetPlatform.linux, TargetPlatform.macOS, TargetPlatform.windows,
    }),
  );

  testWidgets(
    'All Devices keeps group geometry and card actions on small lists',
    (tester) async {
      final controller = await _open(tester, 4, size: const Size(1500, 900));
      final local = _card('self', local: true);
      final first = _card('peer-0');
      final second = _card('peer-1');
      final phone = _card('peer-2');
      expect(find.byKey(const ValueKey('home-status-button')), findsOneWidget);
      expect(tester.getSize(local).width, 760);
      expect(tester.getTopLeft(local).dx, 482);
      expect(tester.getSize(local).height, 62);
      expect(tester.getTopLeft(first).dy - tester.getTopLeft(local).dy, 72);
      expect(
        tester.getTopLeft(first).dy,
        lessThan(tester.getTopLeft(second).dy),
      );
      expect(
        tester.getTopLeft(second).dy,
        lessThan(tester.getTopLeft(phone).dy),
      );
      expect(find.text('本机 Windows'), findsOneWidget);
      expect(_cards().evaluate().length, 5);

      // Keep keyboard focus in the surrounding workspace during a data update.
      await tester.sendKeyEvent(LogicalKeyboardKey.tab);
      await tester.pumpAndSettle();
      final focused = FocusManager.instance.primaryFocus;
      final firstState = tester.state(first);
      controller.publish(online: true, reorder: true);
      await tester.pumpAndSettle();
      expect(FocusManager.instance.primaryFocus, same(focused));
      expect(tester.state(first), same(firstState));
      expect(
        tester.getTopLeft(second).dy,
        lessThan(tester.getTopLeft(first).dy),
      );

      await tester.tap(find.text('电脑'));
      await tester.pumpAndSettle();
      expect(local, findsNothing);
      expect(phone, findsOneWidget);
      await tester.tap(find.text('电脑'));
      await tester.pumpAndSettle();

      final info = find.descendant(
        of: local,
        matching: find.byKey(const ValueKey('device-info-button')),
      );
      await tester.tap(info);
      await tester.pumpAndSettle();
      expect(find.text('192.0.2.2:52888'), findsOneWidget);
      Navigator.of(tester.element(find.text('192.0.2.2:52888'))).pop();
      await tester.pumpAndSettle();
      await tester.tap(local);
      await tester.pumpAndSettle();
      expect(_page, findsOneWidget);

      controller.toggleFavorite('peer-0');
      await tester.pumpAndSettle();
      await tester.tap(first);
      await tester.pumpAndSettle();
      expect(find.byType(DeviceHomePage), findsOneWidget);
      controller.selectSection(HomeSection.favorites);
      await tester.pumpAndSettle();
      expect(
        find.descendant(
          of: find.byType(FavoritesPage),
          matching: find.text('Saved alias 0'),
        ),
        findsOneWidget,
      );
      controller.selectSection(HomeSection.allDevices);
      await tester.pumpAndSettle();
      expect(find.text('添加你的其他设备'), findsNothing);
      expect(find.text('电脑'), findsOneWidget);

      tester.view.physicalSize = const Size(390, 780);
      final narrowController = _DevicesController(4)
        ..publish()
        ..selectSection(HomeSection.allDevices);
      await tester.pumpWidget(
        ProviderScope(
          key: const ValueKey('all-devices-narrow'),
          overrides: [
            farlinkControllerProvider.overrideWith((_) => narrowController),
          ],
          child: ShadApp(
            theme: buildFarlinkTheme(Brightness.light),
            builder: (_, inner) => FarlinkThemeScope(
              tokens: FarlinkTokens.light,
              accent: FarlinkAccent.signalOrange,
              child: inner!,
            ),
            home: AllDevicesPage(
              onShowDeviceInfo: (_, _) {},
              onOpenDevice: (_) {},
            ),
          ),
        ),
      );
      await tester.pumpAndSettle();
      expect(tester.getSize(local).width, 314);
      expect(tester.getTopLeft(local).dx, 38);
      expect(find.text('添加你的其他设备'), findsNothing);
      expect(local, findsOneWidget);
    },
  );
}
