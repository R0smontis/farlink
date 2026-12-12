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

class MobileAccountSession {
  const MobileAccountSession({
    required this.host,
    required this.port,
    required this.username,
    required this.accessToken,
    required this.refreshToken,
    this.devices = const [],
  });

  final String host;
  final int port;
  final String username;
  final String accessToken;
  final String refreshToken;
  final List<AccountDeviceEntry> devices;

  MobileAccountSession copyWith({
    String? accessToken,
    String? refreshToken,
    List<AccountDeviceEntry>? devices,
  }) => MobileAccountSession(
    host: host,
    port: port,
    username: username,
    accessToken: accessToken ?? this.accessToken,
    refreshToken: refreshToken ?? this.refreshToken,
    devices: devices ?? this.devices,
  );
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
      data: session.copyWith(devices: devicesRes.data ?? const []),
    );
  }

  static Future<MobileAccountResult<List<AccountDeviceEntry>>> listDevices({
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
    return MobileAccountResult(data: devices);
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
}
