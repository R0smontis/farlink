import 'dart:convert';

import 'package:farlink_app/core/control_activity.dart';
import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/core/mobile_account_client.dart';
import 'package:farlink_app/main.dart';
import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/split_home/device_control_panel.dart';
import 'package:farlink_app/ui/split_home/settings_page.dart';
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

const channel = MethodChannel('cn.farlink.app/native');
const me = '100200300', pc = '120010001', phone = '120010005';
const desktop = DeviceEntry(
  id: pc,
  displayName: '983',
  online: true,
  presenceKnown: true,
  platform: 'windows',
  fromAccount: true,
);
Map<String, dynamic> viewer(
  String code,
  String id, {
  bool watch = false,
  bool pending = false,
  bool canEnd = true,
  int seconds = 52,
}) => {
  'device_id': id,
  'handle': code * 64,
  'watch_only': watch,
  'pending': pending,
  'can_disconnect': canEnd,
  'elapsed_seconds': seconds,
};
Map<String, dynamic> activity(
  List<Map<String, dynamic>> rows, {
  bool trusted = true,
}) => {
  'type': 'account_control_activity',
  'host_id': pc,
  'host_key': 'a' * 64,
  'to': me,
  'to_key': 'b' * 64,
  'can_manage': trusted,
  'sessions': rows,
};

CoreSnapshot roster({
  String platform = 'macos',
  bool multi = true,
  bool selfHosted = true,
  String username = 'Demo',
  bool signedIn = true,
  String host = 'signal.test',
  bool online = true,
  bool connected = false,
  int revision = 1,
  String wallpaper = '',
  bool watch = false,
  String? cable,
}) {
  AccountDeviceEntry member(
    String id,
    String name,
    String p,
    String key, {
    String alias = '',
  }) => AccountDeviceEntry(
    deviceId: id,
    name: name,
    platform: p,
    alias: alias,
    publicKey: key * 64,
    online: id != pc || online,
    presenceKnown: true,
    lastSeen: 0,
  );
  return CoreSnapshot(
    coreLoaded: true,
    local: LocalDeviceState(
      deviceId: me,
      hostName: 'Unaliased host',
      platform: platform,
      signalConnected: true,
      signalStatus: 'connected',
      allowRemoteAssist: true,
      serverHost: host,
      serverPort: 443,
      selfHosted: selfHosted,
      allowSameAccountControl: true,
      sameAccountControlEffective: true,
      incomingConfirmationUi: true,
      confirmIncomingConnections: false,
      hostFileTransferAllowed: true,
      microphonePlaybackAllowed: platform == 'windows' ? true : null,
      microphoneCableWarning: cable,
    ),
    permissions: PermissionState(platform: platform),
    devices: [
      DeviceEntry(
        id: pc,
        displayName: '983',
        platform: 'windows',
        online: online,
        presenceKnown: true,
        fromAccount: true,
        thumbnailPath: wallpaper,
      ),
      const DeviceEntry(
        id: '120010002',
        displayName: 'Mac mini',
        platform: 'macos',
        online: true,
      ),
      const DeviceEntry(
        id: '120010003',
        displayName: 'DESKTOP-10',
        platform: 'windows',
      ),
      const DeviceEntry(
        id: '120010004',
        displayName: 'Ubuntu',
        platform: 'linux',
      ),
    ],
    account: AccountState(
      signedIn: signedIn,
      username: username,
      serverHost: 'signal.test',
      serverPort: 443,
      controlPolicy: AccountControlPolicy(
        allowMultiControl: multi,
        revision: revision,
      ),
      devices: [
        member(pc, '983', 'windows', 'a'),
        member('120010002', 'Mac mini', 'macos', 'd'),
        member(
          me,
          'Unaliased host',
          platform,
          'b',
          alias: platform == 'windows' ? 'Windows PC' : 'MacBook Pro',
        ),
        member(phone, 'Raw Android', 'android', 'c', alias: 'Xiaomi 15S Pro'),
      ],
    ),
    sessions: [
      if (connected)
        RemoteSessionState(
          remoteId: pc,
          displayName: '983',
          status: 'connected',
          elapsedSeconds: 52,
          watchOnly: watch,
        ),
    ],
  );
}

class ControlFixture extends FarlinkController {
  ControlFixture({String? mobile})
    : super(
        autoStartCore: mobile != null,
        mobilePlatformForTesting: mobile,
        persistLocalUiPrefs: false,
      );
  FarlinkAppState get current => state;
  void load(
    CoreSnapshot snapshot, {
    Map<String, List<QuickLaunchItem>> quick = const {},
    int? view,
  }) {
    state = FarlinkAppState(
      snapshot: snapshot,
      selectedDeviceId: pc,
      sessionViewId: view,
      activeSessionId: view == null ? null : pc,
      quickLaunchByDevice: quick,
    );
  }

  void replace(CoreSnapshot snapshot) =>
      state = state.copyWith(snapshot: snapshot);
  final calls = <Map<String, dynamic>>[];
  final connect = <String>[];
  bool acknowledge = true;
  bool realConnect = false;
  int closed = 0;
  @override
  Future<void> disconnectActiveSession({
    bool keepVirtualDisplay = false,
  }) async {
    ++closed;
  }

  @override
  int sendLocalPreference(Map<String, Object?> patch) {
    calls.add(patch);
    replace(roster(platform: 'windows'));
    return 0;
  }

  @override
  Future<void> connectById({
    required String remoteId,
    required String password,
    bool rememberPassword = false,
    bool viewOnly = false,
  }) async {
    connect.add(remoteId);
    if (realConnect) {
      await super.connectById(
        remoteId: remoteId,
        password: password,
        rememberPassword: rememberPassword,
        viewOnly: viewOnly,
      );
    }
  }

  @override
  Future<bool> sendControlDisconnect(
    String host,
    Map<String, dynamic> request,
  ) async {
    calls.add(request);
    if (acknowledge) {
      receiveControlActivity(
        activity([if (request['takeover'] != null) viewer('2', me)]),
      );
    }
    return true;
  }

  @override
  int sendControlPolicyRequest(AccountControlPolicy policy) {
    calls.add(policy.toJson());
    replace(
      roster(multi: policy.allowMultiControl, revision: policy.revision + 1),
    );
    return 0;
  }
}

Widget _app(ControlFixture ctrl, {Widget? child}) => ProviderScope(
  overrides: [farlinkControllerProvider.overrideWith((_) => ctrl)],
  child: child == null
      ? const FarlinkApp(popOutSessions: true)
      : ShadApp(theme: buildFarlinkTheme(Brightness.light), home: child),
);
void main() {
  final remote = viewer('1', phone);
  final obs = viewer('3', '', watch: true);
  final grant = activity([remote]);
  const mac = TargetPlatformVariant({TargetPlatform.macOS});
  test('activity is scoped to the current server, account and host key', () {
    final snap = roster();
    final report = ControlActivity.parse(grant, snap)!;
    expect(report.canTakeOver, isTrue);
    expect(report.matches(roster(host: 'other')), isFalse);
    expect(report.matches(roster(host: 'inactive', selfHosted: false)), isTrue);
    expect(report.matches(roster(online: false)), isFalse);
    expect(report.matches(roster(signedIn: false)), isFalse);
    for (final patch in <Map<String, dynamic>>[
      {'to': phone},
      {'host_id': me},
      {'to_key': 'd' * 64},
      {'host_key': 'f' * 64},
      {
        'sessions': [remote, remote],
      },
      {
        'sessions': [viewer('2', pc)],
      },
      {
        'sessions': [viewer('3', phone, seconds: -1)],
      },
      {
        'sessions': [
          {...remote, 'watch_only': 1},
        ],
      },
      {
        'sessions': [viewer('z', phone)],
      },
    ]) {
      expect(ControlActivity.parse({...grant, ...patch}, snap), isNull);
    }
    final replacement = ControlActivity.parse(
      activity([viewer('4', phone)]),
      snap,
    )!;
    expect(replacement.covers(report, report.controlHandles), isFalse);
    final readOnly = ControlActivity.parse(
      activity([remote], trusted: false),
      snap,
    )!;
    expect(readOnly.covers(report, report.controlHandles), isFalse);
    expect(ControlActivity.parse(activity([obs]), snap)!.canTakeOver, isFalse);
    expect(
      ControlActivity.parse(activity([remote, obs]), snap)!.controlHandles,
      {'1' * 64},
    );
    expect(
      ControlActivity.parse(
        activity([viewer('2', me, pending: true)]),
        snap,
      )!.pendingHandle,
      '2' * 64,
    );
    expect(
      ControlActivity.parse(activity([viewer('2', me)]), snap)!.canTakeOver,
      isFalse,
    );
  });
  test(
    'mobile cache preserves server revision and does not invent support',
    () {
      const saved = MobileAccountSession(
        host: 'signal.test',
        port: 443,
        username: 'demo',
        accessToken: 'demo',
        refreshToken: '',
        controlPolicy: AccountControlPolicy(
          allowMultiControl: false,
          revision: 5,
        ),
      );
      final restored = MobileAccountSession.tryFromJsonString(
        saved.toJsonString(),
      )!;
      expect(restored.controlPolicy?.allowMultiControl, isFalse);
      expect(restored.copyWith(accessToken: 'new').controlPolicy?.revision, 5);
      expect(restored.copyWith(replacePolicy: true).controlPolicy, isNull);
      expect(AccountState.fromJson({}).controlPolicy, isNull);
      expect(
        AccountControlPolicy.parse({'revision': 2, 'allow_multi_control': 1}),
        isNull,
      );
    },
  );
  test(
    'a late takeover prompt must correspond to this admission and a live exclusive policy',
    () {
      final ctrl = ControlFixture();
      addTearDown(ctrl.dispose);
      final queued = activity([remote, viewer('2', me, pending: true)]);
      ctrl.load(roster(connected: true, multi: false), view: 12);
      ctrl.receiveControlActivity(queued);
      expect(ctrl.current.waitingControl?.pendingHandle, '2' * 64);
      ctrl.replace(roster(connected: true, multi: false, watch: true));
      expect(ctrl.current.waitingControl, isNull);
      ctrl.replace(roster(connected: true, multi: true));
      expect(ctrl.current.waitingControl, isNull);
      ctrl.replace(roster(connected: true, multi: false));
      ctrl.receiveControlActivity(activity([remote, viewer('2', me)]));
      expect(ctrl.current.waitingControl, isNull);
      ctrl.receiveControlActivity(
        activity([viewer('4', phone, pending: true)]),
      );
      expect(ctrl.current.waitingControl, isNull);
    },
  );

  testWidgets('heartbeat expiry, sign out and account changes remove reports', (
    t,
  ) async {
    final ctrl = ControlFixture()
      ..load(roster())
      ..receiveControlActivity(grant);
    addTearDown(ctrl.dispose);
    expect(ctrl.current.activityFor(desktop), isNotNull);
    await t.pump(const Duration(seconds: 12));
    ctrl.receiveControlActivity(grant);
    await t.pump(const Duration(seconds: 5));
    expect(ctrl.current.activityFor(desktop), isNotNull);
    await t.pump(ControlActivity.ttl);
    expect(ctrl.current.activityFor(desktop), isNull);
    ctrl.receiveControlActivity(grant);
    ctrl.replace(roster(username: 'other'));
    expect(ctrl.current.controlReports, isEmpty);
    ctrl.receiveControlActivity(grant);
    ctrl.replace(roster(signedIn: false));
    expect(ctrl.current.controlReports, isEmpty);
  });
  testWidgets('bad or missing confirmation cannot disconnect a new admission', (
    t,
  ) async {
    final ctrl = ControlFixture()
      ..load(roster(multi: false))
      ..receiveControlActivity(grant);
    addTearDown(ctrl.dispose);
    final report = ctrl.current.activityFor(desktop)!;
    await ctrl.connectForTakeover(desktop, report, () async {});
    expect(ctrl.calls, isEmpty);
    ctrl.receiveControlActivity(activity([viewer('2', phone)]));
    expect(
      await ctrl.endDeviceControls(report, report.controlHandles),
      isFalse,
    );
    expect(ctrl.calls, isEmpty);
    ctrl.receiveControlActivity(grant);
    ctrl.acknowledge = false;
    final action = ctrl.endDeviceControls(report, report.controlHandles);
    await t.pump();
    ctrl.replace(roster(signedIn: false));
    await t.pump(const Duration(milliseconds: 200));
    expect(await action, isFalse);
    expect(ctrl.calls.single['handles'], ['1' * 64]);
  });
  testWidgets(
    'one real window and the matching account report count only once',
    (t) async {
      final ctrl = ControlFixture()
        ..load(roster(connected: true), view: 20)
        ..receiveControlActivity(activity([viewer('2', me), remote]));
      await t.pumpWidget(
        _app(
          ctrl,
          child: const Column(
            children: [
              Row(children: [ControlledBadge(desktop)]),
              DeviceControlPanel(device: desktop),
            ],
          ),
        ),
      );
      await t.pumpAndSettle();
      expect(find.text('2'), findsOneWidget);
      expect(
        t.getSize(find.byKey(const ValueKey('control-count-badge'))).height,
        16,
      );
      expect(find.text('当前有 2 台本账号设备正在控制此电脑'), findsOneWidget);
      final bar = find.byKey(const ValueKey('device-control-bar'));
      expect(t.getSize(bar).height, 56);
      await t.tap(bar);
      await t.pumpAndSettle();
      expect(find.text('本机'), findsOneWidget);
      expect(find.text('MacBook Pro'), findsOneWidget);
      expect(find.text('Xiaomi 15S Pro'), findsOneWidget);
      expect(find.text('Raw Android'), findsNothing);
      expect(find.text('断开远控'), findsNWidgets(2));
      await t.pumpWidget(const SizedBox());
    },
  );
  testWidgets(
    'compact control list keeps viewing separate and does not overflow',
    (t) async {
      final ctrl = ControlFixture()
        ..load(roster(platform: 'android'))
        ..receiveControlActivity(activity([remote, obs], trusted: false));
      await t.pumpWidget(
        _app(
          ctrl,
          child: const Center(
            child: SizedBox(
              width: 274,
              child: DeviceControlPanel(device: desktop, mobile: true),
            ),
          ),
        ),
      );
      await t.pumpAndSettle();
      await t.tap(find.text('被控中'));
      await t.pumpAndSettle();
      expect(find.text('观看模式'), findsOneWidget);
      expect(find.text('本账号设备'), findsOneWidget);
      expect(
        t.widget<ShadButton>(find.byType(ShadButton).first).enabled,
        isFalse,
      );
      expect(t.takeException(), isNull);
      await t.pumpWidget(const SizedBox());
    },
  );

  for (final target in [TargetPlatform.android, TargetPlatform.iOS]) {
    testWidgets('exclusive mobile control can be cancelled before login', (
      t,
    ) async {
      t.view.devicePixelRatio = 2;
      t.view.physicalSize = const Size(824, 1830);
      addTearDown(t.view.reset);
      final ctrl = ControlFixture()
        ..load(roster(platform: target.name.toLowerCase(), multi: false))
        ..receiveControlActivity(grant);
      await t.pumpWidget(_app(ctrl));
      await t.pumpAndSettle();
      await t.tap(find.text('983').first);
      await t.pumpAndSettle();
      await t.tap(find.text('进入桌面').first);
      await t.pumpAndSettle();
      expect(find.text('接管设备'), findsOneWidget);
      await t.tap(find.text('取消').last);
      await t.pumpAndSettle();
      expect(ctrl.connect, isEmpty);
      expect(ctrl.calls, isEmpty);
      await t.pumpWidget(const SizedBox());
    }, variant: TargetPlatformVariant({target}));
  }

  testWidgets(
    'a late host response prompts once and cancellation closes only this waiting viewer',
    (t) async {
      final ctrl = ControlFixture()
        ..load(roster(connected: true, multi: false), view: 31);
      final requests = <Map<dynamic, dynamic>>[];
      t.binding.defaultBinaryMessenger.setMockMethodCallHandler(channel, (
        call,
      ) async {
        if (call.method == 'showDeviceConfirmation') {
          requests.add(call.arguments as Map);
          return {'confirmed': false};
        }
        return null;
      });
      await t.pumpWidget(
        ProviderScope(
          overrides: [farlinkControllerProvider.overrideWith((_) => ctrl)],
          child: const FarlinkApp(),
        ),
      );
      await t.pump();
      expect(requests, isEmpty);
      for (var i = 0; i < 2; i++) {
        ctrl.receiveControlActivity(
          activity([remote, viewer('2', me, pending: true)]),
        );
        await t.pump();
        await t.pump(const Duration(milliseconds: 200));
      }
      expect(requests.single['confirmLabel'], '接管设备');
      expect(ctrl.closed, 1);
      expect(ctrl.calls, isEmpty);
      await t.pumpWidget(const SizedBox());
    },
    variant: mac,
  );
  for (final multi in [true, false]) {
    testWidgets('home connects with multi control = $multi', (t) async {
      t.view.devicePixelRatio = 2;
      t.view.physicalSize = const Size(1840, 1360);
      addTearDown(t.view.reset);
      final dialogs = <Map<dynamic, dynamic>>[];
      t.binding.defaultBinaryMessenger.setMockMethodCallHandler(channel, (
        call,
      ) async {
        if (call.method == 'showDeviceConfirmation') {
          dialogs.add(call.arguments as Map);
          return {'confirmed': false};
        }
        return null;
      });
      final ctrl = ControlFixture()
        ..load(roster(multi: multi))
        ..receiveControlActivity(grant);
      await t.pumpWidget(_app(ctrl));
      await t.pumpAndSettle();
      expect(find.text('进入桌面'), findsOneWidget);
      expect(find.text('显示远控窗口'), findsNothing);
      await t.tap(find.text('进入桌面'));
      await t.pumpAndSettle();
      expect(ctrl.calls, isEmpty);
      if (multi) {
        expect(dialogs, isEmpty);
        expect(ctrl.connect, [pc]);
      } else {
        expect(dialogs.single['confirmLabel'], '接管设备');
        expect(ctrl.connect, isEmpty);
      }
      await t.pumpWidget(const SizedBox());
    }, variant: mac);
  }

  for (final platform in ['macos', 'android', 'ios']) {
    testWidgets('security settings expose one account policy on $platform', (
      t,
    ) async {
      final ctrl = ControlFixture()..load(roster(platform: platform));
      await t.pumpWidget(_app(ctrl, child: const SettingsPage(initialTab: 1)));
      await t.pumpAndSettle();
      expect(find.text('允许多控一'), findsOneWidget);
      if (platform == 'macos') {
        final row = find.byKey(const ValueKey('allow-multi-control'));
        await t.tap(
          find.descendant(of: row, matching: find.byType(ShadSwitch)),
        );
        await t.pumpAndSettle();
        expect(ctrl.calls.single, {
          'allow_multi_control': false,
          'revision': 1,
        });
        expect(
          ctrl.current.snapshot.account.controlPolicy?.allowMultiControl,
          isFalse,
        );
      }
      await t.pumpWidget(const SizedBox());
    });
  }

  testWidgets('CABLE Input remediation requires a fresh local confirmation', (
    t,
  ) async {
    t.view.devicePixelRatio = 1;
    t.view.physicalSize = const Size(1100, 980);
    addTearDown(t.view.reset);
    final ctrl = ControlFixture()
      ..load(roster(platform: 'windows', cable: 'host_cable_input_muted'));
    await t.pumpWidget(_app(ctrl, child: const SettingsPage(initialTab: 1)));
    await t.pumpAndSettle();
    expect(find.textContaining('CABLE Input 已静音'), findsOneWidget);
    Future<void> open() async {
      await t.ensureVisible(find.text('解除静音'));
      await t.tap(find.text('解除静音'));
      await t.pumpAndSettle();
      expect(find.text('解除 CABLE Input 静音'), findsOneWidget);
      expect(ctrl.calls, isEmpty);
    }

    await open();
    await t.tap(find.text('取消').last);
    await t.pumpAndSettle();
    expect(ctrl.calls, isEmpty);
    await open();
    await t.tap(find.text('解除静音').last);
    await t.pumpAndSettle();
    expect(ctrl.calls, [
      {'unmute_cable_input': true},
    ]);
    expect(ctrl.unmuteVirtualCableInput(), isFalse);
    expect(ctrl.calls, hasLength(1));
    await t.pumpWidget(const SizedBox());
  }, variant: const TargetPlatformVariant({TargetPlatform.windows}));
  for (final platform in ['android', 'ios']) {
    testWidgets(
      '$platform can finish an authorized takeover only after the host sees it',
      (t) async {
        final messenger = t.binding.defaultBinaryMessenger;
        messenger.setMockMethodCallHandler(
          channel,
          (call) async => switch (call.method) {
            'mobileStart' => {
              'host': 'signal.test',
              'port': 443,
              'device_name': 'Viewer',
            },
            'mobileCommand' => true,
            'mobileConnect' => 10,
            _ => null,
          },
        );
        t.binding.handleAppLifecycleStateChanged(AppLifecycleState.resumed);
        final ctrl = ControlFixture(mobile: platform)..realConnect = true;
        addTearDown(ctrl.dispose);
        await t.pump();
        ctrl.load(roster(platform: platform, multi: false));
        Future<void> emit(String method, Map<String, dynamic> args) async {
          final data = channel.codec.encodeMethodCall(MethodCall(method, args));
          await messenger.handlePlatformMessage(channel.name, data, null);
          await t.pump();
        }

        Future<void> sendReport(Map<String, dynamic> r) => emit(
          'mobileControlActivity',
          platform == 'android' ? {'report': jsonEncode(r)} : r,
        );
        await sendReport(activity([remote, obs]));
        final report = ctrl.current.activityFor(desktop)!;
        await ctrl.connectForTakeover(
          desktop,
          report,
          () => ctrl.connectById(remoteId: pc, password: ''),
        );
        await emit('mobileSession', {
          'attempt': 1,
          'status': 'connected',
          'platform': 'windows',
        });
        await t.pump(const Duration(milliseconds: 150));
        expect(ctrl.calls, isEmpty);
        await sendReport(
          activity([remote, obs, viewer('2', me, pending: true)]),
        );
        await t.pump(const Duration(milliseconds: 200));
        expect(ctrl.calls.single['takeover'], '2' * 64);
        expect(ctrl.calls.single['handles'], ['1' * 64]);
        expect(ctrl.calls.single['nonce'], hasLength(64));
        expect(ctrl.calls.single['to'], pc);
      },
    );
  }
}
