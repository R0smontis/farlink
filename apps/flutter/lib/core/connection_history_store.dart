import 'dart:convert';
import 'dart:ffi';
import 'dart:io';
import 'dart:math';

import 'package:ffi/ffi.dart';
import 'package:flutter/foundation.dart';
import 'package:path_provider/path_provider.dart';

import 'server_certificate.dart';

final _spaces = RegExp(r'\s+');
final _stableId = RegExp(r'^[A-Za-z0-9_-]{1,128}$');
final _privateText = RegExp(
  r'[\x00-\x1f\x7f\u202a-\u202e\u2066-\u2069:/\\@]|'
  r'(?:\d{1,3}\s*\.\s*){3}\d{1,3}|密码|password|passcode|token\s*=',
  caseSensitive: false,
);

/// Transport keys, credentials and connection details must never become IDs.
String historyDeviceId(String raw) {
  final id = raw.replaceAll(_spaces, '');
  return _stableId.hasMatch(id) ? id : '';
}

bool isHistoryLabel(String text) =>
    text.trim().isNotEmpty && !_privateText.hasMatch(text);

@immutable
class ConnectionHistoryEntry {
  const ConnectionHistoryEntry({
    required this.id,
    required this.name,
    required this.incoming,
    required this.kind,
    required this.start,
    this.end,
  });

  final String id;
  final String name;
  final bool incoming;
  final String kind;
  final int start;
  final int? end;

  String get typeLabel => switch (kind) {
    'control' => '远程控制',
    'watch' => '仅观看',
    'files' => '文件传输',
    'display' => '无线副屏',
    _ => '远程工具',
  };

  bool matches(String query, int direction) {
    if (direction != 0 && direction != (incoming ? 2 : 1)) return false;
    final text = query.trim().toLowerCase();
    return text.isEmpty ||
        name.toLowerCase().contains(text) ||
        id.toLowerCase().contains(text.replaceAll(_spaces, ''));
  }

  Map<String, Object> toJson({int? checkpoint}) => {
    'id': id,
    'name': name,
    'incoming': incoming,
    'kind': kind,
    'start': start,
    if (end != null) 'end': end!,
    if (checkpoint != null) ...{
      'end': max(start, checkpoint),
      'checkpoint': true,
    },
  };

  static ConnectionHistoryEntry _decode(Object? raw) {
    if (raw
        case {
          'id': final String id,
          'name': final String name,
          'incoming': final bool incoming,
          'kind': final String kind,
          'start': final int start,
          'end': final int end,
        }
        when historyDeviceId(id) == id &&
            isHistoryLabel(name) &&
            name.runes.length <= 96 &&
            const {
              'control',
              'watch',
              'files',
              'tool',
              'display',
            }.contains(kind) &&
            start > 0 &&
            end >= start &&
            end <= 8640000000000000) {
      return ConnectionHistoryEntry(
        id: id,
        name: name,
        incoming: incoming,
        kind: kind,
        start: start,
        end: end,
      );
    }
    throw const FormatException('Invalid connection history entry');
  }
}

/// One archive per account and pair of services. The queue is shared so a
/// rapid A → B → A switch cannot reload A ahead of its final checkpoint.
class ConnectionHistoryStore extends ChangeNotifier {
  ConnectionHistoryStore({
    required String scope,
    required this.preview,
    Future<Directory> Function()? supportDirectory,
  }) : _directory = supportDirectory ?? getApplicationSupportDirectory,
       _digest = sha256ColonHex(
         utf8.encode(scope),
       ).replaceAll(':', '').toLowerCase();

  static const limit = 200;
  static Future<void>? _tail;
  final Future<Directory> Function() _directory;
  final String _digest;
  final bool preview;
  bool _loaded = false;
  bool _readFailed = false;
  String _warning = '';
  List<ConnectionHistoryEntry> _live = const [];
  List<ConnectionHistoryEntry> _ended = const [];
  int _observedAt = 0;

  bool get loading => !_loaded;
  String get warning => _warning;
  bool get canClear => _loaded && (_readFailed || _ended.isNotEmpty);
  List<ConnectionHistoryEntry> get rows => [..._live, ..._ended];

  Future<void> _enqueue(Future<void> Function() operation) {
    final job = (_tail ?? Future<void>.value()).then((_) async {
      await operation();
      notifyListeners();
    });
    _tail = job;
    return job.whenComplete(() {
      if (identical(_tail, job)) _tail = null;
    });
  }

  Future<void> update({
    required List<ConnectionHistoryEntry> live,
    required List<ConnectionHistoryEntry> finished,
    required int now,
    bool persist = true,
  }) => _enqueue(() async {
    if (!_loaded) {
      if (!preview) await _load(live);
      _loaded = true;
    }
    _observedAt = now;
    _live = [...live]..sort((a, b) => b.start.compareTo(a.start));
    if (finished.isNotEmpty) {
      _ended = ([
        ...finished,
        ..._ended,
      ]..sort((a, b) => b.end!.compareTo(a.end!))).take(limit).toList();
    }
    if (persist && !_readFailed) await _save();
  });

  /// Use object identity so two similar sessions can be deleted separately,
  /// even if a new connection arrives while the confirmation is open.
  Future<void> delete(ConnectionHistoryEntry row) => _enqueue(() async {
    if (row.end == null || !_ended.contains(row)) return;
    final previous = _ended;
    _ended = [..._ended]..remove(row);
    if (!_readFailed && !await _save()) {
      _ended = previous;
      _warning = '删除失败，请检查本地存储权限';
    }
  });

  Future<void> clear() => _enqueue(() async {
    final previous = _ended;
    _ended = const [];
    if (await _save()) {
      _readFailed = false;
    } else {
      _ended = previous;
      _warning = '清空失败，请检查本地存储权限';
    }
  });

  Future<File> _file({required bool create}) async {
    final root = await _directory();
    final dir = Directory('${root.path}/ConnectionHistory');
    var type = await FileSystemEntity.type(dir.path, followLinks: false);
    if (type == FileSystemEntityType.notFound && create) {
      await dir.create(recursive: true);
      type = await FileSystemEntity.type(dir.path, followLinks: false);
    }
    if (type == FileSystemEntityType.directory) {
      _restrict(dir.path, 0x1c0); // 0700
    } else if (create || type != FileSystemEntityType.notFound) {
      throw const FileSystemException();
    }
    return File('${dir.path}/v1-$_digest.json');
  }

  Future<void> _load(List<ConnectionHistoryEntry> live) async {
    try {
      final file = await _file(create: false);
      final type = await FileSystemEntity.type(file.path, followLinks: false);
      if (type == FileSystemEntityType.notFound) return;
      if (type != FileSystemEntityType.file || await file.length() > 1048576) {
        throw const FormatException();
      }
      final data = jsonDecode(await file.readAsString());
      if (data is! List || data.length > limit) throw const FormatException();
      final restored = <ConnectionHistoryEntry>[];
      for (final raw in data) {
        final entry = ConnectionHistoryEntry._decode(raw);
        // A surviving core can report the same connection on reattachment.
        if (raw['checkpoint'] == true &&
            live.any(
              (row) =>
                  row.id == entry.id &&
                  row.incoming == entry.incoming &&
                  (row.start - entry.start).abs() < 1000,
            )) {
          continue;
        }
        restored.add(entry);
      }
      _ended = restored..sort((a, b) => b.end!.compareTo(a.end!));
    } on Exception {
      _readFailed = true;
      _warning = '无法读取本地记录，新记录暂存于内存';
    }
  }

  Future<bool> _save() async {
    if (preview) return true;
    File? temporary;
    try {
      final empty = _live.isEmpty && _ended.isEmpty;
      final file = await _file(create: !empty);
      final type = await FileSystemEntity.type(file.path, followLinks: false);
      if (type != FileSystemEntityType.file &&
          type != FileSystemEntityType.notFound) {
        throw const FileSystemException();
      }
      if (empty) {
        if (type == FileSystemEntityType.file) await file.delete();
      } else {
        final data = [
          for (final row in _live) row.toJson(checkpoint: _observedAt),
          for (final row in _ended) row.toJson(),
        ];
        // Create a private sibling and flush it before replacing the archive.
        temporary = await File(
          '${file.path}.${Random.secure().nextInt(1 << 32)}.tmp',
        ).create(exclusive: true);
        _restrict(temporary.path, 0x180); // 0600
        await temporary.writeAsString(
          jsonEncode(data.take(limit).toList()),
          flush: true,
        );
        await temporary.rename(file.path);
      }
      _warning = '';
      return true;
    } on Exception {
      _warning = '无法保存到本机，新记录暂存于内存';
      try {
        await temporary?.delete();
      } on FileSystemException {
        // Keep the original archive intact even if cleanup fails.
      }
      return false;
    }
  }
}

// Windows inherits the user's application-data ACL. Mobile support folders
// are already private app containers. Linux can have a permissive umask.
void _restrict(String path, int mode) {
  if (!Platform.isLinux) return;
  final chmod = DynamicLibrary.process()
      .lookupFunction<
        Int32 Function(Pointer<Utf8>, Uint32),
        int Function(Pointer<Utf8>, int)
      >('chmod');
  final bytes = path.toNativeUtf8();
  try {
    if (chmod(bytes, mode) != 0) throw const FileSystemException();
  } finally {
    malloc.free(bytes);
  }
}
