import 'dart:math';

import 'farlink_models.dart';

class ControlViewer {
  const ControlViewer({
    required this.handle,
    required this.deviceId,
    required this.watchOnly,
    required this.pending,
    required this.elapsedSeconds,
    required this.canDisconnect,
  });
  final String handle;
  final String deviceId;
  final bool watchOnly;
  final bool pending;
  final int elapsedSeconds;
  final bool canDisconnect;
}

/// An in-memory observation of one host on the current account. The account
/// list is the only source of display names and platforms. No session tokens,
/// host addresses or raw peer labels are read from the activity channel.
class ControlActivity {
  ControlActivity._(
    this.host,
    this.hostKey,
    this.local,
    this.localKey,
    this.canManage,
    this.viewers,
  );
  final String host, hostKey, local, localKey;
  final bool canManage;
  final List<ControlViewer> viewers;
  final _age = Stopwatch()..start();
  static const ttl = Duration(seconds: 16);
  static final _deviceId = RegExp(r'^[0-9]{9}$');
  static final _key = RegExp(r'^[0-9a-f]{64}$');

  int elapsed(ControlViewer viewer) =>
      viewer.elapsedSeconds + _age.elapsed.inSeconds;
  bool matches(CoreSnapshot state) =>
      _age.elapsed < ttl &&
      state.local.signalConnected &&
      state.account.signedIn &&
      state.appLock?.locked != true &&
      state.local.deviceId == local &&
      // The desktop stores the custom endpoint even while using the
      // default server. Account snapshots always use the active endpoint.
      (!state.local.selfHosted ||
          (state.local.serverHost == state.account.serverHost &&
              state.local.serverPort == state.account.serverPort)) &&
      state.account.devices.any(
        (d) => d.deviceId == local && d.publicKey == localKey,
      ) &&
      state.account.devices.any(
        (d) =>
            d.deviceId == host &&
            d.publicKey == hostKey &&
            (!d.presenceKnown || d.online),
      );

  static ControlActivity? parse(
    Map<String, dynamic> value,
    CoreSnapshot state,
  ) {
    if (value['type'] != 'account_control_activity') return null;
    final host = value['host_id'], to = value['to'];
    final hostKey = value['host_key'], localKey = value['to_key'];
    final rows = value['sessions'];
    if (host is! String ||
        to is! String ||
        host == to ||
        !_deviceId.hasMatch(host) ||
        !_deviceId.hasMatch(to) ||
        hostKey is! String ||
        localKey is! String ||
        !_key.hasMatch(hostKey) ||
        !_key.hasMatch(localKey) ||
        hostKey == localKey ||
        rows is! List ||
        rows.length > 32) {
      return null;
    }
    final viewers = <ControlViewer>[];
    final seen = <String>{};
    for (final row in rows) {
      if (row is! Map) return null;
      final handle = row['handle'],
          id = row['device_id'],
          elapsed = row['elapsed_seconds'];
      if (handle is! String ||
          !_key.hasMatch(handle) ||
          !seen.add(handle) ||
          id is! String ||
          id == host ||
          (id.isNotEmpty && !_deviceId.hasMatch(id)) ||
          elapsed is! int ||
          elapsed < 0 ||
          elapsed > 315360000 ||
          row['watch_only'] is! bool) {
        return null;
      }
      viewers.add(
        ControlViewer(
          handle: handle,
          deviceId: id,
          watchOnly: row['watch_only'] == true,
          pending: row['pending'] == true,
          elapsedSeconds: elapsed,
          canDisconnect: row['can_disconnect'] == true,
        ),
      );
    }
    final report = ControlActivity._(
      host,
      hostKey,
      to,
      localKey,
      value['can_manage'] == true,
      List.unmodifiable(viewers),
    );
    return report.matches(state) ? report : null;
  }

  Set<String> get controlHandles => {
    for (final viewer in viewers)
      if (viewer.deviceId != local && !viewer.watchOnly && !viewer.pending)
        viewer.handle,
  };

  bool get canTakeOver => covers(this, controlHandles);

  String? get pendingHandle => viewers
      .where((v) => v.deviceId == local && v.pending && !v.watchOnly)
      .firstOrNull
      ?.handle;

  bool sameAudience(ControlActivity other) =>
      host == other.host &&
      hostKey == other.hostKey &&
      local == other.local &&
      localKey == other.localKey;

  /// Don't let a dialog for an old connection close a replacement.
  bool covers(ControlActivity previous, Set<String> handles) =>
      canManage &&
      previous.canManage &&
      sameAudience(previous) &&
      handles.isNotEmpty &&
      handles.every(
        (id) => previous.viewers.any(
          (old) =>
              old.handle == id &&
              old.canDisconnect &&
              old.deviceId != local &&
              viewers.any(
                (v) =>
                    v.handle == id &&
                    v.deviceId == old.deviceId &&
                    v.watchOnly == old.watchOnly &&
                    !v.pending &&
                    v.canDisconnect,
              ),
        ),
      );

  Map<String, dynamic> disconnectRequest(
    Set<String> handles, {
    String? takeover,
  }) {
    final rng = Random.secure();
    return {
      'from': local,
      'to': host,
      'to_key': hostKey,
      'nonce': List.generate(
        32,
        (_) => rng.nextInt(256).toRadixString(16).padLeft(2, '0'),
      ).join(),
      'handles': handles.toList()..sort(),
      if (takeover != null) 'takeover': takeover,
    };
  }
}
