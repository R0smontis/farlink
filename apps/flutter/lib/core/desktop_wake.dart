import 'dart:async';

import 'package:flutter/foundation.dart';

import 'farlink_models.dart';

enum WakeDelivery { pending, router, lan, failed }

typedef WakeProgress = ({int seconds, WakeDelivery delivery});

extension WakeDeliveryStatus on WakeProgress {
  bool get sendFailed => delivery == WakeDelivery.failed;
}

String? wakeFailureHint(String code) => switch (code) {
  'router_offline' => '当前账号没有可唤醒此设备的在线路由。请检查路由连接和这张网卡的远程开机账号。',
  'wake_mac_unknown' || 'invalid_mac' => '请核对目标电脑的有线网卡 MAC 地址。',
  'wake_failed' => '路由端未能发送唤醒包，请核对网卡绑定和远程开机授权。',
  'wake_timeout' => '未收到路由端的发送回执，请先确认电脑是否已上线。',
  _ => null,
};

/// A router's ACK confirms dispatch, not that the machine has booted.
/// Keep the countdown per device even when the user changes pages.
class DesktopWakeRequests extends ChangeNotifier {
  static const windowSeconds = 40;
  final _requests = <String, WakeProgress>{};
  final _timers = <String, Timer>{};

  WakeProgress? operator [](String id) => _requests[id];

  bool start(String id) {
    if (id.isEmpty || _timers.containsKey(id)) return false;
    _requests[id] = (seconds: windowSeconds, delivery: WakeDelivery.pending);
    _timers[id] = Timer.periodic(const Duration(seconds: 1), (timer) {
      // Timer.tick includes ticks missed while the app was suspended.
      final seconds = (windowSeconds - timer.tick).clamp(0, windowSeconds);
      if (seconds == 0) _timers.remove(id)?.cancel();
      _requests[id] = (seconds: seconds, delivery: _requests[id]!.delivery);
      notifyListeners();
    });
    notifyListeners();
    return true;
  }

  void sent(String id, {required bool routed}) {
    if (!_timers.containsKey(id)) return;
    _requests[id] = (
      seconds: _requests[id]!.seconds,
      delivery: routed ? WakeDelivery.router : WakeDelivery.lan,
    );
    notifyListeners();
  }

  void fail(String id) {
    if (!_timers.containsKey(id)) return;
    _timers.remove(id)?.cancel();
    _requests[id] = (seconds: 0, delivery: WakeDelivery.failed);
    notifyListeners();
  }

  void dismiss(String id) {
    _timers.remove(id)?.cancel();
    if (_requests.remove(id) != null) notifyListeners();
  }

  void reconcile(CoreSnapshot before, CoreSnapshot after) {
    if (_requests.isEmpty) return;
    final reset =
        after.account.username != before.account.username ||
        after.account.signedIn != before.account.signedIn;
    final devices = after.unifiedDevices;
    for (final id in _requests.keys.toList()) {
      if (reset ||
          devices.any((d) => d.id == id && (d.online || d.connected)) ||
          after.sessions.any(
            (s) => s.isConnected && (s.remoteId == id || s.lanDeviceId == id),
          )) {
        dismiss(id);
      }
    }
  }

  @override
  void dispose() {
    for (final timer in _timers.values) {
      timer.cancel();
    }
    _timers.clear();
    _requests.clear();
    super.dispose();
  }
}
