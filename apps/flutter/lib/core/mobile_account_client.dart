import 'dart:async';
import 'dart:convert';
import 'dart:io';

import 'farlink_models.dart';
import 'server_certificate.dart';

class MobileAccountResult<T> {
  const MobileAccountResult({
    this.data,
    this.error = '',
    this.errorCode = '',
    this.tlsError = false,
    this.totpRequired = false,
  });

  final T? data;
  final String error;
  final String errorCode;
  final bool tlsError;
  final bool totpRequired;

  bool get ok => error.isEmpty && errorCode.isEmpty && !tlsError;
}

class MobileAccountDeviceSync {
  const MobileAccountDeviceSync({
    required this.devices,
    this.routerOnline = false,
    this.onlineRouterCount = 0,
    this.controlPolicy,
  });

  final List<AccountDeviceEntry> devices;
  final bool routerOnline;
  final int onlineRouterCount;
  final AccountControlPolicy? controlPolicy;
}

class MobileAccountSession {
  const MobileAccountSession({
    required this.host,
    required this.port,
    required this.username,
    required this.accessToken,
    required this.refreshToken,
    this.routerOnline = false,
    this.onlineRouterCount = 0,
    this.controlPolicy,
    this.devices = const [],
  });

  final String host;
  final int port;
  final String username;
  final String accessToken;
  final String refreshToken;
  final bool routerOnline;
  final int onlineRouterCount;
  final AccountControlPolicy? controlPolicy;
  final List<AccountDeviceEntry> devices;

  MobileAccountSession copyWith({
    String? accessToken,
    String? refreshToken,
    bool? routerOnline,
    int? onlineRouterCount,
    AccountControlPolicy? controlPolicy,
    bool replacePolicy = false,
    List<AccountDeviceEntry>? devices,
  }) => MobileAccountSession(
    host: host,
    port: port,
    username: username,
    accessToken: accessToken ?? this.accessToken,
    refreshToken: refreshToken ?? this.refreshToken,
    routerOnline: routerOnline ?? this.routerOnline,
    onlineRouterCount: onlineRouterCount ?? this.onlineRouterCount,
    controlPolicy: replacePolicy ? controlPolicy : controlPolicy ?? this.controlPolicy,
    devices: devices ?? this.devices,
  );

  String toJsonString() => jsonEncode({
    'version': 2,
    'host': host,
    'port': port,
    'username': username,
    'access_token': accessToken,
    'refresh_token': refreshToken,
    'router_online': routerOnline,
    'online_router_count': onlineRouterCount,
    if (controlPolicy != null) 'control_policy': controlPolicy!.toJson(),
    'devices': [
      for (final d in devices)
        {
          'device_id': d.deviceId,
          'name': d.name,
          'alias': d.alias,
          'host_name': d.hostName,
          'wake_mac': d.wakeMac,
          'platform': d.platform,
          'public_key': d.publicKey,
          'online': d.online,
          'presence_known': d.presenceKnown,
          'last_seen': d.lastSeen,
          'preferred_connection_mode': d.preferredConnectionMode,
          'preferred_lan_address': d.preferredLanAddress,
          'preferred_lan_port': d.preferredLanPort,
          'preferred_quality_preset': d.preferredQualityPreset,
          'preferred_fps': d.preferredFps,
          'quick_launch_json': d.quickLaunchJson,
          'device_info_json': d.deviceInfoJson,
        },
    ],
  });

  // The server replaces device_info_json as a whole. Keep other metadata intact.
  String? versionPatch(String localId, String version) {
    if (localId.isEmpty || version.isEmpty) return null;
    final device = devices.where((d) => d.deviceId == localId).firstOrNull;
    if (device == null) return null;
    final raw = device.deviceInfoJson.trim();
    try {
      final info = raw.isEmpty ? <String, dynamic>{} : jsonDecode(raw);
      if (info is! Map<String, dynamic> || info['app_version'] == version) {
        return null;
      }
      info['app_version'] = version;
      final encoded = jsonEncode(info);
      return utf8.encode(encoded).length <= 4096 ? encoded : null;
    } on FormatException {
      return null;
    }
  }

  static MobileAccountSession? tryFromJsonString(String? raw) {
    if (raw == null || raw.trim().isEmpty) return null;
    try {
      final map = jsonDecode(raw);
      if (map is! Map<String, dynamic>) return null;
      final host = (map['host'] as String? ?? '').trim();
      final port = (map['port'] as num?)?.toInt() ?? 0;
      final username = (map['username'] as String? ?? '').trim();
      final accessToken = map['access_token'] as String? ?? '';
      final refreshToken = map['refresh_token'] as String? ?? '';
      if (host.isEmpty ||
          port <= 0 ||
          username.isEmpty ||
          (accessToken.isEmpty && refreshToken.isEmpty)) {
        return null;
      }
      final rawDevices = map['devices'];
      final devices = <AccountDeviceEntry>[];
      if (rawDevices is List) {
        for (final item in rawDevices) {
          if (item is Map<String, dynamic>) {
            final entry = AccountDeviceEntry.fromJson(item);
            if (entry.deviceId.isNotEmpty) devices.add(entry);
          }
        }
      }
      final onlineRouterCount =
          (map['online_router_count'] as num?)?.toInt() ?? 0;
      return MobileAccountSession(
        host: host,
        port: port,
        username: username,
        accessToken: accessToken,
        refreshToken: refreshToken,
        routerOnline: map['router_online'] == true || onlineRouterCount > 0,
        onlineRouterCount: onlineRouterCount,
        controlPolicy: AccountControlPolicy.parse(map['control_policy']),
        devices: devices,
      );
    } catch (_) {
      return null;
    }
  }
}

/// HTTPS account client for Flutter Mobile (Android/iOS) so Account Login,
/// Register, and Device Sync work with system roots AND user-trusted PEM certs.
class MobileAccountClient {
  static Future<MobileAccountResult<Map<String, dynamic>>> _request({
    required String host,
    required int port,
    required String method,
    required String path,
    String bearerToken = '',
    Map<String, dynamic>? body,
    String trustedPem = '',
    String trustedFingerprint = '',
    Duration timeout = const Duration(seconds: 10),
  }) async {
    final parsed = parseServerEndpointInput(host, '$port', defaultPort: port);
    if (parsed == null) {
      return const MobileAccountResult(
        error: 'invalid_endpoint',
        errorCode: 'invalid_endpoint',
      );
    }
    final cleanHost = parsed.host.split('/').first;
    final uri = Uri(
      scheme: 'https',
      host: cleanHost.startsWith('[') && cleanHost.endsWith(']')
          ? cleanHost.substring(1, cleanHost.length - 1)
          : cleanHost,
      port: parsed.port,
      path: path,
    );

    SecurityContext? ctx;
    if (trustedPem.trim().isNotEmpty) {
      ctx = SecurityContext(withTrustedRoots: true);
      try {
        ctx.setTrustedCertificatesBytes(utf8.encode(trustedPem));
      } catch (_) {}
    }

    final client = HttpClient(context: ctx)..connectionTimeout = timeout;
    if (trustedFingerprint.isNotEmpty) {
      final expected = trustedFingerprint.trim().toUpperCase();
      client.badCertificateCallback = (cert, reqHost, reqPort) {
        final now = DateTime.now().toUtc();
        if (now.isAfter(cert.endValidity.toUtc()) ||
            now.isBefore(cert.startValidity.toUtc())) {
          return false;
        }
        if (sha256ColonHex(cert.der).toUpperCase() != expected) return false;
        return verifyCertificateEndpointSan(cert.der, reqHost);
      };
    }

    try {
      final req = await client.openUrl(method, uri).timeout(timeout);
      req.headers.set(HttpHeaders.acceptHeader, 'application/json');
      if (bearerToken.isNotEmpty) {
        req.headers.set(HttpHeaders.authorizationHeader, 'Bearer $bearerToken');
      }
      if (body != null) {
        req.headers.contentType = ContentType.json;
        req.add(utf8.encode(jsonEncode(body)));
      }
      final resp = await req.close().timeout(timeout);
      final raw = await resp.transform(utf8.decoder).join().timeout(timeout);
      Map<String, dynamic>? decoded;
      if (raw.trim().isNotEmpty) {
        try {
          final obj = jsonDecode(raw);
          if (obj is Map<String, dynamic>) decoded = obj;
        } catch (_) {}
      }
      if (resp.statusCode >= 200 && resp.statusCode < 300) {
        return MobileAccountResult(data: decoded ?? const {});
      }
      final code = decoded?['error'] as String? ?? 'http_${resp.statusCode}';
      final msg = decoded?['message'] as String? ?? code;
      final totpRequired =
          decoded?['totp_required'] == true || code == 'totp_required';
      return MobileAccountResult(
        error: msg,
        errorCode: totpRequired ? 'totp_required' : code,
        totpRequired: totpRequired,
      );
    } on HandshakeException catch (e) {
      return MobileAccountResult(
        error: e.message,
        errorCode: 'tls_cert_error',
        tlsError: true,
      );
    } on TlsException catch (e) {
      return MobileAccountResult(
        error: e.message,
        errorCode: 'tls_cert_error',
        tlsError: true,
      );
    } on SocketException catch (e) {
      return MobileAccountResult(
        error: e.message,
        errorCode: 'network_error',
      );
    } on TimeoutException {
      return const MobileAccountResult(
        error: 'timeout',
        errorCode: 'network_error',
      );
    } finally {
      client.close(force: true);
    }
  }

  static Future<MobileAccountResult<void>> register({
    required String host,
    required int port,
    required String inviteCode,
    required String username,
    required String password,
    String trustedPem = '',
    String trustedFingerprint = '',
  }) async {
    final res = await _request(
      host: host,
      port: port,
      method: 'POST',
      path: '/api/v1/auth/register',
      body: {
        'invite_code': inviteCode.trim(),
        'username': username.trim(),
        'password': password,
      },
      trustedPem: trustedPem,
      trustedFingerprint: trustedFingerprint,
    );
    return MobileAccountResult(
      error: res.error,
      errorCode: res.errorCode,
      tlsError: res.tlsError,
    );
  }

  static Future<MobileAccountResult<MobileAccountSession>> login({
    required String host,
    required int port,
    required String username,
    required String password,
    required String totpCode,
    required Map<String, dynamic> deviceBinding,
    String trustedPem = '',
    String trustedFingerprint = '',
  }) async {
    final body = <String, dynamic>{
      'username': username.trim(),
      'password': password,
      if (totpCode.trim().isNotEmpty) 'totp_code': totpCode.trim(),
      'device': deviceBinding,
    };
    final res = await _request(
      host: host,
      port: port,
      method: 'POST',
      path: '/api/v1/auth/login',
      body: body,
      trustedPem: trustedPem,
      trustedFingerprint: trustedFingerprint,
    );
    if (!res.ok || res.data == null) {
      return MobileAccountResult(
        error: res.error,
        errorCode: res.errorCode,
        tlsError: res.tlsError,
        totpRequired: res.totpRequired,
      );
    }
    final data = res.data!;
    final userObj = data['user'];
    final resolvedUser = userObj is Map<String, dynamic>
        ? (userObj['username'] as String? ?? username.trim())
        : username.trim();
    final session = MobileAccountSession(
      host: host,
      port: port,
      username: resolvedUser,
      accessToken: data['access_token'] as String? ?? '',
      refreshToken: data['refresh_token'] as String? ?? '',
    );
    final devicesRes = await listDevices(
      session: session,
      trustedPem: trustedPem,
      trustedFingerprint: trustedFingerprint,
    );
    return MobileAccountResult(
      data: session.copyWith(
        devices: devicesRes.data?.devices ?? const [],
        routerOnline: devicesRes.data?.routerOnline ?? false,
        onlineRouterCount: devicesRes.data?.onlineRouterCount ?? 0,
        controlPolicy: devicesRes.data?.controlPolicy,
      ),
    );
  }

  static Future<MobileAccountResult<MobileAccountSession>> refreshSession({
    required MobileAccountSession session,
    String trustedPem = '',
    String trustedFingerprint = '',
  }) async {
    if (session.refreshToken.isEmpty) {
      return const MobileAccountResult(
        error: 'missing_refresh_token',
        errorCode: 'invalid_refresh_token',
      );
    }
    final res = await _request(
      host: session.host,
      port: session.port,
      method: 'POST',
      path: '/api/v1/auth/refresh',
      body: {'refresh_token': session.refreshToken},
      trustedPem: trustedPem,
      trustedFingerprint: trustedFingerprint,
    );
    if (!res.ok || res.data == null) {
      return MobileAccountResult(
        error: res.error,
        errorCode: res.errorCode,
        tlsError: res.tlsError,
      );
    }
    final access = res.data!['access_token'] as String? ?? '';
    final refresh = res.data!['refresh_token'] as String? ?? '';
    if (access.isEmpty) {
      return const MobileAccountResult(
        error: 'invalid_refresh_response',
        errorCode: 'invalid_refresh_token',
      );
    }
    return MobileAccountResult(
      data: session.copyWith(
        accessToken: access,
        refreshToken: refresh.isNotEmpty ? refresh : session.refreshToken,
      ),
    );
  }

  static Future<MobileAccountResult<List<TrustedDeviceEntry>>> listTrustedPeers({
    required MobileAccountSession session,
    String trustedPem = '',
    String trustedFingerprint = '',
  }) async {
    final res = await _request(
      host: session.host,
      port: session.port,
      method: 'GET',
      path: '/api/v1/devices/trust-mesh',
      bearerToken: session.accessToken,
      trustedPem: trustedPem,
      trustedFingerprint: trustedFingerprint,
    );
    if (!res.ok || res.data == null) {
      return MobileAccountResult(
        error: res.error,
        errorCode: res.errorCode,
        tlsError: res.tlsError,
      );
    }
    return MobileAccountResult(data: parseTrustedPeers(res.data!));
  }

  // Only the server's trust mesh is authoritative. Account membership alone
  // does not imply that either device opted into same-account trust.
  static List<TrustedDeviceEntry> parseTrustedPeers(Map<String, dynamic> json) {
    if (json['self_auto_trust_enabled'] == false) return const [];
    final peers = json['peers'];
    if (json['self_auto_trust_enabled'] != true || peers is! List) {
      throw const FormatException('Invalid trust mesh');
    }
    final devices = <TrustedDeviceEntry>[];
    for (final peer in peers.whereType<Map<String, dynamic>>()) {
      if (peer['auto_trust_enabled'] != true) continue;
      final device = AccountDeviceEntry.fromJson(peer);
      if (device.deviceId.isEmpty || device.publicKey.isEmpty) continue;
      devices.add(TrustedDeviceEntry(
        deviceId: device.deviceId,
        name: device.name,
        publicKey: device.publicKey,
        fingerprint: peer['fingerprint'] as String? ?? '',
        source: 'account',
      ));
    }
    return devices;
  }

  static Future<MobileAccountResult<MobileAccountDeviceSync>> listDevices({
    required MobileAccountSession session,
    String trustedPem = '',
    String trustedFingerprint = '',
  }) async {
    final res = await _request(
      host: session.host,
      port: session.port,
      method: 'GET',
      path: '/api/v1/devices',
      bearerToken: session.accessToken,
      trustedPem: trustedPem,
      trustedFingerprint: trustedFingerprint,
    );
    if (!res.ok || res.data == null) {
      return MobileAccountResult(
        error: res.error,
        errorCode: res.errorCode,
        tlsError: res.tlsError,
      );
    }
    final rawDevices = res.data!['devices'];
    final devices = <AccountDeviceEntry>[];
    if (rawDevices is List) {
      for (final item in rawDevices) {
        if (item is Map<String, dynamic>) {
          final entry = AccountDeviceEntry.fromJson(item);
          if (entry.deviceId.isNotEmpty) devices.add(entry);
        }
      }
    }
    final onlineRouterCount =
        (res.data!['online_router_count'] as num?)?.toInt() ?? 0;
    final routerOnline =
        res.data!['router_online'] == true || onlineRouterCount > 0;
    return MobileAccountResult(
      data: MobileAccountDeviceSync(
        devices: devices,
        routerOnline: routerOnline,
        onlineRouterCount: onlineRouterCount,
        controlPolicy: AccountControlPolicy.parse(res.data!['control_policy']),
      ),
    );
  }

  static Future<MobileAccountResult<AccountControlPolicy>> setControlPolicy({
    required MobileAccountSession session,
    required AccountControlPolicy change,
    String trustedPem = '',
    String trustedFingerprint = '',
  }) async {
    final res = await _request(
      host: session.host,
      port: session.port,
      method: 'PUT',
      path: '/api/v1/account/control-policy',
      bearerToken: session.accessToken,
      body: change.toJson(),
      trustedPem: trustedPem,
      trustedFingerprint: trustedFingerprint,
    );
    if (!res.ok) {
      return MobileAccountResult(error: res.error, errorCode: res.errorCode, tlsError: res.tlsError);
    }
    final policy = AccountControlPolicy.parse(res.data);
    if (policy == null || policy.allowMultiControl != change.allowMultiControl ||
        policy.revision != change.revision + 1) {
      return const MobileAccountResult(errorCode: 'invalid_control_policy');
    }
    return MobileAccountResult(data: policy);
  }

  static Future<MobileAccountResult<void>> updateDevice({
    required MobileAccountSession session,
    required String deviceId,
    String? alias,
    String? hostName,
    String? quickLaunchJson,
    String? deviceInfoJson,
    String trustedPem = '',
    String trustedFingerprint = '',
  }) async {
    final body = <String, dynamic>{};
    if (alias != null) body['alias'] = alias.trim();
    if (hostName != null && !isGenericPlaceholderDeviceName(hostName)) {
      body['host_name'] = hostName.trim();
    }
    if (deviceInfoJson != null) body['device_info_json'] = deviceInfoJson;
    if (quickLaunchJson != null) {
      body['quick_launch_json'] = quickLaunchJson;
    }
    if (body.isEmpty) return const MobileAccountResult();

    final encoded = Uri.encodeComponent(deviceId);
    final res = await _request(
      host: session.host,
      port: session.port,
      method: 'PUT',
      path: '/api/v1/devices/$encoded',
      bearerToken: session.accessToken,
      body: body,
      trustedPem: trustedPem,
      trustedFingerprint: trustedFingerprint,
    );
    return MobileAccountResult(
      error: res.error,
      errorCode: res.errorCode,
      tlsError: res.tlsError,
    );
  }

  static Future<MobileAccountResult<void>> logout({
    required MobileAccountSession session,
    String trustedPem = '',
    String trustedFingerprint = '',
  }) async {
    final res = await _request(
      host: session.host,
      port: session.port,
      method: 'POST',
      path: '/api/v1/auth/logout',
      bearerToken: session.accessToken,
      body: const {'unbind_device': true},
      trustedPem: trustedPem,
      trustedFingerprint: trustedFingerprint,
    );
    return MobileAccountResult(
      error: res.error,
      errorCode: res.errorCode,
      tlsError: res.tlsError,
    );
  }

  static Future<MobileAccountResult<void>> revokeDevice({
    required MobileAccountSession session,
    required String deviceId,
    String trustedPem = '',
    String trustedFingerprint = '',
  }) async {
    final encoded = Uri.encodeComponent(deviceId);
    final res = await _request(
      host: session.host,
      port: session.port,
      method: 'DELETE',
      path: '/api/v1/devices/$encoded',
      bearerToken: session.accessToken,
      trustedPem: trustedPem,
      trustedFingerprint: trustedFingerprint,
    );
    return MobileAccountResult(
      error: res.error,
      errorCode: res.errorCode,
      tlsError: res.tlsError,
    );
  }

  static Future<MobileAccountResult<Map<String, dynamic>>> wakeViaRouter({
    required MobileAccountSession session,
    String mac = '',
    String deviceId = '',
    String trustedPem = '',
    String trustedFingerprint = '',
  }) async {
    final body = <String, dynamic>{};
    if (mac.trim().isNotEmpty) body['mac'] = mac.trim();
    if (deviceId.trim().isNotEmpty) body['device_id'] = deviceId.trim();
    final res = await _request(
      host: session.host,
      port: session.port,
      method: 'POST',
      path: '/api/v1/routers/wake',
      bearerToken: session.accessToken,
      body: body,
      trustedPem: trustedPem,
      trustedFingerprint: trustedFingerprint,
      timeout: const Duration(seconds: 12),
    );
    return MobileAccountResult(
      data: res.data,
      error: res.error,
      errorCode: res.errorCode,
      tlsError: res.tlsError,
    );
  }
}
