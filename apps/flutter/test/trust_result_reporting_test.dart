import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:flutter_test/flutter_test.dart';

class _Controller extends FarlinkController {
  _Controller(this.returnedCode) : super(autoStartCore: false) {
    state = const FarlinkAppState(
      snapshot: CoreSnapshot(
        coreLoaded: true,
        local: LocalDeviceState(trustedDevicesOnly: true),
        trustedDevices: [
          TrustedDeviceEntry(
            publicKey: 'fixture-tag',
            fingerprint: '',
            name: 'Fixture',
            deviceId: 'fixture',
            source: 'manual',
          ),
        ],
      ),
    );
  }

  final int? returnedCode;
  final recordedPreferences = <bool>[];
  int recordedRemovals = 0;

  FarlinkAppState get current => state;

  @override
  int? sendLocalTrustRemoval(String publicKey) {
    recordedRemovals++;
    return returnedCode;
  }

  @override
  int? saveTrustedOnlyPreference(bool enabled) {
    recordedPreferences.add(enabled);
    return returnedCode;
  }
}

void main() {
  test('disconnected bridge does not announce local trust changes', () {
    final controller = _Controller(null);
    addTearDown(controller.dispose);

    controller.setTrustedOnly(false);
    expect(controller.current.latestToast?.isError, isTrue);
    expect(controller.current.latestToast?.title, '未能保存本机受信任设备设置');

    controller.removeTrustedDevice('fixture-tag');
    expect(controller.current.latestToast?.isError, isTrue);
    expect(controller.current.latestToast?.title, '未能确认是否已移除本机信任记录');

    expect(controller.current.snapshot.local.trustedDevicesOnly, isTrue);
    expect(controller.current.snapshot.trustedDevices, hasLength(1));
    expect(controller.recordedPreferences, [false]);
    expect(controller.recordedRemovals, 1);
  });

  test('native errors are not success, and do not assert removal failed', () {
    final controller = _Controller(-1);
    addTearDown(controller.dispose);

    controller.setTrustedOnly(true);
    expect(controller.current.latestToast?.isError, isTrue);
    expect(controller.current.latestToast?.title, '未能保存本机受信任设备设置');
    controller.removeTrustedDevice('fixture-tag');
    expect(controller.current.latestToast?.isError, isTrue);
    expect(controller.current.latestToast?.title, '未能确认是否已移除本机信任记录');
  });

  test('zero confirms only the local preference or trust record', () {
    final controller = _Controller(0);
    addTearDown(controller.dispose);

    controller.setTrustedOnly(false);
    expect(controller.current.latestToast?.isError, isFalse);
    expect(controller.current.latestToast?.title, '已保存本机受信任设备设置');
    controller.removeTrustedDevice('fixture-tag');
    expect(controller.current.latestToast?.isError, isFalse);
    expect(controller.current.latestToast?.title, '已移除本机信任记录');

    expect(controller.current.snapshot.local.trustedDevicesOnly, isTrue);
    expect(controller.current.snapshot.trustedDevices, hasLength(1));
    expect(controller.recordedPreferences, [false]);
    expect(controller.recordedRemovals, 1);
  });
}
