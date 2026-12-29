import 'dart:collection';

import 'package:flutter_riverpod/flutter_riverpod.dart';

import '../../core/farlink_controller.dart';
import '../../core/farlink_models.dart';

/// Scoped device list for "All Devices" (computers + mobile devices).
/// When signed into an account, strictly scopes to same-account devices so
/// foreign ID/IP recent connections never pollute "我的设备" / "全部设备".
final allDevicesListProvider = Provider.autoDispose<List<DeviceEntry>>((ref) {
  ref.watch(
    farlinkControllerProvider.select(
      (state) => _DeviceSources(
        state.snapshot.local.deviceId,
        state.snapshot.account.signedIn,
        state.snapshot.devices,
        state.snapshot.account.devices,
      ),
    ),
  );
  final snapshot = ref.read(farlinkControllerProvider).snapshot;
  final unified = snapshot.unifiedDevices;
  if (snapshot.account.signedIn) {
    return UnmodifiableListView(
      unified.where((d) => d.fromAccount).toList(growable: false),
    );
  }
  return UnmodifiableListView(unified);
});

/// Controllable home device list ("我的设备" / mobile "可控设备").
/// Strictly hides Android/iOS mobile devices (shown only in All Devices) and
/// scopes to same-account devices when signed in.
final homeDeviceListProvider = Provider.autoDispose<List<DeviceEntry>>((ref) {
  final scoped = ref.watch(allDevicesListProvider);
  return UnmodifiableListView(
    scoped
        .where((d) => d.platform != 'android' && d.platform != 'ios')
        .toList(growable: false),
  );
});

final homeSelectedDeviceProvider = Provider.autoDispose<DeviceEntry?>((ref) {
  final selectedId = ref.watch(
    farlinkControllerProvider.select((state) => state.selectedDeviceId),
  );
  final devices = ref.watch(homeDeviceListProvider);
  if (selectedId != null) {
    for (final device in devices) {
      if (device.id == selectedId) return device;
    }
  }
  return devices.firstOrNull;
});

// Snapshots are immutable by convention and normally contain fresh objects.
// Compare fields before invoking the merge; keep source order significant.
class _DeviceSources {
  const _DeviceSources(this.localId, this.signedIn, this.recent, this.account);

  final String localId;
  final bool signedIn;
  final List<DeviceEntry> recent;
  final List<AccountDeviceEntry> account;

  @override
  bool operator ==(Object other) =>
      other is _DeviceSources &&
      localId == other.localId &&
      signedIn == other.signedIn &&
      _sameEntries(recent, other.recent, _sameRecent) &&
      _sameEntries(account, other.account, _sameAccount);

  @override
  int get hashCode =>
      Object.hash(localId, signedIn, recent.length, account.length);
}

bool _sameEntries<T>(List<T> a, List<T> b, bool Function(T, T) same) {
  if (identical(a, b)) return true;
  if (a.length != b.length) return false;
  for (var i = 0; i < a.length; i++) {
    if (!identical(a[i], b[i]) && !same(a[i], b[i])) return false;
  }
  return true;
}

bool _sameRecent(DeviceEntry a, DeviceEntry b) =>
    a.id == b.id &&
    a.displayName == b.displayName &&
    a.hostName == b.hostName &&
    a.lan == b.lan &&
    a.endpoint == b.endpoint &&
    a.lanAddress == b.lanAddress &&
    a.lanPort == b.lanPort &&
    a.lanDeviceId == b.lanDeviceId &&
    a.online == b.online &&
    a.presenceKnown == b.presenceKnown &&
    a.connected == b.connected &&
    a.platform == b.platform &&
    a.deviceInfoJson == b.deviceInfoJson &&
    a.wakeMac == b.wakeMac &&
    a.hasSavedPassword == b.hasSavedPassword &&
    a.autoPaired == b.autoPaired &&
    a.thumbnailPath == b.thumbnailPath &&
    a.thumbnailVersion == b.thumbnailVersion &&
    a.fromAccount == b.fromAccount &&
    a.preferredConnectionMode == b.preferredConnectionMode &&
    a.preferredLanAddress == b.preferredLanAddress &&
    a.preferredLanPort == b.preferredLanPort &&
    a.preferredQualityPreset == b.preferredQualityPreset &&
    a.preferredFps == b.preferredFps;

// The merge never uses account last-seen timestamps or public keys.
bool _sameAccount(AccountDeviceEntry a, AccountDeviceEntry b) =>
    a.deviceId == b.deviceId &&
    a.name == b.name &&
    a.alias == b.alias &&
    a.hostName == b.hostName &&
    a.wakeMac == b.wakeMac &&
    a.platform == b.platform &&
    a.deviceInfoJson == b.deviceInfoJson &&
    a.online == b.online &&
    a.presenceKnown == b.presenceKnown &&
    a.preferredConnectionMode == b.preferredConnectionMode &&
    a.preferredLanAddress == b.preferredLanAddress &&
    a.preferredLanPort == b.preferredLanPort &&
    a.preferredQualityPreset == b.preferredQualityPreset &&
    a.preferredFps == b.preferredFps;
