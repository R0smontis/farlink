import 'dart:async';

import 'package:flutter/foundation.dart';

import 'farlink_models.dart';

typedef WakeProgress = ({int seconds, bool sendFailed});

/// A router's ACK confirms dispatch, not that the machine has booted.
/// Keep the countdown per device even when the user changes pages.
class DesktopWakeRequests extends ChangeNotifier {
  static const windowSeconds = 40;
  final _requests = <String, WakeProgress>{};
  final _timers = <String, Timer>{};

  WakeProgress? operator [](String id) => _requests[id];

  bool start(String id) {
    if (id.isEmpty || _timers.containsKey(id)) return false;
    _requests[id] = (seconds: windowSeconds, sendFailed: false);
    _timers[id] = Timer.periodic(const Duration(seconds: 1), (timer) {
      // Timer.tick includes ticks missed while the app was suspended.
      final seconds = (windowSeconds - timer.tick).clamp(0, windowSeconds);
      if (seconds == 0) _timers.remove(id)?.cancel();
      _requests[id] = (seconds: seconds, sendFailed: false);
      notifyListeners();
    });
    notifyListeners();
    return true;
  }

  void fail(String id) {
    if (!_timers.containsKey(id)) return;
    _timers.remove(id)?.cancel();
    _requests[id] = (seconds: 0, sendFailed: true);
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
