part of 'file_transfer_dialog.dart';

Future<void> showAndroidFileTransfer(
  BuildContext context,
  FarlinkController controller, {
  DeviceEntry? device,
  RemoteSessionState? session,
  String password = '',
  bool remember = false,
}) => Navigator.of(context).push<void>(
  MobileSecondaryPageRoute<void>(
    builder: (_) => _AndroidFilePage(
      name: device?.displayName ?? session!.displayName,
      open: (onEvent) => controller.openAndroidFiles(
        device: device,
        session: session,
        password: password,
        remember: remember,
        onEvent: onEvent,
      ),
    ),
  ),
);

class _AndroidFilePage extends StatefulWidget {
  const _AndroidFilePage({required this.name, required this.open});
  final String name;
  final Future<AndroidFileLink?> Function(ValueChanged<Map<String, dynamic>>) open;

  @override
  State<_AndroidFilePage> createState() => _AndroidFilePageState();
}

class _AndroidFilePageState extends State<_AndroidFilePage> {
  AndroidFileLink? _link;
  VoidCallback? _historyClose;
  bool _closed = false;
  String _path = '', _parent = '', _next = '', _message = '正在连接设备…';
  bool _busy = true, _readyToSave = false;
  final _rows = <Map<String, dynamic>>[];

  @override
  void initState() {
    super.initState();
    unawaited(_connect());
  }

  Future<void> _connect() async {
    final link = await widget.open(_event);
    if (!mounted || _closed) {
      await link?.close();
      return;
    }
    _link = link;
    if (link == null) {
      setState(() {
        _message = '连接失败，请检查访问密码和被控端文件传输权限';
        _busy = false;
      });
      return;
    }
    if (link.independentDevice case final device?) {
      _historyClose = ConnectionHistory.androidFilesOpened(device);
    }
    await _command('filesList');
  }

  void _disconnect() {
    _closed = true;
    _historyClose?.call();
    _historyClose = null;
    final link = _link;
    _link = null;
    unawaited(link?.close());
  }

  @override
  void dispose() {
    _disconnect();
    super.dispose();
  }

  Future<void> _command(String action, {String path = '', String cursor = ''}) async {
    final link = _link;
    if (link == null) return;
    setState(() {
      _busy = true;
      _message = switch (action) {
        'filesList' => '正在读取目录…',
        'filesUpload' => '请选择要发送的文件',
        'filesSave' => '请选择保存位置',
        _ => '正在请求下载…',
      };
    });
    final ok = await link.command(action, {'path': path, 'cursor': cursor});
    if (!ok && mounted && _link == link) {
      setState(() {
        _message = '无法执行文件操作，请检查连接或系统文件选择器';
        _busy = false;
      });
    }
  }

  void _event(Map<String, dynamic> event) {
    if (!mounted || _closed) return;
    setState(() {
      if (event['closed'] == true) {
        _message = '文件传输连接已断开';
        _busy = false;
        _readyToSave = false;
        _disconnect();
      } else if (event['listing'] case final String json) {
        _busy = false;
        _message = '目录数据无效，请刷新';
        final page = jsonDecode(json);
        if (page case {
          'entries': final List entries,
          'path': final String path,
          'parent': final String parent,
        }) {
          final offset = page['offset'] ?? 0;
          if (offset == 0) {
            _rows.clear();
          } else if (path != _path || offset != _rows.length) {
            return;
          }
          _path = path;
          _parent = parent;
          _next = page['next'] is String ? page['next'] as String : '';
          _rows.addAll(entries.whereType<Map<String, dynamic>>().where(
            (item) => item['name'] is String && item['directory'] is bool,
          ));
          _message = _rows.isEmpty ? '此目录为空' : '';
        }
      } else if (event['progress'] case final num value) {
        _message = '${(value * 100).floor()}% · ${event['name']}';
      } else {
        _busy = false;
        _message = event['message'] as String? ?? '';
        _readyToSave = event['readyToSave'] == true;
      }
    });
  }

  String _entryPath(Map<String, dynamic> item) {
    if (item['path'] case final String explicit) return explicit;
    final separator = _path.startsWith('/') ? '/' : '\\';
    return '$_path${_path.endsWith(separator) ? '' : separator}${item['name']}';
  }

  @override
  Widget build(BuildContext context) {
    final colors = FarlinkTokens.of(context);
    final enabled = _link != null && !_busy;
    final roots = _path == '@roots';
    final canSubmit = enabled && (_readyToSave || (!roots && _path.isNotEmpty));
    return MobileSecondaryPageScaffold(
      title: '文件传输 · ${widget.name}',
      scrollable: false,
      actions: [
        ShadButton.ghost(
          onPressed: enabled ? () => _command('filesList', path: _path) : null,
          child: const Icon(LucideIcons.refreshCw, size: 18, semanticLabel: '刷新'),
        ),
      ],
      footer: Column(crossAxisAlignment: CrossAxisAlignment.stretch, children: [
        if (_message.isNotEmpty) Padding(
          padding: const EdgeInsets.only(bottom: 8),
          child: Text(_message, maxLines: 2, overflow: TextOverflow.ellipsis),
        ),
        ShadButton(
          key: const ValueKey('ft-mobile-submit'),
          height: 44,
          enabled: canSubmit,
          onPressed: !canSubmit ? null : _readyToSave
              ? () => _command('filesSave')
              : () => _command('filesUpload', path: _path),
          child: Text(_readyToSave ? '保存到手机' : '发送文件到此目录'),
        ),
      ]),
      child: Column(children: [
        Row(children: [
          ShadButton.ghost(
            onPressed: enabled && !roots ? () => _command('filesList',
                path: _parent.isEmpty || _parent == _path ? '@roots' : _parent) : null,
            child: const Icon(LucideIcons.arrowUp, size: 18, semanticLabel: '上一级'),
          ),
          Expanded(child: Text(roots ? '磁盘' : _path, maxLines: 2, overflow: TextOverflow.ellipsis)),
          ShadButton.ghost(
            onPressed: enabled ? () => _command('filesList', path: '@roots') : null,
            child: const Text('磁盘'),
          ),
        ]),
        Expanded(child: ListView.builder(
          key: ValueKey(_path),
          itemCount: _rows.length + (_next.isEmpty ? 0 : 1),
          itemBuilder: (context, index) {
            if (index == _rows.length) {
              return ShadButton.outline(
                onPressed: enabled ? () => _command('filesList', path: _path, cursor: _next) : null,
                child: const Text('加载更多'),
              );
            }
            final item = _rows[index];
            final folder = item['directory'] == true;
            final canOpen = enabled && (folder || (!_readyToSave && item['link'] != true));
            return GestureDetector(
              behavior: HitTestBehavior.opaque,
              onTap: canOpen ? () => _command(folder ? 'filesList' : 'filesDownload',
                  path: _entryPath(item)) : null,
              child: Container(
                padding: const EdgeInsets.symmetric(horizontal: 16, vertical: 14),
                decoration: BoxDecoration(color: colors.cardBg,
                    border: Border(bottom: BorderSide(color: colors.separator))),
                child: Row(children: [
                  Icon(folder ? LucideIcons.folder : LucideIcons.file, size: 20,
                      color: folder ? colors.brandBlue : colors.textMuted),
                  const SizedBox(width: 12),
                  Expanded(child: Text(item['name'] as String, maxLines: 2,
                      overflow: TextOverflow.ellipsis)),
                  if (!folder && item['size'] is int)
                    Text(_formatSize(item['size'] as int), style: TextStyle(color: colors.textMuted)),
                  const SizedBox(width: 8),
                  Icon(folder ? LucideIcons.chevronRight : LucideIcons.download,
                      semanticLabel: folder ? '打开' : '下载', size: 17,
                      color: canOpen ? colors.brandBlue : colors.textMuted),
                ]),
              ),
            );
          },
        )),
      ]),
    );
  }
}
