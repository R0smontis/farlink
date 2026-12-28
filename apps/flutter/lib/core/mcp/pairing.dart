import 'dart:convert';
import 'dart:io';
import 'dart:typed_data';

enum AgentPermission {
  view('仅查看'),
  control('查看和操作'),
  terminal('操作与终端确认'),
  workspace('桌面与任务');

  const AgentPermission(this.label);
  final String label;
}

class PairingRequest {
  PairingRequest._(
    this.id,
    this.client,
    this.code,
    this.mode,
    this.expires,
    this._port,
    this._secret,
    this._proof,
  );

  final String id, client, code;
  final AgentPermission mode;
  final DateTime expires;
  final int _port;
  final String _secret, _proof;
  static final _requestName = RegExp(r'^request-([a-f0-9]{32})\.json$');
  static final _nonce = RegExp(r'^[a-f0-9]{64}$');
  static final _clientName = RegExp(
    r'^[\p{L}\p{N} ._()-]{1,48}$',
    unicode: true,
  );

  static Future<List<PairingRequest>> pending({Directory? root}) async {
    final home =
        Platform.environment[Platform.isWindows ? 'LOCALAPPDATA' : 'HOME'];
    if (root == null && (home == null || home.isEmpty)) return const [];
    final parent =
        root ??
        Directory(Platform.isWindows ? '$home/Farlink' : '$home/.farlink');
    final requests = Directory('${parent.path}/mcp');
    final found = <PairingRequest>[];
    try {
      for (final dir in [parent, requests]) {
        if (await FileSystemEntity.type(dir.path, followLinks: false) !=
            FileSystemEntityType.directory) {
          return const [];
        }
        if (!Platform.isWindows) {
          final mode = (await dir.stat()).mode;
          // Never trust a rendezvous that a different local account could write.
          if (mode & (dir == parent ? 0x12 : 0x3f) != 0) return const [];
        }
      }
      await for (final entry in requests.list(followLinks: false).take(128)) {
        if (entry is! File) continue;
        final name = _requestName.firstMatch(entry.uri.pathSegments.last);
        if (name == null) continue;
        try {
          final stat = await entry.stat();
          if (stat.type != FileSystemEntityType.file ||
              stat.size > 2048 ||
              (!Platform.isWindows && stat.mode & 0x3f != 0)) {
            continue;
          }
          final bytes = await entry
              .openRead(0, 2048)
              .fold<BytesBuilder>(BytesBuilder(), (b, c) => b..add(c));
          final json = jsonDecode(utf8.decode(bytes.takeBytes()));
          if (json case {
            'version': 1,
            'id': String id,
            'code': String code,
            'client': String client,
            'port': int port,
            'expires': int expiry,
            'mode': String mode,
            'secret': String secret,
            'proof': String proof,
          }) {
            final now = DateTime.now().millisecondsSinceEpoch;
            if (id != name.group(1) ||
                !RegExp(r'^\d{6}$').hasMatch(code) ||
                !_clientName.hasMatch(client) ||
                port < 1024 ||
                port > 65535 ||
                expiry <= now ||
                expiry > now + 120000 ||
                !_nonce.hasMatch(secret) ||
                !_nonce.hasMatch(proof) ||
                secret == proof) {
              continue;
            }
            final permission = AgentPermission.values
                .where((v) => v.name == mode)
                .firstOrNull;
            if (permission == null) continue;
            found.add(
              PairingRequest._(
                id,
                client,
                code,
                permission,
                DateTime.fromMillisecondsSinceEpoch(expiry),
                port,
                secret,
                proof,
              ),
            );
          }
        } on FormatException {
          continue;
        } on FileSystemException {
          continue;
        }
      }
    } on FileSystemException {
      return const [];
    }
    return found..sort((a, b) => a.expires.compareTo(b.expires));
  }

  /// Outbound only. Open a new channel only when the person viewing this
  /// session explicitly pairs it with the requesting local process.
  Future<Socket> connect(
    AgentPermission grant,
    String device,
    DateTime until,
  ) async {
    if (!DateTime.now().isBefore(expires) || grant.index > mode.index) {
      throw StateError('invalid_grant');
    }
    final socket = await Socket.connect(
      InternetAddress.loopbackIPv4,
      _port,
      timeout: const Duration(seconds: 2),
    );
    try {
      socket.setOption(SocketOption.tcpNoDelay, true);
      socket.add(
        utf8.encode(
          '${jsonEncode({'version': 1, 'id': id, 'secret': _secret, 'device': device, 'granted': grant.name, 'expires': until.millisecondsSinceEpoch})}\n',
        ),
      );
      return socket;
    } catch (_) {
      socket.destroy();
      rethrow;
    }
  }

  bool verifies(Map<String, dynamic> hello) =>
      hello['ok'] == true && hello['proof'] == _proof;
}

/// Split at LF before decoding UTF-8. Network chunks can split both code
/// points and messages. Bound the partial line, including during handshake.
Stream<Map<String, dynamic>> agentMessages(Stream<List<int>> stream) async* {
  final bytes = BytesBuilder(copy: false);
  await for (final chunk in stream) {
    var start = 0;
    while (start < chunk.length) {
      final line = chunk.indexOf(10, start);
      final end = line < 0 ? chunk.length : line;
      if (bytes.length + end - start > 65536) {
        throw const FormatException('oversized_request');
      }
      bytes.add(chunk.sublist(start, end));
      if (line < 0) break;
      final value = jsonDecode(utf8.decode(bytes.takeBytes()));
      if (value is! Map<String, dynamic>) {
        throw const FormatException('invalid_request');
      }
      yield value;
      start = end + 1;
    }
  }
}
