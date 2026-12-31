import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/core/wireless_display.dart';
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_test/flutter_test.dart';

const _channel = MethodChannel('cn.farlink.app/native');
const _host = '123456789', _mobile = '987654321';
final _fromKey = 'a' * 64, _toKey = 'b' * 64;
Map<String, dynamic> _invite(int now, String nonce) => {
  'from': _host,
  'to': _mobile,
  'from_key': _fromKey,
  'to_key': _toKey,
  'nonce': nonce * 64,
  'time': now,
};

CoreSnapshot _snapshot(String platform, {String host = 'macos'}) =>
    CoreSnapshot(
      coreLoaded: true,
      local: LocalDeviceState(
        deviceId: _mobile,
        platform: platform,
        signalConnected: true,
        serverHost: 'signal.test',
        serverPort: 443,
      ),
      account: AccountState(
        signedIn: true,
        username: 'local-test',
        serverHost: 'signal.test',
        serverPort: 443,
        devices: [
          AccountDeviceEntry(
            deviceId: _host,
            platform: host,
            publicKey: _fromKey,
            name: 'Desktop',
            online: true,
            lastSeen: 0,
          ),
          AccountDeviceEntry(
            deviceId: _mobile,
            platform: platform,
            publicKey: _toKey,
            name: 'Mobile',
            online: true,
            lastSeen: 0,
          ),
        ],
      ),
    );

class _Controller extends FarlinkController {
  _Controller(String platform)
    : super(mobilePlatformForTesting: platform, persistLocalUiPrefs: false);
  void login(String platform, String host) =>
      state = state.copyWith(snapshot: _snapshot(platform, host: host));
  FarlinkAppState get current => state;
  bool trusted = true;
  @override
  Future<List<TrustedDeviceEntry>> loadMobileTrustedDevices() async => [
    if (trusted)
      TrustedDeviceEntry(
        publicKey: _fromKey,
        fingerprint: '',
        name: 'Desktop',
        deviceId: _host,
        source: 'account',
      ),
  ];
}

void main() {
  test('display requests are time-limited, device-bound and single-use', () {
    final inbox = DisplayInviteInbox();
    final s = _snapshot('android');
    final request = _invite(100, 'c');
    for (final change in [
      {'time': 69},
      {'time': 106},
      {'to': '111111111'},
      {'from_key': '0' * 64},
      {'to_key': '0' * 64},
      {'nonce': ''},
    ]) {
      expect(inbox.take({...request, ...change}, s, 100), isNull);
    }
    expect(inbox.take(request, s, 100), isNotNull);
    expect(inbox.take(request, s, 101), isNull);
  });
  test('the roster identifies both ends and pins the host platform', () {
    final invite = {..._invite(100, 'a'), 'platform': 'windows'};
    final inbox = DisplayInviteInbox();
    for (final host in ['linux', 'android', 'ios', 'unknown', '']) {
      expect(inbox.take(invite, _snapshot('android', host: host), 100), isNull);
    }
    expect(
      inbox.take(invite, _snapshot('windows', host: 'windows'), 100),
      isNull,
    );
    final windows = _snapshot('ios', host: 'windows');
    final accepted = inbox.take(invite, windows, 100)!;
    expect(accepted.eligible(_snapshot('ios'), 101), isFalse);
    expect(inbox.take(invite, windows, 101), isNull);
  });

  for (final (host, platform) in [
    ('macos', 'android'),
    ('macos', 'ios'),
    ('windows', 'android'),
    ('windows', 'ios'),
  ]) {
    testWidgets(
      '$platform on $host retires a display on host close and accepts the next invite',
      (tester) async {
        final messenger = tester.binding.defaultBinaryMessenger;
        final calls = <MethodCall>[];
        messenger.setMockMethodCallHandler(_channel, (call) async {
          calls.add(call);
          return switch (call.method) {
            'mobileStart' => {
              'host': 'signal.test',
              'port': 443,
              'device_name': 'Viewer',
            },
            'mobileCommand' => true,
            'mobileConnect' => 10,
            _ => null,
          };
        });
        tester.binding.handleAppLifecycleStateChanged(
          AppLifecycleState.resumed,
        );
        final ctrl = _Controller(platform);
        await tester.pump();
        ctrl.login(platform, host);
        Future<void> emit(String method, Map<String, dynamic> args) async {
          final data = _channel.codec.encodeMethodCall(
            MethodCall(method, args),
          );
          await messenger.handlePlatformMessage(_channel.name, data, null);
          await tester.pump();
        }

        Future<void> invite(String nonce) => emit(
          'mobileDisplayInvite',
          _invite(DateTime.now().millisecondsSinceEpoch ~/ 1000, nonce),
        );
        Iterable<MethodCall> of(String method) =>
            calls.where((c) => c.method == method);
        ctrl.trusted = false;
        await invite('0');
        expect(of('mobileConnect'), isEmpty);
        ctrl.trusted = true;
        tester.view.display.size = const Size(1440, 3200);
        addTearDown(tester.view.display.resetSize);
        for (var i = 1; i <= 2; ++i) {
          await invite('$i');
          expect(of('mobileConnect'), hasLength(i));
          expect(
            of('mobileConnect').last.arguments,
            containsPair('accountTrustOnly', true),
          );
          expect(
            of('mobileConnect').last.arguments,
            containsPair('password', ''),
          );
          expect(ctrl.current.preparingDisplay, isTrue);
          Future<void> session(Map<String, dynamic> fields) =>
              emit('mobileSession', {'attempt': i, ...fields});
          final commands = of('mobileCommand');
          final creates = commands.where(
            (c) => c.arguments['action'] == 'virtualDisplay',
          );
          await session({
            'status': 'connected',
            'platform': host == 'windows' ? 'macos' : 'windows',
            'panel_refresh_hz': 144,
            'targetFps': 30,
            'can_create_virtual_display': true,
          });
          expect(creates, hasLength(i - 1));
          await session({
            'platform': host,
            'can_create_virtual_display': false,
          });
          expect(creates, hasLength(i - 1));
          await session({
            'can_create_virtual_display': true,
            'virtual_display_limit': 4,
            if (i == 2) 'supports_native_virtual_mode': true,
          });
          expect(creates, hasLength(i));
          expect(creates.last.arguments['create'], isTrue);
          if (i == 1) {
            expect(creates.last.arguments.containsKey('mode'), isFalse);
          } else {
            expect(creates.last.arguments['mode'], [3200, 1440, 120]);
          }
          expect(commands.last.arguments['action'], 'virtualDisplay');
          await session({
            'owned_virtual_keys': ['restored'],
          });
          expect(commands.last.arguments['action'], 'virtualDisplay');
          await session({
            'created_virtual_key': 'new',
            'owned_virtual_keys': ['restored', 'new'],
          });
          // Neither a matching physical source nor an out-of-range slot
          // may substitute for the new, owned mobile display.
          await session({
            'display_sources': [
              {'display_id': 0, 'is_virtual': false, 'display_key': 'new'},
              {'display_id': 8, 'is_virtual': true, 'display_key': 'new'},
            ],
          });
          expect(commands.last.arguments['action'], 'virtualDisplay');
          expect(ctrl.current.preparingDisplay, isTrue);
          await session({
            'display_sources': [
              {'display_id': 1, 'is_virtual': true, 'display_key': 'restored'},
              {'display_id': 7, 'is_virtual': true, 'display_key': 'new'},
            ],
          });
          expect(commands.last.arguments['action'], 'display');
          expect(commands.last.arguments['index'], 7);
          expect(commands.last.arguments['display_key'], 'new');
          expect(ctrl.current.preparingDisplay, isTrue);
          await session({'selectedDisplay': 7, 'width': 1920, 'height': 1080});
          expect(ctrl.current.preparingDisplay, isTrue);
          await session({'frame_display': 0, 'width': 1920, 'height': 1080});
          expect(ctrl.current.preparingDisplay, isTrue);
          await session({'frame_display': 7, 'width': 1920, 'height': 1080});
          expect(ctrl.current.preparingDisplay, isFalse);
          await emit('mobileSession', {'attempt': i - 1, 'status': 'closed'});
          expect(ctrl.current.activeSessionId, _host);
          await session({'status': i == 1 ? 'closed' : 'disconnected'});
          expect(ctrl.current.activeSessionId, isNull);
          expect(of('mobileDisconnect'), hasLength(i));
          await invite('$i');
          expect(of('mobileConnect'), hasLength(i));
        }
        // A rejected create must close the attempt even when a physical
        // display already has a frame. It must never switch to that screen.
        await invite('3');
        await emit('mobileSession', {
          'attempt': 3,
          'status': 'connected',
          'platform': host,
          'can_create_virtual_display': true,
          'display_sources': [
            {'display_id': 0, 'is_virtual': false, 'display_key': 'primary'},
          ],
          'width': 1920,
          'height': 1080,
        });
        expect(ctrl.current.preparingDisplay, isTrue);
        await emit('mobileSession', {
          'attempt': 3,
          'virtual_display_error': 'virtual_rejected',
        });
        expect(ctrl.current.activeSessionId, isNull);
        expect(of('mobileDisconnect'), hasLength(3));
        expect(
          of('mobileCommand').where((c) => c.arguments['action'] == 'display'),
          hasLength(2),
        );
        ctrl.dispose();
        await tester.pump();
        messenger.setMockMethodCallHandler(_channel, null);
      },
    );
  }
}
