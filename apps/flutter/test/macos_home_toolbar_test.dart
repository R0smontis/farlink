import 'dart:async';

import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/core/incoming_session.dart';
import 'package:farlink_app/core/local_preferences.dart';
import 'package:farlink_app/main.dart';
import 'package:farlink_app/ui/dialogs/macos_device_info_dialog.dart';
import 'package:farlink_app/ui/split_home/all_devices_page.dart';
import 'package:farlink_app/ui/split_home/macos_home_toolbar.dart';
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';

import '../tool/preview/controller.dart';

const _native = MethodChannel('cn.farlink.app/native');
const _viewType = 'cn.farlink.app/home-toolbar';

class _ToolbarBridge {
  final calls = <MethodCall>[];
  final confirmations = <Completer<Map<String, bool>>>[];
  late MethodChannel channel;
  int creations = 0;

  Map get data => calls.lastWhere((c) => c.method == 'update').arguments as Map;

  Future<void> start(WidgetTester tester, FarlinkController ctrl) async {
    tester.view.devicePixelRatio = 2;
    tester.view.physicalSize = const Size(1840, 1360);
    addTearDown(tester.view.reset);
    final messenger = tester.binding.defaultBinaryMessenger;
    messenger.setMockMethodCallHandler(_native, (call) async {
      if (call.method == 'macHomeToolbarSupported') return true;
      if (call.method == 'showDeviceConfirmation') {
        final reply = Completer<Map<String, bool>>();
        confirmations.add(reply);
        return reply.future;
      }
      return null;
    });
    messenger.setMockMethodCallHandler(SystemChannels.platform_views, (
      call,
    ) async {
      if (call.method == 'create' && call.arguments['viewType'] == _viewType) {
        creations++;
        channel = MethodChannel('$_viewType/${call.arguments['id']}');
        messenger.setMockMethodCallHandler(channel, (call) async {
          calls.add(call);
          return null;
        });
        addTearDown(() => messenger.setMockMethodCallHandler(channel, null));
      }
      return null;
    });
    addTearDown(() {
      messenger.setMockMethodCallHandler(SystemChannels.platform_views, null);
      messenger.setMockMethodCallHandler(_native, null);
    });
    await tester.pumpWidget(
      ProviderScope(
        overrides: [farlinkControllerProvider.overrideWith((_) => ctrl)],
        child: const FarlinkApp(),
      ),
    );
    await tester.pumpAndSettle();
    expect(creations, 1);
  }

  Future<void> action(String name, [Object? args]) =>
      TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger
          .handlePlatformMessage(
            channel.name,
            channel.codec.encodeMethodCall(MethodCall(name, args)),
            null,
          );
}

class _AccountController extends FarlinkController {
  _AccountController()
    : super(autoStartCore: false, persistLocalUiPrefs: false) {
    login('13812345678');
  }

  int checks = 0;
  int logouts = 0;

  void login(String user, {bool checking = false}) {
    state = FarlinkAppState(
      snapshot: CoreSnapshot(
        coreLoaded: true,
        local: LocalDeviceState(
          deviceId: 'me',
          platform: 'macos',
          password: 'SECRET',
          lanPassword: 'SECRET-LAN',
          signalTlsError: true,
          preferences: LocalPreferences(
            updateCheckStatus: checking ? 'checking' : 'available',
            updateReleaseTag: 'v1.8.2-pre.75.1',
          ),
        ),
        account: AccountState(
          signedIn: user.isNotEmpty,
          username: user,
          devices: const [
            AccountDeviceEntry(
              deviceId: 'me',
              name: 'myMac',
              platform: 'macos',
              publicKey: 'SECRET',
              online: true,
              lastSeen: 1,
            ),
            AccountDeviceEntry(
              deviceId: 'phone',
              name: 'My Phone',
              platform: 'android',
              publicKey: 'SECRET',
              online: true,
              lastSeen: 1,
            ),
          ],
        ),
        devices: const [
          DeviceEntry(
            id: 'other',
            displayName: 'other phone',
            fromAccount: true,
            platform: 'android',
          ),
        ],
        incomingSessions: [
          for (final files in [true, false])
            IncomingSession(
              remoteId: files ? 'data' : 'video',
              ticket: 1,
              displayName: 'Linux',
              startedAt: DateTime(2026),
              elapsed: Duration.zero,
              canDisconnect: true,
              dataOnly: files,
            ),
        ],
      ),
    );
  }

  @override
  void checkForUpdate() => checks++;
  @override
  void accountLogout() => logouts++;
}

void main() {
  testWidgets('only an online account device can start or stop a display', (
    tester,
  ) async {
    final ctrl = PreviewController(toolbarDemo: true);
    final bridge = _ToolbarBridge();
    await bridge.start(tester, ctrl);
    Map mobile(String id) =>
        (bridge.data['mobiles'] as List).singleWhere((d) => d['id'] == id)
            as Map;
    const id = '120010005';
    expect(mobile(id)['online'], true);
    for (final other in ['120010007', 'unrelated']) {
      await bridge.action('displayStart', other);
    }
    await tester.pump();
    expect((bridge.data['mobiles'] as List).any((d) => d['pending']), false);
    await bridge.action('displayStart', id);
    await tester.pump();
    expect(mobile(id)['pending'], true);
    await bridge.action('displayStart', id);
    await tester.pump(const Duration(seconds: 1));
    expect(mobile(id)['active'], true);
    expect(mobile(id)['pending'], false);
    await bridge.action('displayStop', '120010007');
    await tester.pump();
    expect(mobile(id)['active'], true);
    await bridge.action('displayStop', id);
    await tester.pump();
    expect(mobile(id)['active'], false);
    expect(bridge.creations, 1);
    await tester.pumpWidget(const SizedBox());
  }, variant: TargetPlatformVariant.only(TargetPlatform.macOS));

  testWidgets('native toolbar routes actions and updates a single view', (
    tester,
  ) async {
    final ctrl = PreviewController(toolbarDemo: true);
    final bridge = _ToolbarBridge();
    await bridge.start(tester, ctrl);
    expect(
      tester.getRect(find.byType(MacHomeToolbar)),
      const Rect.fromLTWH(744, 8, 168, 36),
    );
    expect(bridge.data['mobiles'], hasLength(4));
    expect(bridge.data['signalIssue'], isNull);
    expect(bridge.data['signedIn'], true);
    expect(bridge.data['dark'], false);
    tester.view.physicalSize = const Size(1560, 1120);
    await tester.pumpAndSettle();
    expect(
      tester.getRect(find.byType(MacHomeToolbar)),
      const Rect.fromLTWH(604, 8, 168, 36),
    );
    await bridge.action('sync');
    await tester.pump();
    expect(bridge.data['busy'], true);
    await tester.pump(const Duration(seconds: 1));
    expect(bridge.data['busy'], false);
    await bridge.action('status');
    await tester.pumpAndSettle();
    expect(find.text('连接与本机状态'), findsOneWidget);
    await bridge.action('settings');
    await tester.pumpAndSettle();
    expect(find.text('连接与本机状态'), findsNothing);
    expect(find.text('自动检查更新'), findsOneWidget);
    await bridge.action('release');
    await tester.pumpAndSettle();
    expect(find.text('检查更新').hitTestable(), findsOneWidget);
    expect(bridge.data['version'], '1.8.1');
    ctrl.setThemeMode(FarlinkThemeMode.dark);
    await tester.pumpAndSettle();
    expect(bridge.data['dark'], true);
    expect(bridge.creations, 1);
    await bridge.action('account');
    await tester.pumpAndSettle();
    expect(find.text('立即同步'), findsOneWidget);
    expect(bridge.data['enabled'], false);
    await bridge.action('devices');
    await tester.pumpAndSettle();
    expect(find.text('自动检查更新'), findsOneWidget);
    await tester.tap(find.text('完成'));
    await tester.pumpAndSettle();
    expect(bridge.data['enabled'], true);
    await bridge.action('devices');
    await tester.pumpAndSettle();
    expect(find.byType(AllDevicesPage), findsOneWidget);
    await bridge.action('device', '120010007');
    await tester.pumpAndSettle();
    final dialog = find.byType(MacDeviceInfoDialog);
    expect(
      tester.widget<MacDeviceInfoDialog>(dialog).name,
      'Xiaomi Pad 7S Pro 12.5',
    );
    expect(bridge.creations, 1);
    await tester.pumpWidget(const SizedBox());
    expect(bridge.calls.last.method, 'dispose');
  }, variant: TargetPlatformVariant.only(TargetPlatform.macOS));

  testWidgets('toolbar scopes data and rechecks state after a confirmation', (
    tester,
  ) async {
    final ctrl = _AccountController();
    final bridge = _ToolbarBridge();
    await bridge.start(tester, ctrl);
    expect(bridge.data['username'], '138******78');
    expect(bridge.data.toString(), isNot(contains('SECRET')));
    expect(bridge.data['incoming'], 1);
    expect(bridge.data['update'], 'v1.8.2-pre.75.1');
    expect(bridge.data['signalIssue'], contains('证书'));
    expect((bridge.data['mobiles'] as List).single['id'], 'phone');
    await bridge.action('lock');
    await tester.pumpAndSettle();
    expect(find.text('客户端锁定'), findsOneWidget);
    await bridge.action('device', 'other');
    await tester.pumpAndSettle();
    expect(find.byType(MacDeviceInfoDialog), findsNothing);
    await bridge.action('update');
    expect(ctrl.checks, 1);
    ctrl.login('13812345678', checking: true);
    await tester.pumpAndSettle();
    expect(bridge.data['canCheck'], false);
    await bridge.action('update');
    expect(ctrl.checks, 1);
    final oldRequest = bridge.action('logout');
    await tester.pump();
    ctrl.login('new account');
    bridge.confirmations.single.complete({'confirmed': true});
    await oldRequest;
    expect(ctrl.logouts, 0);
    final cancelled = bridge.action('logout');
    await tester.pump();
    bridge.confirmations.last.complete({'confirmed': false});
    await cancelled;
    expect(ctrl.logouts, 0);
    final accepted = bridge.action('logout');
    await tester.pump();
    bridge.confirmations.last.complete({'confirmed': true});
    await accepted;
    expect(ctrl.logouts, 1);
    ctrl.login('');
    await tester.pumpAndSettle();
    expect(bridge.data['mobiles'], isEmpty);
    expect(bridge.data['username'], isEmpty);
    await tester.pumpWidget(const SizedBox());
  }, variant: TargetPlatformVariant.only(TargetPlatform.macOS));
}
