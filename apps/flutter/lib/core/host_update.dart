/// An update is announced on the authenticated host control stream.
/// It is a hint to keep the window open, never a credential or a new target.
typedef HostUpdateNotice = ({int retryAfterMs, int windowMs});

HostUpdateNotice? hostUpdateNotice(Object? raw) {
  if (raw is! Map) return null;
  int bounded(String key, int fallback, int min, int max) {
    final value = raw[key];
    return (value is int ? value : fallback).clamp(min, max);
  }

  return (
    retryAfterMs: bounded('retry_after_ms', 3000, 500, 30000),
    windowMs: bounded('window_ms', 120000, 15000, 180000),
  );
}

enum HostUpdateStep { wait, retry, resumed, stopped, needsLogin, expired }

/// One monotonic budget across all transports. A repeated notice or
/// a replacement LAN session key cannot restart the countdown.
class HostUpdateRecovery {
  HostUpdateRecovery(this.notice, this.sessionEpoch)
    : nextMs = notice.retryAfterMs;

  final HostUpdateNotice notice;
  final int sessionEpoch;
  int nextMs;
  int attempts = 0;
  bool lostConnection = false;
  bool attempting = false;

  HostUpdateStep poll({
    required int elapsedMs,
    required int epoch,
    required bool connected,
    required bool connecting,
    required bool hasPicture,
    bool installerStillOpen = true,
    required bool explicitlyClosed,
    required bool rejected,
    required bool canAuthenticate,
    required bool mayRetry,
  }) {
    if (epoch != sessionEpoch || explicitlyClosed) {
      return HostUpdateStep.stopped;
    }
    if (rejected) return HostUpdateStep.needsLogin;
    if (!connected) lostConnection = true;
    if (connected && lostConnection && hasPicture) {
      return HostUpdateStep.resumed;
    }
    // An OS installer can be cancelled without ever ending the call.
    if (!lostConnection && hasPicture && !installerStillOpen) {
      return HostUpdateStep.resumed;
    }
    if (elapsedMs >= notice.windowMs) return HostUpdateStep.expired;
    if (connected ||
        connecting ||
        attempting ||
        elapsedMs < nextMs ||
        !mayRetry) {
      return HostUpdateStep.wait;
    }
    if (!canAuthenticate) return HostUpdateStep.needsLogin;
    final backoff = switch (attempts++) {
      0 => 1500,
      1 => 2500,
      2 => 4000,
      3 => 6000,
      _ => 10000,
    };
    nextMs = elapsedMs + backoff;
    return HostUpdateStep.retry;
  }
}
