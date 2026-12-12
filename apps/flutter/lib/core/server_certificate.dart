import 'dart:async';
import 'dart:convert';
import 'dart:io';
import 'dart:typed_data';

import 'signaling_binding.dart';

class ServerCertificateChainEntry {
  const ServerCertificateChainEntry({
    required this.subjectCn,
    required this.issuerCn,
    required this.sha256Fingerprint,
    required this.isCa,
    required this.notBefore,
    required this.notAfter,
  });

  final String subjectCn;
  final String issuerCn;
  final String sha256Fingerprint;
  final bool isCa;
  final String notBefore;
  final String notAfter;

  factory ServerCertificateChainEntry.fromJson(Map<String, dynamic> j) =>
      ServerCertificateChainEntry(
        subjectCn: j['subject_cn'] as String? ?? '',
        issuerCn: j['issuer_cn'] as String? ?? '',
        sha256Fingerprint: j['sha256_fingerprint'] as String? ?? '',
        isCa: j['is_ca'] as bool? ?? false,
        notBefore: j['not_before'] as String? ?? '',
        notAfter: j['not_after'] as String? ?? '',
      );
}

class ServerCertificateInfo {
  const ServerCertificateInfo({
    required this.ok,
    required this.host,
    required this.port,
    this.trusted = false,
    this.trustedBySystem = false,
    this.trustedByCustomCa = false,
    this.canTrust = false,
    this.verifyErrorCode = '',
    this.verifyErrorDetail = '',
    this.subjectCn = '',
    this.subject = '',
    this.issuerCn = '',
    this.issuer = '',
    this.sha256Fingerprint = '',
    this.serialNumber = '',
    this.notBefore = '',
    this.notAfter = '',
    this.isExpired = false,
    this.isNotYetValid = false,
    this.isSelfSigned = false,
    this.hostnameMatched = false,
    this.sanDns = const [],
    this.sanIps = const [],
    this.chain = const [],
    this.trustPem = '',
  });

  final bool ok;
  final String host;
  final int port;
  final bool trusted;
  final bool trustedBySystem;
  final bool trustedByCustomCa;
  final bool canTrust;
  final String verifyErrorCode;
  final String verifyErrorDetail;
  final String subjectCn;
  final String subject;
  final String issuerCn;
  final String issuer;
  final String sha256Fingerprint;
  final String serialNumber;
  final String notBefore;
  final String notAfter;
  final bool isExpired;
  final bool isNotYetValid;
  final bool isSelfSigned;
  final bool hostnameMatched;
  final List<String> sanDns;
  final List<String> sanIps;
  final List<ServerCertificateChainEntry> chain;
  final String trustPem;

  bool get hasHardSecurityWarning =>
      ok && (!hostnameMatched || isExpired || isNotYetValid);

  factory ServerCertificateInfo.failure({
    required String host,
    required int port,
    required String code,
    String detail = '',
  }) => ServerCertificateInfo(
    ok: false,
    host: host,
    port: port,
    verifyErrorCode: code,
    verifyErrorDetail: detail,
  );

  factory ServerCertificateInfo.fromJson(Map<String, dynamic> j) =>
      ServerCertificateInfo(
        ok: j['ok'] == true,
        host: j['host'] as String? ?? '',
        port: (j['port'] as num?)?.toInt() ?? 0,
        trusted: j['trusted'] == true,
        trustedBySystem: j['trusted_by_system'] == true,
        trustedByCustomCa: j['trusted_by_custom_ca'] == true,
        canTrust: j['can_trust'] == true,
        verifyErrorCode: j['verify_error_code'] as String? ?? '',
        verifyErrorDetail: j['verify_error_detail'] as String? ?? '',
        subjectCn: j['subject_cn'] as String? ?? '',
        subject: j['subject'] as String? ?? '',
        issuerCn: j['issuer_cn'] as String? ?? '',
        issuer: j['issuer'] as String? ?? '',
        sha256Fingerprint: j['sha256_fingerprint'] as String? ?? '',
        serialNumber: j['serial_number'] as String? ?? '',
        notBefore: j['not_before'] as String? ?? '',
        notAfter: j['not_after'] as String? ?? '',
        isExpired: j['is_expired'] == true,
        isNotYetValid: j['is_not_yet_valid'] == true,
        isSelfSigned: j['is_self_signed'] == true,
        hostnameMatched: j['hostname_matched'] == true,
        sanDns: (j['san_dns'] as List<dynamic>? ?? const [])
            .whereType<String>()
            .toList(),
        sanIps: (j['san_ips'] as List<dynamic>? ?? const [])
            .whereType<String>()
            .toList(),
        chain: (j['chain'] as List<dynamic>? ?? const [])
            .whereType<Map<String, dynamic>>()
            .map(ServerCertificateChainEntry.fromJson)
            .toList(),
        trustPem: j['trust_pem'] as String? ?? '',
      );

  factory ServerCertificateInfo.fromJsonString(
    String raw, {
    String fallbackHost = '',
    int fallbackPort = 0,
  }) {
    if (raw.trim().isEmpty) {
      return ServerCertificateInfo.failure(
        host: fallbackHost,
        port: fallbackPort,
        code: 'connection_failed',
        detail: 'Empty inspection response',
      );
    }
    try {
      final decoded = jsonDecode(raw);
      if (decoded is Map<String, dynamic>) {
        return ServerCertificateInfo.fromJson(decoded);
      }
    } catch (_) {}
    return ServerCertificateInfo.failure(
      host: fallbackHost,
      port: fallbackPort,
      code: 'verify_failed',
      detail: 'Invalid certificate payload',
    );
  }
}

class ParsedServerEndpoint {
  const ParsedServerEndpoint({required this.host, required this.port});

  final String host;
  final int port;
}

/// Parses manual server inputs including `host`, `host:port`, `[ipv6]:port`,
/// `wss://host:port/path`, or `https://host:port/path`.
ParsedServerEndpoint? parseServerEndpointInput(
  String rawHost,
  String rawPort, {
  int defaultPort = 9099,
}) {
  final input = rawHost.trim();
  if (input.isEmpty || input.length > 512) return null;

  final lower = input.toLowerCase();
  if (lower.startsWith('wss://') || lower.startsWith('https://')) {
    final normalized = lower.startsWith('https://')
        ? 'wss://${input.substring(8)}'
        : input;
    final binding = SignalingBinding.tryParse(normalized);
    if (binding == null) return null;
    final explicitPortInUrl = RegExp(
      r'^wss://(?:\[[a-fA-F0-9:.]+\]|[a-zA-Z0-9.-]+):[0-9]{1,5}(?:/|$)',
    ).hasMatch(normalized);
    final parsedFieldPort = int.tryParse(rawPort.trim());
    final port = explicitPortInUrl
        ? binding.port
        : (parsedFieldPort != null &&
              parsedFieldPort >= 1 &&
              parsedFieldPort <= 65535)
        ? parsedFieldPort
        : (lower.startsWith('https://') ? 443 : defaultPort);
    return ParsedServerEndpoint(host: binding.serverHost, port: port);
  }

  if (lower.startsWith('ws://') || lower.startsWith('http://')) {
    return null;
  }

  String hostPart = input;
  String pathPart = '';
  final slash = input.indexOf('/');
  if (slash >= 0) {
    hostPart = input.substring(0, slash);
    pathPart = input.substring(slash);
    if (pathPart == '/') pathPart = '';
  }

  int? embeddedPort;
  if (hostPart.startsWith('[')) {
    final endBracket = hostPart.indexOf(']');
    if (endBracket < 0) return null;
    final after = hostPart.substring(endBracket + 1);
    if (after.startsWith(':')) {
      embeddedPort = int.tryParse(after.substring(1));
      if (embeddedPort == null || embeddedPort < 1 || embeddedPort > 65535) {
        return null;
      }
      hostPart = hostPart.substring(0, endBracket + 1);
    } else if (after.isNotEmpty) {
      return null;
    }
  } else {
    final colon = hostPart.lastIndexOf(':');
    if (colon > 0 && hostPart.indexOf(':') == colon) {
      embeddedPort = int.tryParse(hostPart.substring(colon + 1));
      if (embeddedPort == null || embeddedPort < 1 || embeddedPort > 65535) {
        return null;
      }
      hostPart = hostPart.substring(0, colon);
    }
  }

  if (hostPart.isEmpty ||
      hostPart.contains('@') ||
      hostPart.contains('?') ||
      hostPart.contains('#') ||
      hostPart.codeUnits.any((c) => c <= 0x20 || c == 0x7F)) {
    return null;
  }

  final port = embeddedPort ?? int.tryParse(rawPort.trim()) ?? defaultPort;
  if (port < 1 || port > 65535) return null;

  final combined = '$hostPart$pathPart';
  if (combined.length > 255) return null;
  return ParsedServerEndpoint(host: combined, port: port);
}

String shortFingerprint(String fingerprint) {
  final trimmed = fingerprint.trim();
  if (trimmed.length <= 23) return trimmed;
  return '${trimmed.substring(0, 23)}…';
}

String describeCertificateErrorCode(String code) => switch (code) {
  'ok' => '证书校验通过',
  'self_signed' => '服务器使用自签名证书，尚未受系统信任',
  'untrusted_ca' => '证书由私有或未受信任的证书颁发机构 (CA) 签发',
  'hostname_mismatch' => '证书中的域名或 IP 与当前服务器地址不匹配',
  'expired' => '服务器证书已过期',
  'not_yet_valid' => '服务器证书尚未到生效时间',
  'invalid_endpoint' => '服务器地址或端口格式无效',
  'connection_failed' => '无法连接到服务器，请检查地址、端口、防火墙与代理设置',
  'tls_handshake_failed' => 'TLS 握手失败，目标端口可能未启用 HTTPS/WSS',
  _ => '服务器 TLS 证书校验失败',
};

String localizeAccountError({
  required String errorCode,
  required String rawError,
  required bool tlsError,
}) {
  final code = errorCode.trim().toLowerCase();
  final raw = rawError.trim();
  final rawLower = raw.toLowerCase();
  if (tlsError ||
      code == 'tls_cert_error' ||
      rawLower.contains('ssl peer certificate') ||
      rawLower.contains('sslserververification') ||
      rawLower.contains('certificate verify failed') ||
      rawLower.contains('self-signed') ||
      rawLower.contains('self signed') ||
      rawLower.contains('unknown certificate')) {
    return '无法验证服务器 TLS 证书（可能是自签或私有 CA 证书），请查看并决定是否信任目标证书。';
  }
  return switch (code) {
    'invalid_endpoint' => '尚未配置有效的信令服务器地址，请先在网络设置中配置服务器。',
    'invalid_credentials' || 'unauthorized' => '用户名或密码不正确，请检查后重试。',
    'totp_required' => '该账号已开启双因素认证，请输入 6 位动态验证码。',
    'invalid_totp' => '双因素验证码不正确或已过期，请重试。',
    'invalid_invite_code' => '邀请码无效、已被使用或已过期。',
    'registration_disabled' => '当前服务器未开放自助注册，请联系管理员创建账号或提供邀请码。',
    'username_taken' || 'conflict' => '该用户名已被占用，请更换其他用户名。',
    'weak_password' => '密码不符合服务器安全要求，请使用更复杂的密码。',
    'rate_limited' || 'too_many_requests' => '操作过于频繁，请稍后再试。',
    'device_revoked' => '当前设备已从账号中被移除，请重新登录。',
    'network_error' => '无法连接到账号服务器，请检查网络、服务器地址与端口。',
    _ when rawLower == 'invalid_endpoint' =>
      '尚未配置有效的信令服务器地址，请先在网络设置中配置服务器。',
    _ when rawLower == 'totp_required' =>
      '该账号已开启双因素认证，请输入 6 位动态验证码。',
    _ when rawLower == 'device_revoked' => '当前设备已从账号中被移除，请重新登录。',
    _ when raw.isNotEmpty => raw,
    _ => '',
  };
}

/// Pure-Dart SHA-256 implementation (RFC 6234) used on mobile fallback so we
/// do not require adding third-party Dart dependencies for fingerprint checks.
String sha256ColonHex(Uint8List bytes) {
  const k = <int>[
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1,
    0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
    0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786,
    0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
    0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
    0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b,
    0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a,
    0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
    0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
  ];
  int rotr(int x, int n) => ((x & 0xffffffff) >>> n) | ((x << (32 - n)) & 0xffffffff);

  final bitLen = bytes.length * 8;
  final padLen = ((56 - (bytes.length + 1) % 64) + 64) % 64;
  final padded = Uint8List(bytes.length + 1 + padLen + 8);
  padded.setAll(0, bytes);
  padded[bytes.length] = 0x80;
  final bd = ByteData.sublistView(padded);
  bd.setUint32(padded.length - 8, (bitLen ~/ 0x100000000) & 0xffffffff);
  bd.setUint32(padded.length - 4, bitLen & 0xffffffff);

  var h0 = 0x6a09e667;
  var h1 = 0xbb67ae85;
  var h2 = 0x3c6ef372;
  var h3 = 0xa54ff53a;
  var h4 = 0x510e527f;
  var h5 = 0x9b05688c;
  var h6 = 0x1f83d9ab;
  var h7 = 0x5be0cd19;
  final w = Uint32List(64);

  for (var offset = 0; offset < padded.length; offset += 64) {
    for (var i = 0; i < 16; i++) {
      w[i] = bd.getUint32(offset + i * 4);
    }
    for (var i = 16; i < 64; i++) {
      final s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >>> 3);
      final s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >>> 10);
      w[i] = (w[i - 16] + s0 + w[i - 7] + s1) & 0xffffffff;
    }
    var a = h0, b = h1, c = h2, d = h3, e = h4, f = h5, g = h6, h = h7;
    for (var i = 0; i < 64; i++) {
      final s1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
      final ch = (e & f) ^ ((~e & 0xffffffff) & g);
      final temp1 = (h + s1 + ch + k[i] + w[i]) & 0xffffffff;
      final s0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
      final maj = (a & b) ^ (a & c) ^ (b & c);
      final temp2 = (s0 + maj) & 0xffffffff;
      h = g;
      g = f;
      f = e;
      e = (d + temp1) & 0xffffffff;
      d = c;
      c = b;
      b = a;
      a = (temp1 + temp2) & 0xffffffff;
    }
    h0 = (h0 + a) & 0xffffffff;
    h1 = (h1 + b) & 0xffffffff;
    h2 = (h2 + c) & 0xffffffff;
    h3 = (h3 + d) & 0xffffffff;
    h4 = (h4 + e) & 0xffffffff;
    h5 = (h5 + f) & 0xffffffff;
    h6 = (h6 + g) & 0xffffffff;
    h7 = (h7 + h) & 0xffffffff;
  }

  final out = Uint8List(32);
  final ob = ByteData.sublistView(out);
  ob.setUint32(0, h0);
  ob.setUint32(4, h1);
  ob.setUint32(8, h2);
  ob.setUint32(12, h3);
  ob.setUint32(16, h4);
  ob.setUint32(20, h5);
  ob.setUint32(24, h6);
  ob.setUint32(28, h7);
  return out
      .map((byte) => byte.toRadixString(16).toUpperCase().padLeft(2, '0'))
      .join(':');
}

String _extractCn(String dn) {
  final m = RegExp(r'(?:^|[,/])\s*CN=([^,/]+)').firstMatch(dn);
  return m?.group(1)?.trim() ?? dn;
}

/// Fallback TLS inspector using `dart:io` `SecureSocket` for mobile platforms
/// when native inspection isn't available.
Future<ServerCertificateInfo> inspectServerCertificateViaDart(
  String hostInput,
  int port, {
  String trustedFingerprint = '',
  Duration timeout = const Duration(seconds: 6),
}) async {
  final parsed = parseServerEndpointInput(hostInput, '$port', defaultPort: port);
  if (parsed == null) {
    return ServerCertificateInfo.failure(
      host: hostInput,
      port: port,
      code: 'invalid_endpoint',
      detail: 'Invalid host or port',
    );
  }
  final cleanHost = parsed.host.split('/').first.replaceAll('[', '').replaceAll(']', '');
  var systemTrusted = true;
  X509Certificate? captured;
  SecureSocket? socket;
  try {
    socket = await SecureSocket.connect(
      cleanHost,
      parsed.port,
      timeout: timeout,
      onBadCertificate: (cert) {
        systemTrusted = false;
        captured = cert;
        return true;
      },
    );
    captured ??= socket.peerCertificate;
  } on HandshakeException catch (e) {
    return ServerCertificateInfo.failure(
      host: parsed.host,
      port: parsed.port,
      code: 'tls_handshake_failed',
      detail: e.message,
    );
  } on SocketException catch (e) {
    return ServerCertificateInfo.failure(
      host: parsed.host,
      port: parsed.port,
      code: 'connection_failed',
      detail: e.message,
    );
  } on TimeoutException {
    return ServerCertificateInfo.failure(
      host: parsed.host,
      port: parsed.port,
      code: 'connection_failed',
      detail: 'Connection timed out',
    );
  } finally {
    await socket?.close().catchError((Object _) {});
  }

  final cert = captured;
  if (cert == null) {
    return ServerCertificateInfo.failure(
      host: parsed.host,
      port: parsed.port,
      code: 'tls_handshake_failed',
      detail: 'No peer certificate presented',
    );
  }

  final fp = sha256ColonHex(cert.der);
  final now = DateTime.now().toUtc();
  final expired = now.isAfter(cert.endValidity.toUtc());
  final notYetValid = now.isBefore(cert.startValidity.toUtc());
  final selfSigned = cert.subject == cert.issuer;
  final sans = extractX509SubjectAltNames(cert.der);
  final hostnameMatched = systemTrusted
      ? true
      : verifyCertificateEndpointSan(
          cert.der,
          parsed.host,
          preExtracted: sans,
        );
  final matchedPinned =
      trustedFingerprint.isNotEmpty &&
      trustedFingerprint.toUpperCase() == fp.toUpperCase();
  final trusted =
      systemTrusted ||
      (matchedPinned && hostnameMatched && !expired && !notYetValid);
  final subjectCn = _extractCn(cert.subject);
  final issuerCn = _extractCn(cert.issuer);
  final errorCode = trusted
      ? 'ok'
      : !hostnameMatched
      ? 'hostname_mismatch'
      : expired
      ? 'expired'
      : notYetValid
      ? 'not_yet_valid'
      : selfSigned
      ? 'self_signed'
      : 'untrusted_ca';

  return ServerCertificateInfo(
    ok: true,
    host: parsed.host,
    port: parsed.port,
    trusted: trusted,
    trustedBySystem: systemTrusted,
    trustedByCustomCa: !systemTrusted && matchedPinned && trusted,
    canTrust:
        !trusted &&
        hostnameMatched &&
        !expired &&
        !notYetValid &&
        cert.pem.isNotEmpty,
    verifyErrorCode: errorCode,
    verifyErrorDetail: describeCertificateErrorCode(errorCode),
    subjectCn: subjectCn,
    subject: cert.subject,
    issuerCn: issuerCn,
    issuer: cert.issuer,
    sha256Fingerprint: fp,
    notBefore: cert.startValidity.toUtc().toIso8601String(),
    notAfter: cert.endValidity.toUtc().toIso8601String(),
    sanDns: sans.dns,
    sanIps: sans.ips,
    isExpired: expired,
    isNotYetValid: notYetValid,
    isSelfSigned: selfSigned,
    hostnameMatched: hostnameMatched,
    chain: [
      ServerCertificateChainEntry(
        subjectCn: subjectCn,
        issuerCn: issuerCn,
        sha256Fingerprint: fp,
        isCa: selfSigned,
        notBefore: cert.startValidity.toUtc().toIso8601String(),
        notAfter: cert.endValidity.toUtc().toIso8601String(),
      ),
    ],
    trustPem: cert.pem,
  );
}

({List<String> dns, List<String> ips}) extractX509SubjectAltNames(
  Uint8List der,
) {
  // OID 2.5.29.17 (id-ce-subjectAltName): 06 03 55 1D 11
  const sanOid = [0x06, 0x03, 0x55, 0x1D, 0x11];
  final dns = <String>[];
  final ips = <String>[];
  for (var i = 0; i + sanOid.length + 2 < der.length; i++) {
    var matched = true;
    for (var j = 0; j < sanOid.length; j++) {
      if (der[i + j] != sanOid[j]) {
        matched = false;
        break;
      }
    }
    if (!matched) continue;
    var pos = i + sanOid.length;
    // Skip optional BOOLEAN critical flag (0x01 0x01 0x00|0xFF)
    if (pos + 2 < der.length && der[pos] == 0x01) {
      final boolTlv = _readDerTlv(der, pos);
      if (boolTlv == null) continue;
      pos = boolTlv.next;
    }
    // OCTET STRING wrapping GeneralNames SEQUENCE
    final extOctet = _readDerTlv(der, pos);
    if (extOctet == null || extOctet.tag != 0x04) continue;
    final seq = _readDerTlv(der, extOctet.valueStart);
    if (seq == null || seq.tag != 0x30 || seq.valueEnd > extOctet.valueEnd) {
      continue;
    }
    var cur = seq.valueStart;
    while (cur < seq.valueEnd) {
      final entry = _readDerTlv(der, cur);
      if (entry == null || entry.valueEnd > seq.valueEnd) break;
      if (entry.tag == 0x82) {
        // dNSName [2] IMPLICIT IA5String
        dns.add(
          String.fromCharCodes(
            der.sublist(entry.valueStart, entry.valueEnd),
          ).trim().toLowerCase(),
        );
      } else if (entry.tag == 0x87) {
        // iPAddress [7] IMPLICIT OCTET STRING
        final raw = der.sublist(entry.valueStart, entry.valueEnd);
        if (raw.length == 4 || raw.length == 16) {
          try {
            ips.add(InternetAddress.fromRawAddress(raw).address);
          } catch (_) {}
        }
      }
      cur = entry.next;
    }
    break;
  }
  return (dns: dns, ips: ips);
}

bool verifyCertificateEndpointSan(
  Uint8List der,
  String host, {
  ({List<String> dns, List<String> ips})? preExtracted,
}) {
  final clean = host.trim();
  final unwrapped = clean.startsWith('[') && clean.endsWith(']')
      ? clean.substring(1, clean.length - 1)
      : clean;
  if (unwrapped.isEmpty) return false;
  final sans = preExtracted ?? extractX509SubjectAltNames(der);
  final targetIp = InternetAddress.tryParse(unwrapped);
  if (targetIp != null) {
    for (final ipStr in sans.ips) {
      final candidate = InternetAddress.tryParse(ipStr);
      if (candidate != null &&
          candidate.rawAddress.length == targetIp.rawAddress.length) {
        var eq = true;
        for (var i = 0; i < candidate.rawAddress.length; i++) {
          if (candidate.rawAddress[i] != targetIp.rawAddress[i]) {
            eq = false;
            break;
          }
        }
        if (eq) return true;
      }
    }
    return false;
  }
  final lowerHost = unwrapped.toLowerCase();
  for (final pattern in sans.dns) {
    if (_matchDnsPattern(pattern.toLowerCase(), lowerHost)) return true;
  }
  return false;
}

bool _matchDnsPattern(String pattern, String host) {
  if (pattern == host) return true;
  if (!pattern.startsWith('*.')) return false;
  final suffix = pattern.substring(1); // '.example.com'
  if (!host.endsWith(suffix)) return false;
  final prefix = host.substring(0, host.length - suffix.length);
  return prefix.isNotEmpty && !prefix.contains('.');
}

({int tag, int valueStart, int valueEnd, int next})? _readDerTlv(
  Uint8List bytes,
  int offset,
) {
  if (offset + 2 > bytes.length) return null;
  final tag = bytes[offset];
  final firstLen = bytes[offset + 1];
  int len = 0;
  int valueStart = offset + 2;
  if ((firstLen & 0x80) == 0) {
    len = firstLen;
  } else {
    final numBytes = firstLen & 0x7F;
    if (numBytes == 0 || numBytes > 4 || offset + 2 + numBytes > bytes.length) {
      return null;
    }
    for (var i = 0; i < numBytes; i++) {
      len = (len << 8) | bytes[offset + 2 + i];
    }
    valueStart = offset + 2 + numBytes;
  }
  final valueEnd = valueStart + len;
  if (valueEnd > bytes.length) return null;
  return (tag: tag, valueStart: valueStart, valueEnd: valueEnd, next: valueEnd);
}
