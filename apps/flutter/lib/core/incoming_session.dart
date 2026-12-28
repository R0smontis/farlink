import 'package:flutter/foundation.dart';

@immutable
class IncomingSession {
  const IncomingSession({
    required this.remoteId,
    required this.ticket,
    required this.displayName,
    required this.startedAt,
    required this.elapsed,
    required this.canDisconnect,
    this.connectionDetail = '',
    this.dataOnly = false,
    this.displayDeviceId = '',
    this.accountDeviceId = '',
    this.platform = '',
    this.watchOnly = false,
    this.clipboardEnabled,
    this.canSendFiles = false,
  });

  final String remoteId;
  final int ticket;
  final String displayName;
  final DateTime startedAt;
  final Duration elapsed;
  final bool canDisconnect;
  final String connectionDetail;
  final bool dataOnly;
  final String displayDeviceId;
  final String accountDeviceId;
  final String platform;
  final bool watchOnly;

  String get deviceId {
    if (accountDeviceId.isNotEmpty) return accountDeviceId;
    if (displayDeviceId.isNotEmpty) return displayDeviceId;
    return remoteId.replaceFirst(RegExp(r'^C-(?=[0-9]{9}$)'), '');
  }

  final bool? clipboardEnabled;
  final bool canSendFiles;

  // Old cores omit this array. Malformed entries must never become targets.
  static List<IncomingSession> decode(Object? rows) {
    if (rows is! List || rows.isEmpty) return const [];
    final sessions = <IncomingSession>[];
    for (final row in rows) {
      if (row
          case {
            'remote_id': final String id,
            'ticket': final int ticket,
            'started_at_ms': final int start,
            'elapsed_seconds': final int seconds,
          }
          when id.isNotEmpty &&
              ticket > 0 &&
              start > 0 &&
              start <= 8640000000000000 &&
              seconds >= 0) {
        final name = row['display_name'];
        sessions.add(
          IncomingSession(
            remoteId: id,
            ticket: ticket,
            displayName: name is String && name.isNotEmpty ? name : id,
            startedAt: DateTime.fromMillisecondsSinceEpoch(start),
            elapsed: Duration(seconds: seconds),
            canDisconnect: row['can_disconnect'] == true,
            connectionDetail: row['connection_detail'] is String
                ? row['connection_detail'] as String
                : '',
            dataOnly: row['data_only'] == true,
            displayDeviceId: row['display_device_id'] is String
                ? row['display_device_id'] as String
                : '',
            accountDeviceId: row['account_device_id'] is String
                ? row['account_device_id'] as String
                : '',
            platform: row['platform'] is String
                ? row['platform'] as String
                : '',
            watchOnly: row['watch_only'] == true,
            canSendFiles: row['can_send_files'] == true,
            clipboardEnabled:
                row['clipboard_available'] == true &&
                    row['clipboard_enabled'] is bool
                ? row['clipboard_enabled'] as bool
                : null,
          ),
        );
      }
    }
    return sessions;
  }
}

@immutable
class IncomingConfirmationRequest {
  const IncomingConfirmationRequest({
    required this.remoteId,
    required this.ticket,
    required this.displayName,
    this.lan = false,
    this.remainingSeconds = 0,
  });

  final String remoteId;
  final int ticket;
  final String displayName;
  final bool lan;
  final int remainingSeconds;

  static List<IncomingConfirmationRequest> decode(Object? rows) {
    if (rows is! List || rows.isEmpty) return const [];
    final requests = <IncomingConfirmationRequest>[];
    for (final row in rows) {
      if (row case {
        'remote_id': final String id,
        'ticket': final int ticket,
      } when id.isNotEmpty && ticket > 0) {
        final name = row['display_name'];
        final remaining = row['remaining_seconds'];
        requests.add(
          IncomingConfirmationRequest(
            remoteId: id,
            ticket: ticket,
            displayName: name is String && name.isNotEmpty ? name : id,
            lan: row['lan'] == true,
            remainingSeconds: remaining is int && remaining > 0 ? remaining : 0,
          ),
        );
      }
    }
    return requests;
  }
}
