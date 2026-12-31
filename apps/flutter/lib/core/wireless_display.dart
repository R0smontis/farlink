// SPDX-License-Identifier: GPL-3.0-only
import 'farlink_models.dart';
import 'session_displays.dart';

/// Verified at the identity socket. A matching roster and a fresh trust-mesh
/// read are still required before the mobile viewer may connect to the host.
class DisplayInvite {
  const DisplayInvite._(
    this.from,
    this.to,
    this.fromKey,
    this.toKey,
    this.nonce,
    this.issued,
    this._hostPlatform,
  );
  final String from, to, fromKey, toKey, nonce;
  final int issued;
  final String? _hostPlatform;

  static final _id = RegExp(r'^[0-9]{9}$');
  static final _hex = RegExp(r'^[0-9a-f]{64}$');

  static DisplayInvite? parse(
    Map<String, dynamic> value, {
    AccountState? account,
  }) {
    if (value case {
      'from': final String from,
      'to': final String to,
      'from_key': final String fromKey,
      'to_key': final String toKey,
      'nonce': final String nonce,
      'time': final int issued,
    }) {
      if (_id.hasMatch(from) &&
          _id.hasMatch(to) &&
          from != to &&
          fromKey != toKey &&
          _hex.hasMatch(fromKey) &&
          _hex.hasMatch(toKey) &&
          _hex.hasMatch(nonce)) {
        // Bind to the account roster, never a platform supplied in the push.
        final host = account?.devices
            .where((d) => d.deviceId == from && d.publicKey == fromKey)
            .firstOrNull;
        if (account != null && host == null) return null;
        return DisplayInvite._(
          from,
          to,
          fromKey,
          toKey,
          nonce,
          issued,
          host?.platform,
        );
      }
    }
    return null;
  }

  bool eligible(CoreSnapshot snapshot, int now) {
    final local = snapshot.local;
    final account = snapshot.account;
    return snapshot.coreLoaded &&
        local.signalConnected &&
        local.deviceId == to &&
        account.signedIn &&
        local.serverHost.isNotEmpty &&
        local.serverHost == account.serverHost &&
        local.serverPort == account.serverPort &&
        issued >= now - 30 &&
        issued <= now + 5 &&
        account.devices.any(
          (d) =>
              d.deviceId == to &&
              d.publicKey == toKey &&
              (d.platform == 'ios' || d.platform == 'android'),
        ) &&
        account.devices.any(
          (d) =>
              d.deviceId == from &&
              d.publicKey == fromKey &&
              _matchesHost(d.platform),
        );
  }

  bool _matchesHost(String platform) =>
      (platform == 'macos' || platform == 'windows') &&
      (_hostPlatform == null || platform == _hostPlatform);

  bool trustedBy(List<TrustedDeviceEntry> peers) => peers.any(
    (d) =>
        d.source == 'account' && d.deviceId == from && d.publicKey == fromKey,
  );
}

/// A signal reconnect or a repeated account-device push must not reopen a
/// session that was just dismissed. Never evict an unexpired nonce to make room.
class DisplayInviteInbox {
  final _seen = <String, int>{};

  DisplayInvite? take(
    Map<String, dynamic> value,
    CoreSnapshot snapshot,
    int now,
  ) {
    final invite = DisplayInvite.parse(value, account: snapshot.account);
    if (invite == null || !invite.eligible(snapshot, now)) return null;
    _seen.removeWhere((_, expires) => expires < now);
    if (_seen.containsKey(invite.nonce) || _seen.length >= 64) return null;
    _seen[invite.nonce] = invite.issued + 30;
    return invite;
  }
}

sealed class DisplayStep {
  const DisplayStep();
}

class DisplayCommand extends DisplayStep {
  const DisplayCommand(this.action, this.args);
  final String action;
  final Map<String, dynamic> args;
}

class DisplayFailed extends DisplayStep {
  const DisplayFailed(this.message);
  final String message;
}

class DisplayReady extends DisplayStep {
  const DisplayReady();
}

/// Capabilities, the creation acknowledgement and the refreshed display list
/// can be delivered in any order. A restored lease is never a creation result.
class DisplayStartup {
  DisplayStartup(this.attempt, this.invite);
  final int attempt;
  final DisplayInvite invite;
  bool _creating = false;
  String? _createdKey;
  int? _switchingTo;
  int? _panelRefreshHz;
  bool _done = false;

  DisplayStep? advance(
    RemoteSessionState session,
    Map<String, dynamic> event, {
    SessionDisplaySize? panel,
    double? viewRefreshHz,
  }) {
    if (_done ||
        session.remoteId != invite.from ||
        event['attempt'] != attempt) {
      return null;
    }
    // Connection and mode-list events are independent deltas. Keep the
    // panel capability for this invitation only, even if the first event
    // precedes the host platform. Video FPS is a separate encoder setting.
    final refresh = event['panel_refresh_hz'];
    if (refresh is int && refresh >= 30 && refresh <= 1000) {
      _panelRefreshHz = refresh;
    }
    if (session.status == 'closed' ||
        session.status == 'failed' ||
        session.status == 'disconnected') {
      return const DisplayFailed('无线副屏连接已结束');
    }
    if (session.watchOnly || session.viewOnlyLocked) {
      return const DisplayFailed('观看模式下无法创建副屏');
    }
    if (!session.isConnected || !invite._matchesHost(session.platform)) {
      return null;
    }
    final displays = session.displays;
    if (!_creating) {
      if (!displays.canCreateMoreVirtual || displays.virtualPending) {
        return null;
      }
      _creating = true;
      final mode = panel == null
          ? null
          : displays.panelMode(
              panel.width,
              panel.height,
              session.targetFps,
              session.platform,
              panelHz: _panelRefreshHz ??
                  (viewRefreshHz != null && viewRefreshHz.isFinite && viewRefreshHz >= 30
                      ? viewRefreshHz.round() : null),
            );
      return DisplayCommand('virtualDisplay', {
        'create': true,
        if (mode != null) 'mode': mode.values,
      });
    }
    if (displays.virtualError.isNotEmpty) {
      return const DisplayFailed('远端电脑未能创建虚拟屏幕，请检查显示设置和系统权限');
    }
    final key = event['created_virtual_key'];
    if (key is String &&
        key.isNotEmpty &&
        displays.ownedVirtualKeys.contains(key)) {
      _createdKey ??= key;
    }
    final created = _createdKey;
    if (created == null) return null;
    if (!displays.ownedVirtualKeys.contains(created)) {
      return const DisplayFailed('虚拟屏幕已移除');
    }
    final source = displays.sources
        .where(
          (s) =>
              s.isVirtual != false &&
              (s.key == created || s.modeKey == created),
        )
        .firstOrNull;
    if (_switchingTo == null) {
      if (source == null || source.id < 0 || source.id >= 8) return null;
      _switchingTo = source.id;
      return DisplayCommand('display', {
        'index': source.id,
        'display_key': created,
      });
    }
    if (source?.id != _switchingTo) return const DisplayFailed('显示器已变更，请重新连接');
    // Selection is optimistic. The previous monitor can have the same
    // dimensions, so wait for the native renderer to confirm this slot.
    if (session.selectedDisplay == _switchingTo &&
        event['frame_display'] == _switchingTo &&
        session.width > 0 &&
        session.height > 0) {
      _done = true;
      return const DisplayReady();
    }
    return null;
  }
}
