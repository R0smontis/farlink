import 'dart:collection';

import 'package:flutter_riverpod/flutter_riverpod.dart';

import '../../core/farlink_controller.dart';
import '../../core/farlink_models.dart';

/// Share the canonical merge across mounted home views. Polls that only change
/// the snapshot version or session statistics never materialize a device list.
final homeDeviceListProvider = Provider.autoDispose<List<DeviceEntry>>((ref) {
  ref.watch(
    farlinkControllerProvider.select(
      (state) => _DeviceSources(
        state.snapshot.local.deviceId,
        state.snapshot.devices,
        state.snapshot.account.devices,
      ),
    ),
  );
  return UnmodifiableListView(
    ref.read(farlinkControllerProvider).snapshot.unifiedDevices,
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
  const _DeviceSources(this.localId, this.recent, this.account);

  final String localId;
  final List<DeviceEntry> recent;
  final List<AccountDeviceEntry> account;

  @override
  bool operator ==(Object other) =>
      other is _DeviceSources &&
      localId == other.localId &&
      _sameEntries(recent, other.recent, _sameRecent) &&
      _sameEntries(account, other.account, _sameAccount);

  @override
  int get hashCode => Object.hash(localId, recent.length, account.length);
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
    a.wakeMac == b.wakeMac &&
    a.hasSavedPassword == b.hasSavedPassword &&
    a.autoPaired == b.autoPaired &&
    a.thumbnailPath == b.thumbnailPath &&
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
    a.platform == b.platform &&
    a.online == b.online &&
    a.presenceKnown == b.presenceKnown &&
    a.preferredConnectionMode == b.preferredConnectionMode &&
    a.preferredLanAddress == b.preferredLanAddress &&
    a.preferredLanPort == b.preferredLanPort &&
    a.preferredQualityPreset == b.preferredQualityPreset &&
    a.preferredFps == b.preferredFps;
