import 'package:farlink_app/core/farlink_ffi.dart';

// File metadata only. No operation on this tree opens a file on either machine.
class _Entry {
  _Entry.file(this.bytes);
  _Entry.folder([this.entries = const {}]) : bytes = 0 {
    entries = Map.of(entries!);
  }

  final int bytes;
  Map<String, _Entry>? entries;
  int get size => entries?.values.fold<int>(0, (v, e) => v + e.size) ?? bytes;

  _Entry duplicate() => entries == null
      ? _Entry.file(bytes)
      : _Entry.folder(entries!.map((name, e) => MapEntry(name, e.duplicate())));

  Map<String, dynamic> describe(String name) => {
    'name': name,
    'directory': entries != null,
    'size': bytes,
    'link': false,
    'modified': '2026-12-25 15:45:00',
  };
}

class _Drive {
  _Drive(this.windows) {
    final desktop = _Entry.folder({
      '演示素材': _Entry.folder({
        '主视觉.png': _Entry.file(2600000),
        '说明.txt': _Entry.file(860),
      }),
      '屏幕录像': _Entry.folder({'远程桌面.mov': _Entry.file(98000000)}),
      '使用说明.pdf': _Entry.file(4700000),
      '项目备份.7z': _Entry.file(524288000),
      '桌面.png': _Entry.file(1620000),
    });
    final home = _Entry.folder({
      'Desktop': desktop,
      'Downloads': _Entry.folder({
        '图标资源': _Entry.folder({'预览.png': _Entry.file(462300)}),
        '项目截图': _Entry.folder({'桌面端.png': _Entry.file(1800000)}),
        '发布说明.pdf': _Entry.file(4200000),
        '设计稿.zip': _Entry.file(175000000),
        '界面预览.png': _Entry.file(3600000),
        '测试清单.md': _Entry.file(5340),
      }),
      'Documents': _Entry.folder({'会议记录.pdf': _Entry.file(5242880)}),
      'Pictures': _Entry.folder({'壁纸.png': _Entry.file(7350000)}),
    });
    tree = _Entry.folder({
      'Users': _Entry.folder({'Demo': home}),
    });
  }

  final bool windows;
  late final _Entry tree;
  String get separator => windows ? '\\' : '/';
  String get root => windows ? 'C:\\' : '/';
  String get home => join(join(root, 'Users'), 'Demo');
  String join(String path, String name) =>
      path.endsWith(separator) ? '$path$name' : '$path$separator$name';

  _Entry? lookup(String path) {
    if (!path.startsWith(root)) return null;
    _Entry? node = tree;
    for (final name in path.substring(root.length).split(separator)) {
      if (name.isNotEmpty) node = node?.entries?[name];
    }
    return node;
  }

  Map<String, dynamic> list(String path) {
    if (path == '@roots') {
      return {
        'ok': true,
        'path': path,
        'parent': '',
        'entries': [
          {
            ...tree.describe(windows ? '本地磁盘 (C:)' : 'Macintosh HD'),
            'path': root,
          },
        ],
      };
    }
    if (path == '@quick_access') {
      return {
        'ok': true,
        'entries': [
          for (final (kind, name, label) in const [
            ('desktop', 'Desktop', '桌面'),
            ('downloads', 'Downloads', '下载'),
            ('documents', 'Documents', '文稿'),
            ('pictures', 'Pictures', '图片'),
          ])
            {'kind': kind, 'name': label, 'path': join(home, name)},
        ],
      };
    }
    if (windows) path = path.replaceAll('/', separator);
    final entries = lookup(path)?.entries;
    if (entries == null) return {'ok': false, 'error': 'directory_unavailable'};
    final end = path.lastIndexOf(separator);
    return {
      'ok': true,
      'path': path,
      'parent': path == root
          ? ''
          : end < root.length
          ? root
          : path.substring(0, end),
      'entries': [for (final e in entries.entries) e.value.describe(e.key)],
    };
  }
}

class _Transfer {
  _Transfer(
    this.id,
    this.name,
    this.entry,
    this.folder,
    this.download, {
    this.paused = false,
    this.bytes = 0,
  });
  final int id;
  final String name;
  final _Entry entry;
  final Map<String, _Entry> folder;
  final bool download;
  int bytes;
  bool paused;
  bool cancelled = false;
  bool get complete => bytes >= entry.size;
  int get speed => paused || cancelled || complete ? 0 : 8000000;

  void advance(int elapsed) {
    if (speed == 0) return;
    bytes = (bytes + speed * elapsed ~/ 1000).clamp(0, entry.size);
    if (complete) folder[name] = entry;
  }

  FarlinkFileTransferTask snapshot() => FarlinkFileTransferTask(
    id: id,
    name: name,
    size: entry.size,
    transferred: bytes,
    rateBps: speed * 8,
    receiving: download,
    paused: paused,
    status: cancelled
        ? 'cancelled'
        : complete
        ? 'completed'
        : download
        ? 'receiving'
        : 'sending',
  );
}

class PreviewFiles
    implements FarlinkFileTransferClient, FarlinkFileThumbnailClient {
  PreviewFiles({
    required bool windows,
    bool localWindows = false,
    this.thumbnail = '',
    int Function()? milliseconds,
  }) : _local = _Drive(localWindows),
       _remote = _Drive(windows),
       _milliseconds =
           milliseconds ?? (() => DateTime.now().millisecondsSinceEpoch) {
    final folder = _local.lookup(localStart)!.entries!;
    _jobs.addAll([
      _Transfer(
        1,
        '会议记录.pdf',
        _Entry.file(5242880),
        folder,
        true,
        bytes: 5242880,
      ),
      _Transfer(
        2,
        '开发环境.zip',
        _Entry.file(536870912),
        _remote.lookup(remoteStart)!.entries!,
        false,
        bytes: 31700000,
      ),
      _Transfer(
        3,
        '视频素材.mov',
        _Entry.file(180000000),
        folder,
        true,
        paused: true,
        bytes: 36000000,
      ),
    ]);
    folder['会议记录.pdf'] = _jobs.first.entry;
    _last = _milliseconds();
  }

  final _Drive _local;
  final _Drive _remote;
  String get localStart => _local.join(_local.home, 'Downloads');
  String get remoteStart => _remote.join(_remote.home, 'Desktop');
  final String thumbnail;
  final int Function() _milliseconds;
  late int _last;
  final _jobs = <_Transfer>[];
  final _events = <FarlinkFileBrowserEvent>[];
  final _visible = <bool, String>{};
  final _changed = <bool>{};
  int _id = 4;

  @override
  void open() {
    _events.clear();
    _visible.clear();
    _changed.clear();
    _advance();
  }

  void _advance() {
    final now = _milliseconds();
    for (final job in _jobs) {
      final moving = job.speed > 0;
      job.advance((now - _last).clamp(0, 3600000));
      if (moving && job.complete) _invalidate(job);
    }
    _last = now;
  }

  @override
  FarlinkFileTransferSnapshot poll() {
    _advance();
    for (final local in _changed) {
      final path = _visible[local];
      if (path == null) continue;
      _events.add(
        FarlinkFileBrowserEvent(
          id: 0,
          result: {
            'ok': true,
            'message': 'directory_changed',
            'local': local,
            'path': path,
          },
        ),
      );
    }
    _changed.clear();
    final events = List.of(_events);
    _events.clear();
    return FarlinkFileTransferSnapshot(
      connected: true,
      authorized: true,
      pauseSupported: true,
      browserSupported: true,
      generation: 1,
      tasks: [for (final job in _jobs) job.snapshot()],
      events: events,
    );
  }

  int _reply(Map<String, dynamic> result) {
    final id = _id++;
    _events.add(FarlinkFileBrowserEvent(id: id, result: result));
    return id;
  }

  @override
  int list(String path, {required bool local}) {
    final result = (local ? _local : _remote).list(
      path.isEmpty ? (local ? localStart : remoteStart) : path,
    );
    if (path != '@roots' && path != '@quick_access' && result['ok'] == true) {
      _visible[local] = result['path'] as String;
    }
    return _reply(result);
  }

  void _invalidate(_Transfer job) {
    final local = job.download;
    final path = _visible[local];
    if (path != null &&
        identical(
          (local ? _local : _remote).lookup(path)?.entries,
          job.folder,
        )) {
      _changed.add(local);
    }
  }

  @override
  void cancelList(int id) => _events.removeWhere((e) => e.id == id);

  @override
  int? thumbnails(List<String> paths, {required bool local, int size = 96}) {
    if (thumbnail.isEmpty) return null;
    return _reply({
      'ok': true,
      'items': [
        for (final path in paths.where((p) => p.endsWith('.png')))
          {'path': path, 'mime': 'image/png', 'data_b64': thumbnail},
      ],
    });
  }

  @override
  int mkdir(String path, String name, {required bool local}) {
    final folder = (local ? _local : _remote).lookup(path)?.entries;
    if (folder == null) {
      return _reply({'ok': false, 'error': 'directory_unavailable'});
    }
    if (folder.containsKey(name)) {
      return _reply({'ok': false, 'error': 'already_exists'});
    }
    if (name.isEmpty || name.contains(RegExp(r'[/\\]'))) {
      return _reply({'ok': false, 'error': 'invalid_name'});
    }
    folder[name] = _Entry.folder();
    return _reply({'ok': true, 'parent': path, 'name': name});
  }

  @override
  void copy(List<String> paths, String destination, {required bool download}) {
    _advance();
    final source = download ? _remote : _local;
    final target = download ? _local : _remote;
    final folder = target.lookup(destination)?.entries;
    if (folder == null) {
      throw const FarlinkFileTransferException('directory_unavailable');
    }
    for (final path in paths) {
      final entry = source.lookup(path)?.duplicate();
      if (entry == null) {
        throw const FarlinkFileTransferException('file_unreadable');
      }
      final name = path.split(source.separator).last;
      final task = _Transfer(_id++, name, entry, folder, download);
      _jobs.insert(0, task);
      if (task.complete) {
        folder[name] = entry;
        _invalidate(task);
      }
    }
    _events.add(
      const FarlinkFileBrowserEvent(
        id: 0,
        result: {'ok': true, 'message': 'queued'},
      ),
    );
  }

  @override
  void send(String path) => copy([path], remoteStart, download: false);

  @override
  void cancel(int id) {
    _advance();
    final job = _jobs.firstWhere((t) => t.id == id);
    if (!job.complete) job.cancelled = true;
  }

  @override
  void setPaused(int id, bool paused) {
    _advance();
    final job = _jobs.firstWhere((t) => t.id == id);
    if (!job.complete && !job.cancelled) job.paused = paused;
  }
}
