import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/core/wireless_display.dart';
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_test/flutter_test.dart';

const _channel = MethodChannel('cn.farlink.app/native');
const _mac = '123456789', _mobile = '987654321';
final _fromKey = 'a' * 64, _toKey = 'b' * 64;
Map<String, dynamic> _invite(int now, String nonce) => {
  'from': _mac,
  'to': _mobile,
  'from_key': _fromKey,
  'to_key': _toKey,
  'nonce': nonce * 64,
  'time': now,
};

CoreSnapshot _snapshot(String platform) => CoreSnapshot(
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
        deviceId: _mac,
        platform: 'macos',
        publicKey: _fromKey,
        name: 'Mac',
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
  void login(String platform) =>
      state = state.copyWith(snapshot: _snapshot(platform));
  FarlinkAppState get current => state;
  bool trusted = true;
  @override
  Future<List<TrustedDeviceEntry>> loadMobileTrustedDevices() async => [
    if (trusted)
      TrustedDeviceEntry(
        publicKey: _fromKey,
        fingerprint: '',
        name: 'Mac',
        deviceId: _mac,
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
  for (final platform in ['android', 'ios']) {
    testWidgets(
      '$platform retires a display on host close and accepts the next invite',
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
        ctrl.login(platform);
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
          await session({
            'status': 'connected',
            'platform': 'macos',
            'can_create_virtual_display': true,
          });
          final commands = of('mobileCommand');
          expect(commands.last.arguments['action'], 'virtualDisplay');
          await session({
            'owned_virtual_keys': ['restored'],
          });
          expect(commands.last.arguments['action'], 'virtualDisplay');
          await session({
            'created_virtual_key': 'new',
            'owned_virtual_keys': ['restored', 'new'],
          });
          await session({
            'display_sources': [
              {'display_id': 1, 'is_virtual': true, 'display_key': 'restored'},
              {'display_id': 7, 'is_virtual': true, 'display_key': 'new'},
            ],
          });
          expect(commands.last.arguments['action'], 'display');
          expect(commands.last.arguments['index'], 7);
          expect(ctrl.current.preparingDisplay, isTrue);
          await session({'selectedDisplay': 7, 'width': 1920, 'height': 1080});
          expect(ctrl.current.preparingDisplay, isFalse);
          await emit('mobileSession', {'attempt': i - 1, 'status': 'closed'});
          expect(ctrl.current.activeSessionId, _mac);
          await session({'status': i == 1 ? 'closed' : 'disconnected'});
          expect(ctrl.current.activeSessionId, isNull);
          expect(of('mobileDisconnect'), hasLength(i));
          await invite('$i');
          expect(of('mobileConnect'), hasLength(i));
        }
        ctrl.dispose();
        await tester.pump();
        messenger.setMockMethodCallHandler(_channel, null);
      },
    );
  }
}
