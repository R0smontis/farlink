import 'package:farlink_app/core/connection_history.dart';
import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/core/incoming_session.dart';
import 'package:farlink_app/core/local_preferences.dart';
import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/split_home/windows_home_toolbar.dart';
import 'package:farlink_app/ui/widgets/home_spinner.dart';
import 'package:farlink_app/ui/widgets/windows_home_svg.dart';
import 'package:fluent_ui/fluent_ui.dart' as fluent;
import 'package:flutter/gestures.dart';
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart' show ShadApp;

const _windows = TargetPlatformVariant({TargetPlatform.windows});
const _history = MethodChannel('cn.farlink.app/connection-history');
// Fluent's FlyoutListTile also forwards its key to the inner HoverButton.
Finder _key(String key) => find.byWidgetPredicate(
  (widget) =>
      widget.key == ValueKey(key) &&
      (key.startsWith('windows-toolbar-') || widget is! fluent.HoverButton),
);
Finder _tool(String name) => _key('windows-toolbar-$name');
Finder _panel(String name) => _key('toolbar-panel-$name');

class _Client extends FarlinkController {
  _Client() : super(autoStartCore: false, persistLocalUiPrefs: false) {
    publish();
  }

  final calls = <String>[];
  void publish({
    bool busy = false,
    bool pending = false,
    bool connected = false,
    String alias = '',
    String user = '13812345678',
    String server = 'example.test',
  }) {
    state = FarlinkAppState(
      snapshot: CoreSnapshot(
        coreLoaded: true,
        local: const LocalDeviceState(
          deviceId: 'self',
          platform: 'windows',
          signalConnected: true,
          preferences: LocalPreferences(updateCheckStatus: 'idle'),
        ),
        account: AccountState(
          signedIn: user.isNotEmpty,
          busy: busy,
          username: user,
          serverHost: server,
          devices: [
            if (user.isNotEmpty)
              for (final id in ['phone', 'tablet', 'pc', 'self'])
                AccountDeviceEntry(
                  deviceId: id,
                  name: id,
                  alias: id == 'phone' ? alias : '',
                  online: id != 'tablet',
                  displayInvitePending: pending && id == 'phone',
                  platform: id == 'pc'
                      ? 'windows'
                      : id == 'tablet'
                      ? 'ios'
                      : 'android',
                  publicKey: id,
                  lastSeen: 0,
                ),
          ],
        ),
        devices: const [
          DeviceEntry(id: 'phone', displayName: 'Phone', platform: 'android'),
          DeviceEntry(
            id: 'outsider',
            displayName: 'Not in this account',
            fromAccount: true,
            platform: 'android',
            online: true,
          ),
        ],
        incomingSessions: [
          if (connected)
            IncomingSession(
              remoteId: 'source',
              ticket: 9,
              displayDeviceId: 'phone',
              displayName: 'My phone',
              startedAt: DateTime(2026),
              elapsed: Duration.zero,
              canDisconnect: true,
            ),
        ],
      ),
    );
  }

  @override
  void inviteWirelessDisplay(String deviceId) => calls.add('invite $deviceId');
  @override
  bool disconnectIncoming(String id, int ticket) {
    calls.add('end $id $ticket');
    return true;
  }

  @override
  void accountLogout() => calls.add('logout');
  @override
  void accountSync() => calls.add('sync');
  @override
  void openSettings({int tab = 0}) => calls.add('settings $tab');
  @override
  void checkForUpdate() => calls.add('check');
}

Future<_Client> _mount(
  WidgetTester tester, {
  Size size = const Size(920, 680),
  bool dark = false,
}) async {
  tester.view.devicePixelRatio = 1;
  tester.view.physicalSize = size;
  addTearDown(tester.view.reset);
  final ctrl = _Client();
  final messenger = tester.binding.defaultBinaryMessenger;
  messenger.setMockMethodCallHandler(_history, (call) async {
    if (call.method == 'open') {
      expect(call.arguments['title'], '连接记录');
      ctrl.calls.add('history');
      return 7;
    }
    return null;
  });
  addTearDown(() => messenger.setMockMethodCallHandler(_history, null));
  final container = ProviderContainer(
    overrides: [farlinkControllerProvider.overrideWith((_) => ctrl)],
  );
  addTearDown(container.dispose);
  addTearDown(ConnectionHistory.dispose);
  await tester.pumpWidget(
    UncontrolledProviderScope(
      container: container,
      child: Consumer(
        builder: (context, ref, _) {
          ConnectionHistory.attach(
            ref,
            preview: true,
            platform: TargetPlatform.windows,
          );
          return ShadApp(
            theme: buildFarlinkTheme(dark ? Brightness.dark : Brightness.light),
            home: Align(
              alignment: Alignment.topRight,
              child: WindowsHomeToolbar(
                onAccount: () => ctrl.calls.add('login'),
                onShowUpdates: () => ctrl.calls.add('updates'),
                onDeviceInfo: (d) => ctrl.calls.add('info ${d.id}'),
              ),
            ),
          );
        },
      ),
    ),
  );
  await tester.pumpAndSettle();
  return ctrl;
}

Future<void> _tap(WidgetTester tester, Finder f) async {
  await tester.tap(f, kind: PointerDeviceKind.mouse);
  await tester.pump();
  await tester.pump(const Duration(milliseconds: 250));
}

void main() {
  testWidgets('Windows caption uses four ordered assets and releases hover', (
    tester,
  ) async {
    final client = await _mount(tester);
    final mouse = await tester.createGesture(kind: PointerDeviceKind.mouse);
    await mouse.addPointer(location: Offset.zero);
    addTearDown(mouse.removePointer);
    double left = 920 - 4 * 48;
    for (final (tool, asset) in [
      ('display', 'second_screen'),
      ('history', 'message_center'),
      ('account', 'header'),
      ('more', 'help'),
    ]) {
      final button = _tool(tool);
      expect(tester.getRect(button), Rect.fromLTWH(left, 0, 48, 48));
      left += 48;
      String glyph() => tester
          .widget<WindowsHomeSvg>(
            find.descendant(of: button, matching: find.byType(WindowsHomeSvg)),
          )
          .name;
      expect(glyph(), 'toolbar_${asset}_normal');
      await mouse.moveTo(tester.getCenter(button));
      await tester.pump();
      expect(glyph(), 'toolbar_${asset}_hover');
      await mouse.moveTo(const Offset(300, 180));
      await tester.pump();
      expect(glyph(), 'toolbar_${asset}_normal');
    }
    await _tap(tester, _tool('history'));
    expect(client.calls, ['history']);
    expect(ConnectionHistory.viewId.value, 7);
    expect(find.byType(HomeSpinner), findsNothing);
    expect(tester.takeException(), isNull);
  }, variant: _windows);

  testWidgets(
    'Flyout rows replace each other, expose status, and dispatch updates',
    (tester) async {
      final client = await _mount(tester);
      await _tap(tester, _tool('more'));
      expect(tester.getSize(_panel('menu')).width, 200);
      for (final item in [
        'lock',
        'settings',
        'help',
        'status',
        'about',
        'update',
      ]) {
        expect(tester.getSize(_key('home-menu-$item')).height, 32);
      }
      await _tap(tester, _key('home-menu-help'));
      expect(_panel('menu'), findsNothing);
      expect(find.text('使用指南'), findsOneWidget);
      await tester.sendKeyEvent(LogicalKeyboardKey.escape);
      await tester.pumpAndSettle();
      expect(_panel('help'), findsNothing);
      await _tap(tester, _tool('more'));
      await _tap(tester, _key('home-menu-status'));
      expect(_key('windows-service-status'), findsOneWidget);
      await _tap(tester, _tool('more'));
      expect(_key('windows-service-status'), findsNothing);
      await _tap(tester, _tool('more'));
      await _tap(tester, _key('home-menu-update'));
      expect(client.calls, ['settings 0', 'updates', 'check']);
      expect(_panel('menu'), findsNothing);
    },
    variant: _windows,
  );

  testWidgets('Only current account mobiles can start or end a display', (
    tester,
  ) async {
    final client = await _mount(tester);
    await _tap(tester, _tool('display'));
    expect(tester.getSize(_panel('displays')).width, 284);
    expect(find.text('Not in this account'), findsNothing);
    expect(find.text('self'), findsNothing);
    expect(find.text('pc'), findsNothing);
    final phone = _key('display-device-phone');
    final tablet = _key('display-device-tablet');
    expect(tablet, findsOneWidget);
    final illustration = find.descendant(
      of: phone,
      matching: find.byWidgetPredicate(
        (w) => w is WindowsHomeSvg && w.name == 'toolbar_virtual_display',
      ),
    );
    expect(tester.widget<WindowsHomeSvg>(illustration).color, isNull);
    await _tap(tester, _key('display-toggle-offline'));
    expect(tablet, findsNothing);
    await _tap(tester, _key('display-refresh'));
    await _tap(tester, phone);
    client.publish(pending: true);
    await tester.pump();
    expect(find.byType(HomeSpinner), findsOneWidget);
    await _tap(tester, phone);
    expect(client.calls, ['sync', 'invite phone']);
    client.publish(connected: true);
    await tester.pumpAndSettle();
    expect(find.text('断开'), findsOneWidget);
    await _tap(tester, phone);
    expect(client.calls.last, 'end source 9');
    client.publish(busy: true);
    await tester.pump();
    expect(find.byType(HomeSpinner), findsOneWidget);
    await tester.tapAt(const Offset(100, 400));
    await tester.pumpAndSettle();
    expect(_panel('displays'), findsNothing);
  }, variant: _windows);

  testWidgets(
    'Account has direct actions and validates the account after confirmation',
    (tester) async {
      final client = await _mount(tester);
      await _tap(tester, _tool('account'));
      expect(tester.getSize(_panel('account')).width, 240);
      expect(find.text('138******78'), findsOneWidget);
      expect(find.text('账号管理'), findsNothing);
      await _tap(tester, find.text('立即同步'));
      await _tap(tester, _key('toolbar-account-logout'));
      expect(find.text('确认退出'), findsOneWidget);
      client.publish(server: 'another.test');
      await _tap(tester, find.text('确认退出'));
      expect(client.calls, ['sync']);
      await _tap(tester, _tool('account'));
      await _tap(tester, _key('toolbar-account-logout'));
      await _tap(tester, find.text('确认退出'));
      expect(client.calls, ['sync', 'logout']);
      client.publish(user: '');
      await tester.pumpAndSettle();
      await _tap(tester, _tool('account'));
      await _tap(tester, find.text('登录'));
      expect(client.calls.last, 'login');
    },
    variant: _windows,
  );

  testWidgets(
    'The display flyout tracks aliases and preserves connected colours',
    (tester) async {
      final client = await _mount(tester, dark: true);
      await _tap(tester, _tool('display'));
      expect(find.text('Phone'), findsOneWidget);
      client.publish(alias: '书房手机', connected: true);
      await tester.pumpAndSettle();
      expect(find.text('书房手机'), findsOneWidget);
      final artwork = tester.widget<WindowsHomeSvg>(
        find.descendant(
          of: _tool('display'),
          matching: find.byType(WindowsHomeSvg),
        ),
      );
      expect(artwork.name, 'toolbar_second_screen_connected_hover');
      expect(artwork.color, isNull);
      final mapper = artwork.colorMapper!;
      const blue = Color(0xFF2E82FF);
      expect(mapper.substitute(null, 'stop', 'stop-color', blue), blue);
      expect(
        mapper.substitute(null, 'rect', 'fill', const Color(0xFF000000)),
        const Color(0xFFFFFFFF),
      );
      client.publish(user: '');
      await tester.pumpAndSettle();
      expect(find.text('书房手机'), findsNothing);
      expect(find.text('登录账号'), findsOneWidget);
    },
    variant: _windows,
  );

  testWidgets('Small dark windows clamp flyouts and retain scrolling', (
    tester,
  ) async {
    const size = Size(312, 211);
    await _mount(tester, size: size, dark: true);
    for (final (tool, panel) in [
      ('more', 'menu'),
      ('display', 'displays'),
      ('account', 'account'),
    ]) {
      await _tap(tester, _tool(tool));
      final rect = tester.getRect(_panel(panel));
      expect(rect.left, greaterThanOrEqualTo(0));
      expect(rect.right, lessThanOrEqualTo(size.width));
      expect(rect.bottom, lessThanOrEqualTo(size.height));
      expect(
        find.descendant(of: _panel(panel), matching: find.byType(Scrollable)),
        findsWidgets,
      );
      expect(tester.takeException(), isNull);
    }
  }, variant: _windows);
}
