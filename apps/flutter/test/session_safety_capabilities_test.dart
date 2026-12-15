import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/core/session_safety_capabilities.dart';
import 'package:farlink_app/main.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

class _Controller extends FarlinkController {
  _Controller() : super(autoStartCore: false);

  FarlinkAppState get current => state;

  void publish(RemoteSessionState session, {bool coreLoaded = true}) {
    state = FarlinkAppState(
      activeSessionId: session.remoteId,
      snapshot: CoreSnapshot(coreLoaded: coreLoaded, sessions: [session]),
    );
  }
}

RemoteSessionState _session({
  bool supported = true,
  bool requested = false,
  bool? outputMuted,
  bool privacy = false,
  bool watchOnly = false,
  bool locked = false,
  String status = 'connected',
}) => RemoteSessionState.fromJson({
  'remote_id': 'fixture-peer',
  'status': status,
  if (supported) 'host_mute_supported': true,
  if (supported) 'privacy_available': true,
  'privacy_active': privacy,
  'host_mute': requested,
  if (outputMuted != null) 'host_output_muted': outputMuted,
  'watch_only': watchOnly,
  'view_only_locked': locked,
});

Future<void> _mount(WidgetTester tester, _Controller controller) async {
  tester.view.physicalSize = const Size(1000, 760);
  tester.view.devicePixelRatio = 1;
  addTearDown(tester.view.reset);
  await tester.pumpWidget(
    ProviderScope(
      overrides: [farlinkControllerProvider.overrideWith((_) => controller)],
      child: const FarlinkApp(),
    ),
  );
  await tester.pump(const Duration(milliseconds: 120));
}

void main() {
  test(
    'missing capability, unloaded core and stale or read-only state are safe',
    () {
      final legacy = _session(supported: false, requested: true, privacy: true);
      expect(legacy.hasPrivacyReport(coreLoaded: true), isFalse);
      expect(legacy.reportsPrivacyActive(coreLoaded: true), isFalse);
      expect(legacy.canRequestHostMute(desktopCoreLoaded: true), isFalse);
      final capable = _session(requested: true, privacy: true);
      expect(capable.canRequestPrivacy(coreLoaded: true), isTrue);
      expect(capable.canRequestHostMute(desktopCoreLoaded: true), isTrue);
      expect(capable.canRequestPrivacy(coreLoaded: false), isFalse);
      expect(capable.canRequestHostMute(desktopCoreLoaded: false), isFalse);
      for (final restricted in [
        _session(watchOnly: true),
        _session(locked: true),
        _session(status: 'connecting', requested: true, privacy: true),
        _session(status: 'disconnected', requested: true, privacy: true),
      ]) {
        expect(restricted.canRequestPrivacy(coreLoaded: true), isFalse);
        expect(restricted.canRequestHostMute(desktopCoreLoaded: true), isFalse);
      }
    },
  );

  test(
    'no native connection does not fabricate host mute or privacy success',
    () {
      final controller = _Controller()..publish(_session());
      addTearDown(controller.dispose);
      controller.setHostMute(true);
      expect(controller.current.activeSession?.hostMute, isFalse);
      expect(controller.current.sessionOverrides, isEmpty);
      expect(controller.current.latestToast?.isError, isTrue);
      controller.setPrivacyScreen(true);
      expect(controller.current.activeSession?.privacyActive, isFalse);
      expect(controller.current.sessionOverrides, isEmpty);
      expect(controller.current.latestToast?.isError, isTrue);
    },
  );

  testWidgets('safety popover never promotes requested mute to protection', (
    tester,
  ) async {
    final controller = _Controller()..publish(_session(requested: true));
    await _mount(tester, controller);
    await tester.tap(find.byIcon(LucideIcons.shieldAlert));
    await tester.pump(const Duration(milliseconds: 120));

    expect(find.text('已请求静音，实际状态未确认'), findsOneWidget);
    expect(find.text('被控端已静音'), findsNothing);
    expect(find.text('已外放'), findsNothing);
    expect(find.text('已防护'), findsNothing);
    expect(find.text('防窥未确认'), findsOneWidget);

    controller.publish(_session(requested: true, outputMuted: false));
    await tester.pump(const Duration(milliseconds: 120));
    expect(find.text('被控端未静音'), findsOneWidget);
    controller.publish(_session(outputMuted: true));
    await tester.pump(const Duration(milliseconds: 120));
    expect(find.text('被控端已静音'), findsOneWidget);
    expect(tester.widget<ShadSwitch>(find.byType(ShadSwitch).first).value, isFalse);

    controller.publish(_session(requested: true, privacy: true, locked: true));
    await tester.pump(const Duration(milliseconds: 120));
    expect(find.text('已报告防窥'), findsOneWidget);
    expect(find.text('已防护'), findsNothing);
    final muteSwitch = tester.widget<ShadSwitch>(find.byType(ShadSwitch).first);
    expect(muteSwitch.enabled, isFalse);

    controller.publish(
      _session(supported: false, requested: true, privacy: true),
    );
    await tester.pump(const Duration(milliseconds: 120));
    expect(find.text('防窥未确认'), findsOneWidget);
    expect(find.text('不可用'), findsOneWidget);
    final legacySwitch = tester.widget<ShadSwitch>(
      find.byType(ShadSwitch).first,
    );
    expect(legacySwitch.value, isFalse);
    expect(legacySwitch.enabled, isFalse);
  });

  testWidgets('restore behavior is explained without offering a fake toggle', (
    tester,
  ) async {
    final controller = _Controller()..publish(_session(requested: true));
    await _mount(tester, controller);
    await tester.tap(find.text('控制中心'));
    await tester.pump(const Duration(milliseconds: 120));
    await tester.tap(find.text('安全'));
    await tester.pump(const Duration(milliseconds: 120));
    expect(find.text('自动解锁被控端'), findsNothing);
    expect(find.text('双重验证'), findsNothing);
    expect(find.text('远程结束后，被控端自动锁屏'), findsNothing);

    final restore = find.text('结束后恢复原静音状态');
    expect(restore, findsOneWidget);
    expect(find.text('最后一个静音请求结束后，被控端会尝试恢复。此行为不可单独设置。'), findsOneWidget);
    final row = tester.widget<GestureDetector>(
      find.ancestor(of: restore, matching: find.byType(GestureDetector)).first,
    );
    expect(row.onTap, isNull);
  });
}
