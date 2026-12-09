import 'dart:convert';

import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:flutter_test/flutter_test.dart';

const _localId = 'local-device';

CoreSnapshot _desktopSnapshot(int count, {required bool accountOnly}) {
  final recentCount = accountOnly ? 0 : (count + 1) ~/ 2;
  return CoreSnapshot.fromJsonString(
    jsonEncode({
      'state_version': 7,
      'local': {'device_id': _localId, 'platform': 'windows'},
      'devices': [
        for (var i = 0; i < recentCount; i++)
          {
            'id': 'recent-$i',
            'display_name': 'Saved alias $i',
            'platform': 'windows',
            'lan': true,
            'lan_address': '192.168.1.21',
            'lan_port': 52888,
          },
      ],
      'account': {
        'signed_in': true,
        'devices': [
          {'device_id': '', 'name': 'Missing ID'},
          {'device_id': _localId, 'name': 'This device'},
          for (var i = 0; i < count; i++)
            {
              'device_id': i < recentCount ? 'recent-$i' : 'account-$i',
              'name': 'Account name $i',
              'platform': 'macos',
              'online': true,
            },
        ],
      },
    }),
  );
}

/// Prior desktop snapshot routing, using the fully materialized device list.
(String?, HomeSection) _referenceNavigation(
  FarlinkAppState state,
  CoreSnapshot snapshot, {
  required bool userNavigated,
}) {
  final devices = snapshot.unifiedDevices;
  var selection = state.selectedDeviceId;
  var section = state.section;
  if (selection == null && devices.isNotEmpty) {
    selection = devices.first.id;
    if (!userNavigated) section = HomeSection.deviceDetail;
  } else if (devices.isEmpty &&
      !userNavigated &&
      section == HomeSection.deviceDetail) {
    section = HomeSection.remoteAssist;
  }
  return (selection, section);
}

class _NoDeviceLookupSnapshot extends CoreSnapshot {
  @override
  String? get firstUnifiedDeviceId => throw StateError('Read first device');

  @override
  List<DeviceEntry> get unifiedDevices => throw StateError('Merged devices');
}

void main() {
  test('desktop snapshot routing matches full merge for all home sections', () {
    for (final count in [0, 1, 100, 1000]) {
      for (final accountOnly in [false, true]) {
        final snapshot = _desktopSnapshot(count, accountOnly: accountOnly);
        expect(snapshot.unifiedDevices, hasLength(count));
        for (final navigated in [false, true]) {
          for (final section in HomeSection.values) {
            for (final selected in <String?>[
              null,
              'recent-0',
              'saved-but-offline',
            ]) {
              final previous = FarlinkAppState(
                section: section,
                selectedDeviceId: selected,
              );
              final next = previous.withDesktopSnapshot(
                snapshot,
                userNavigated: navigated,
              );
              expect(
                (next.selectedDeviceId, next.section),
                _referenceNavigation(
                  previous,
                  snapshot,
                  userNavigated: navigated,
                ),
                reason:
                    'count=$count accountOnly=$accountOnly selected=$selected '
                    'manual=$navigated section=$section',
              );
              expect(next.snapshot, same(snapshot));
            }
          }
        }
      }
    }
  });

  test(
    'duplicate identities retain order; aliases and local-account filtering are unchanged',
    () {
      const snapshot = CoreSnapshot(
        local: LocalDeviceState(deviceId: _localId),
        devices: [
          DeviceEntry(
            id: 'z-first',
            displayName: 'Original',
            platform: 'windows',
          ),
          DeviceEntry(id: 'a-second', displayName: ''),
          DeviceEntry(
            id: 'z-first',
            displayName: 'Newest local alias',
            lan: true,
            endpoint: '192.168.0.1:52888',
          ),
        ],
        account: AccountState(
          devices: [
            AccountDeviceEntry(
              deviceId: _localId,
              name: 'Local',
              platform: 'linux',
              publicKey: '',
              online: true,
              lastSeen: 0,
            ),
            AccountDeviceEntry(
              deviceId: 'z-first',
              name: 'Account alias',
              platform: 'macos',
              publicKey: '',
              online: true,
              lastSeen: 0,
            ),
            AccountDeviceEntry(
              deviceId: 'a-second',
              name: 'Fallback alias',
              platform: 'windows',
              publicKey: '',
              online: false,
              lastSeen: 0,
            ),
            AccountDeviceEntry(
              deviceId: 'account-only',
              name: 'Cloud device',
              platform: 'linux',
              publicKey: '',
              online: false,
              lastSeen: 0,
            ),
            AccountDeviceEntry(
              deviceId: 'account-only',
              name: 'Later duplicate',
              platform: 'macos',
              publicKey: '',
              online: true,
              lastSeen: 0,
            ),
          ],
        ),
      );
      final devices = snapshot.unifiedDevices;
      expect(snapshot.firstUnifiedDeviceId, 'z-first');
      expect(devices.map((device) => device.id), [
        'z-first',
        'a-second',
        'account-only',
      ]);
      expect(devices.map((device) => device.displayName), [
        'Newest local alias',
        'Fallback alias',
        'Cloud device',
      ]);
      expect(devices.first.endpoint, '192.168.0.1:52888');
      expect(devices.first.online, isTrue);
      expect(devices.last.platform, 'linux');
      expect(devices.last.online, isTrue);
    },
  );

  test('a manually selected device needs no device lookup at all', () {
    final snapshot = _NoDeviceLookupSnapshot();
    final next = const FarlinkAppState(
      selectedDeviceId: 'selected',
      section: HomeSection.deviceDetail,
    ).withDesktopSnapshot(snapshot, userNavigated: true);
    expect(next.selectedDeviceId, 'selected');
    expect(next.section, HomeSection.deviceDetail);
    expect(next.snapshot, same(snapshot));
  });

  test('does not reinterpret a recent empty ID as an absent device', () {
    const snapshot = CoreSnapshot(
      devices: [DeviceEntry(id: '', displayName: 'Recent')],
    );
    expect(snapshot.firstUnifiedDeviceId, '');
    final next = const FarlinkAppState(
      section: HomeSection.remoteAssist,
    ).withDesktopSnapshot(snapshot, userNavigated: false);
    expect(next.selectedDeviceId, '');
    expect(next.section, HomeSection.deviceDetail);
  });
}
