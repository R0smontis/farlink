import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/core/signaling_binding.dart';
import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/split_home/settings_page.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

const ready = CoreSnapshot(coreLoaded: true, canBindSignalingServer: true);

class RecordingController extends FarlinkController {
  RecordingController([CoreSnapshot initial = ready])
    : super(autoStartCore: false) {
    use(initial);
  }
  final calls = <Map<String, dynamic>>[];
  bool accept = true;
  void use(CoreSnapshot snapshot) =>
      state = FarlinkAppState(snapshot: snapshot, settingsTab: 3);
  @override
  Future<bool> updateSettings(Map<String, dynamic> patch) async {
    calls.add(patch);
    return accept;
  }
}

Future<void> openSettings(WidgetTester tester, RecordingController ctrl) async {
  tester.view.physicalSize = const Size(960, 760);
  tester.view.devicePixelRatio = 1;
  addTearDown(tester.view.reset);
  await tester.pumpWidget(
    ProviderScope(
      overrides: [farlinkControllerProvider.overrideWith((_) => ctrl)],
      child: ShadApp(
        theme: buildFarlinkTheme(Brightness.light),
        home: const SettingsPage(initialTab: 3),
      ),
    ),
  );
  await tester.pumpAndSettle();
}

void main() {
  test(
    'keeps exact TLS target, path casing, IPv6 brackets and default port',
    () {
      for (final pair in {
        'wss://Signal.Example.org': 'wss://signal.example.org:443',
        'wss://lan:443/': 'wss://lan:443',
        'wss://192.168.1.9:9092': 'wss://192.168.1.9:9092',
        'wss://localhost:1/a~b/C_2-/': 'wss://localhost:1/a~b/C_2-/',
        'wss://[2001:DB8::1]:65535/Proxy/rtc':
            'wss://[2001:db8::1]:65535/Proxy/rtc',
        'wss://[::ffff:192.0.2.2]': 'wss://[::ffff:192.0.2.2]:443',
      }.entries) {
        final parsed = SignalingBinding.tryParse(pair.key)!;
        expect(parsed.displayUrl, pair.value);
        expect(
          SignalingBinding.tryParse(parsed.displayUrl)!.serverHost,
          parsed.serverHost,
        );
      }
    },
  );
  test('rejects ambiguous, out-of-range and credential-bearing links', () {
    for (final text in [
      '',
      'https://host',
      'ws://host',
      'host',
      'wss:///path',
      'wss://login@host',
      'wss://@host',
      'wss://host?x=secret',
      'wss://host?',
      'wss://host/path#',
      'wss://host/%2f',
      r'wss://host\remote',
      'wss://host/a//b',
      'wss://host/./b',
      'wss://host/a/../b',
      'wss://host/abc\nb',
      'wss://host/\u202Eabc',
      'wss://a..b',
      'wss://a.',
      'wss://a-.b',
      'wss://a_b',
      'wss://127.1',
      'wss://127.0.0.01',
      'wss://256.0.0.1',
      'wss://127',
      'wss://[1::2::3]',
      'wss://[fe80::1%25en0]',
      'wss://2001:db8::1',
      'wss://host:',
      'wss://host:65536',
      'wss://host:0',
      'wss://host:+443',
      'wss://${'a' * 64}',
      'wss://x/${'a' * 254}',
      ' ' * 513,
    ]) {
      expect(SignalingBinding.tryParse(text), isNull, reason: text);
    }
    expect(SignalingBinding.tryParse('wss://x/${'a' * 253}'), isNotNull);
  });
  test(
    'old native cores do not accidentally advertise the guarded operation',
    () {
      expect(CoreSnapshot.fromJsonString('{}').canBindSignalingServer, isFalse);
      expect(
        CoreSnapshot.fromJsonString('{"can_bind_signaling_server":true}')
            .canBindSignalingServer,
        isTrue,
      );
    },
  );
  test(
    'guarded operation never overwrites a prior endpoint, account or session',
    () async {
      final target = SignalingBinding.tryParse('wss://host:443')!;
      for (final snapshot in [
        const CoreSnapshot(),
        const CoreSnapshot(
          canBindSignalingServer: true,
          local: LocalDeviceState(platform: 'android'),
        ),
        const CoreSnapshot(
          canBindSignalingServer: true,
          local: LocalDeviceState(platform: 'ios'),
        ),
        const CoreSnapshot(
          canBindSignalingServer: true,
          account: AccountState(signedIn: true),
        ),
        const CoreSnapshot(
          canBindSignalingServer: true,
          account: AccountState(busy: true),
        ),
        const CoreSnapshot(
          canBindSignalingServer: true,
          account: AccountState(totpRequired: true),
        ),
        const CoreSnapshot(
          canBindSignalingServer: true,
          local: LocalDeviceState(serverHost: 'previous'),
        ),
        const CoreSnapshot(
          canBindSignalingServer: true,
          sessions: [
            RemoteSessionState(remoteId: 'id', displayName: 'connecting'),
          ],
        ),
      ]) {
        final ctrl = RecordingController(snapshot);
        expect(await ctrl.bindSignalingServer(target), isFalse);
        expect(ctrl.calls, isEmpty);
        ctrl.dispose();
      }
      final same = RecordingController(
        const CoreSnapshot(
          canBindSignalingServer: true,
          local: LocalDeviceState(
            selfHosted: true,
            serverHost: 'host',
            serverPort: 443,
          ),
        ),
      );
      expect(await same.bindSignalingServer(target), isTrue);
      expect(same.calls, isEmpty);
      same.dispose();
    },
  );
  testWidgets(
    'network settings: paste, preview, cancel, then explicitly bind',
    (tester) async {
      final ctrl = RecordingController();
      await openSettings(tester, ctrl);
      Future<void> paste() async {
        await tester.tap(find.text('粘贴绑定地址'));
        await tester.pumpAndSettle();
        await tester.enterText(find.byType(EditableText), 'wss://user@host');
        await tester.pumpAndSettle();
        expect(
          tester
              .widget<ShadButton>(find.widgetWithText(ShadButton, '确认绑定'))
              .onPressed,
          isNull,
        );
        await tester.enterText(
          find.byType(EditableText),
          'wss://Host:9443/signal',
        );
        await tester.pumpAndSettle();
        expect(find.text('wss://host:9443/signal'), findsOneWidget);
        expect(ctrl.calls, isEmpty);
      }

      await paste();
      await tester.tap(find.text('取消'));
      await tester.pumpAndSettle();
      expect(ctrl.calls, isEmpty);
      await paste();
      await tester.tap(find.text('确认绑定'));
      await tester.pumpAndSettle();
      expect(ctrl.calls, [
        {
          'bind_signaling_server': {'host': 'host/signal', 'port': 9443},
        },
      ]);
      expect(find.text('host/signal'), findsOneWidget);
    },
  );
  testWidgets('rechecks state when a session starts during preview', (
    tester,
  ) async {
    final ctrl = RecordingController();
    await openSettings(tester, ctrl);
    await tester.tap(find.text('粘贴绑定地址'));
    await tester.pumpAndSettle();
    await tester.enterText(find.byType(EditableText), 'wss://server:443');
    ctrl.use(
      const CoreSnapshot(
        canBindSignalingServer: true,
        sessions: [
          RemoteSessionState(remoteId: 'peer', displayName: 'incoming'),
        ],
      ),
    );
    await tester.pumpAndSettle();
    await tester.tap(find.text('确认绑定'));
    await tester.pumpAndSettle();
    expect(ctrl.calls, isEmpty);
    expect(find.text('保存服务器设置'), findsNothing);
  });
  testWidgets(
    'unsupported core keeps manual save and lets user turn off self hosting',
    (tester) async {
      final ctrl = RecordingController(
        const CoreSnapshot(
          local: LocalDeviceState(
            selfHosted: true,
            serverHost: 'old/manual',
            serverPort: 9092,
          ),
        ),
      );
      await openSettings(tester, ctrl);
      expect(find.text('粘贴绑定地址'), findsNothing);
      await tester.tap(find.byType(ShadSwitch));
      await tester.pumpAndSettle();
      expect(ctrl.calls, isEmpty);
      await tester.tap(find.text('保存服务器设置'));
      await tester.pumpAndSettle();
      expect(ctrl.calls, [
        {
          'self_hosted': false,
          'server_host': 'old/manual',
          'server_port': 9092,
        },
      ]);
    },
  );
}
