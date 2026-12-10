import 'dart:async';
import 'dart:math' as math;

import 'package:flutter/widgets.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/farlink_controller.dart';
import '../../core/farlink_ffi.dart';
import '../../core/farlink_models.dart';
import '../../theme/farlink_theme.dart';

final _visibleFileTransfers = <String>{};

/// Opens the production desktop file engine for an existing session. This does
/// not create another core or grant consent before the local user accepts.
Future<void> showFileTransferDialog(
  BuildContext context, {
  required FarlinkController controller,
  required RemoteSessionState session,
}) async {
  final client = FarlinkCoreFfi.activeInstance?.fileTransfers(session.remoteId);
  final String? unavailable;
  if (!session.isConnected) {
    unavailable = '请先连接设备，再打开文件传输。';
  } else if (session.watchOnly || session.viewOnlyLocked) {
    unavailable = '仅观看连接不能传输文件。请使用已授权的控制连接。';
  } else if (!controller.hasLiveCore || client == null) {
    unavailable = '此窗口需要带文件传输接口的 Flutter 桌面核心。当前核心或移动端未提供该接口。';
  } else {
    unavailable = null;
  }
  if (unavailable != null) {
    await showShadDialog<void>(
      context: context,
      builder: (context) => ShadDialog(
        title: const Text('文件传输不可用'),
        description: Text(unavailable!),
        actions: [
          ShadButton(
            onPressed: () => Navigator.of(context).pop(),
            child: const Text('关闭'),
          ),
        ],
      ),
    );
    return;
  }
  // FileBrowser events are drained per peer. Never let two windows compete for
  // the same peer's directory replies or transfer preparation errors.
  if (!_visibleFileTransfers.add(session.remoteId)) return;
  try {
    final reduceMotion = MediaQuery.disableAnimationsOf(context);
    await showShadDialog<void>(
      context: context,
      barrierDismissible: false,
      animateIn: reduceMotion ? const [] : null,
      animateOut: reduceMotion ? const [] : null,
      builder: (_) => FileTransferDialog(
        client: client!,
        peerName: session.displayName.isEmpty
            ? session.remoteId
            : session.displayName,
      ),
    );
  } finally {
    _visibleFileTransfers.remove(session.remoteId);
  }
}

/// A real local chooser, compatible-peer browser and transfer task window.
/// The client owns the connection; closing this widget does not stop transfers.
class FileTransferDialog extends StatefulWidget {
  const FileTransferDialog({
    super.key,
    required this.client,
    required this.peerName,
  });

  final FarlinkFileTransferClient client;
  final String peerName;

  @override
  State<FileTransferDialog> createState() => _FileTransferDialogState();
}

class _FileTransferDialogState extends State<FileTransferDialog> {
  final _local = _DirectoryPane();
  final _remote = _DirectoryPane();
  Timer? _pollTimer;
  FarlinkFileTransferSnapshot? _snapshot;
  bool _consented = false;
  bool _grantInvalid = false;
  bool _operationPending = false;
  String? _error;
  String? _notice;

  bool get _ready =>
      _consented &&
      !_grantInvalid &&
      (_snapshot?.connected ?? false) &&
      (_snapshot?.authorized ?? false);
  bool get _browserSupported => _snapshot?.browserSupported ?? false;

  @override
  void dispose() {
    _pollTimer?.cancel();
    for (final pane in [_local, _remote]) {
      if (_ready && pane.requestId != 0) {
        try {
          widget.client.cancelList(pane.requestId);
        } on FarlinkFileTransferException {
          // A disconnect may already have withdrawn this listing's generation.
        }
      }
      pane.pathInput.dispose();
    }
    super.dispose();
  }

  void _open() {
    try {
      widget.client.open();
      final snapshot = widget.client.poll();
      setState(() {
        _consented = true;
        _snapshot = snapshot;
        _error = null;
      });
      if (!_ready) {
        setState(() => _error = '连接已失效或权限已撤回，请重新连接后再授权。');
        return;
      }
      _load(_local, local: true, path: '');
      if (_browserSupported) _load(_remote, local: false, path: '');
      _pollTimer = Timer.periodic(
        const Duration(milliseconds: 250),
        (_) => _poll(),
      );
    } catch (error) {
      setState(() => _error = _transferError(error));
    }
  }

  void _load(_DirectoryPane pane, {required bool local, required String path}) {
    if (!_ready) return;
    try {
      if (pane.requestId != 0) widget.client.cancelList(pane.requestId);
      final requestId = widget.client.list(path, local: local);
      setState(() {
        pane.requestId = requestId;
        pane.loading = true;
        pane.pathInput.text = path;
        pane.entries = const [];
        pane.selected.clear();
        pane.error = null;
        _error = null;
      });
    } catch (error) {
      setState(() {
        pane.loading = false;
        pane.requestId = 0;
        pane.error = _transferError(error);
      });
    }
  }

  void _applyListing(_DirectoryPane pane, Map<String, dynamic> result) {
    if (result['loading'] == true) return;
    pane.loading = false;
    pane.requestId = 0;
    if (result['ok'] != true) {
      pane.error = _transferError(
        FarlinkFileTransferException(result['error'] as String),
      );
      pane.path = '';
      return;
    }
    pane.path = result['path'] as String;
    pane.parent = result['parent'] as String;
    pane.pathInput.text = pane.path;
    pane.entries = (result['entries'] as List<dynamic>)
        .map(
          (entry) =>
              _FileEntry.fromJson(pane.path, entry as Map<String, dynamic>),
        )
        .toList();
    pane.error = null;
  }

  void _invalidateGrant(String error) {
    _grantInvalid = true;
    _operationPending = false;
    _error = error;
    _notice = null;
    _pollTimer?.cancel();
    for (final pane in [_local, _remote]) {
      pane.requestId = 0;
      pane.loading = false;
      pane.path = pane.parent = '';
      pane.pathInput.clear();
      pane.entries = const [];
      pane.selected.clear();
      pane.error = null;
    }
  }

  void _poll() {
    if (!mounted) return;
    try {
      final previous = _snapshot;
      final snapshot = widget.client.poll();
      setState(() {
        _snapshot = snapshot;
        if (!snapshot.connected ||
            !snapshot.authorized ||
            snapshot.generation != previous?.generation) {
          _invalidateGrant('连接已断开、变为仅观看或授权已失效。请关闭此窗口，重新连接后再授权。');
          return;
        }
        for (final event in snapshot.events) {
          if (_local.requestId != 0 && event.id == _local.requestId) {
            _applyListing(_local, event.result);
          } else if (_remote.requestId != 0 && event.id == _remote.requestId) {
            _applyListing(_remote, event.result);
          } else if (event.id == 0) {
            if (event.result['ok'] == false) {
              _operationPending = false;
              _error = _transferError(
                FarlinkFileTransferException(event.result['error'] as String),
              );
            } else if (event.result['message'] == 'queued') {
              _operationPending = false;
              _notice = '文件已加入传输队列，进度以下方实际收发字节为准。';
            }
          }
        }
      });
      // Host information can arrive just after the window was opened. The
      // existing explicit consent still applies to this same connection only.
      if (_ready &&
          snapshot.browserSupported &&
          !(previous?.browserSupported ?? false)) {
        widget.client.open();
        _load(_remote, local: false, path: '');
      }
    } catch (error) {
      setState(() => _invalidateGrant(_transferError(error)));
    }
  }

  void _copy({required bool download, List<_FileEntry>? dragged}) {
    if (!_ready || _operationPending) return;
    final source = download ? _remote : _local;
    final destination = download ? _local : _remote;
    final selected = dragged ?? source.selected.values.toList();
    if (selected.isEmpty || source.loading) return;
    try {
      if (_browserSupported) {
        if (destination.loading ||
            destination.path.isEmpty ||
            destination.path == '@roots' ||
            destination.error != null) {
          return;
        }
        widget.client.copy(
          selected.map((entry) => entry.path).toList(),
          destination.path,
          download: download,
        );
        setState(() {
          _operationPending = true;
          _notice =
              '已请求${download ? '取回' : '发送'} ${selected.length} 项，等待对方准备接收目录…';
          _error = null;
          if (dragged == null) source.selected.clear();
        });
      } else {
        if (download) return;
        if (selected.any((entry) => entry.directory)) {
          setState(() => _error = '旧版对方只支持普通文件，请取消选择文件夹。');
          return;
        }
        for (final entry in selected) {
          widget.client.send(entry.path);
          // Keep an unsuccessful file selected if a later enqueue fails.
          source.selected.remove(entry.path);
        }
        setState(() {
          _notice = '已加入发送队列，保存到对方配置的接收目录。';
          _error = null;
        });
      }
      _poll();
    } catch (error) {
      setState(() => _error = _transferError(error));
    }
  }

  void _cancel(FarlinkFileTransferTask task) {
    try {
      widget.client.cancel(task.id);
      setState(() {
        _notice = '已请求取消「${task.name}」，以对方确认后的任务状态为准。';
        _error = null;
      });
      _poll();
    } catch (error) {
      setState(() => _error = _transferError(error));
    }
  }

  bool _canCopy({required bool download}) {
    if (!_ready || _operationPending || (download && !_browserSupported)) {
      return false;
    }
    final source = download ? _remote : _local;
    if (source.loading || source.selected.isEmpty) return false;
    if (!_browserSupported) {
      return source.selected.values.every((entry) => !entry.directory);
    }
    final destination = download ? _local : _remote;
    return _validDestination(destination);
  }

  bool _validDestination(_DirectoryPane pane) =>
      !pane.loading && pane.error == null && pane.path.isNotEmpty && pane.path != '@roots';

  bool _acceptDrop(bool targetIsLocal, _FileDrag drag) {
    if (!_ready || !_browserSupported || _operationPending || drag.local == targetIsLocal) return false;
    final source = drag.local ? _local : _remote;
    return !source.loading && source.path == drag.from &&
        _validDestination(targetIsLocal ? _local : _remote);
  }

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    if (!_consented) {
      return ShadDialog(
        title: const Text('允许本次连接文件互传？'),
        constraints: const BoxConstraints(maxWidth: 540),
        description: Text('连接对象：${widget.peerName}'),
        actions: [
          ShadButton.outline(
            onPressed: () => Navigator.of(context).pop(),
            child: const Text('取消'),
          ),
          ShadButton(onPressed: _open, child: const Text('允许本次连接并打开')),
        ],
        child: Column(
          crossAxisAlignment: CrossAxisAlignment.stretch,
          mainAxisSize: MainAxisSize.min,
          children: [
            const Text(
              '继续后，兼容的对方可在本次连接中浏览本机文件，并请求双向传输。'
              '这不是仅授权所选文件：目录浏览使用当前用户可访问的文件系统。',
            ),
            const SizedBox(height: 12),
            const Text(
              '本机文件只在你选择并发送，或对方提出请求后传输。'
              '操作仍受系统文件权限、连接授权和对方版本限制，不会提权或绕过权限。'
              '关闭窗口不会撤销连接级浏览授权；断开连接可撤回。',
            ),
            if (_error != null) ...[
              const SizedBox(height: 12),
              Text(_error!, style: TextStyle(color: tokens.danger)),
            ],
          ],
        ),
      );
    }
    final size = MediaQuery.sizeOf(context);
    final compact = size.width < 780;
    final textScale = MediaQuery.textScalerOf(context).scale(14) / 14;
    final contentHeight = compact || textScale > 1.3
        ? math.max(compact ? 820.0 : 600.0, 640.0 * textScale)
        : math.max(360.0, math.min(640.0, size.height - 210.0));
    return ShadDialog(
      title: Text('文件传输 · ${widget.peerName}'),
      constraints: BoxConstraints(
        maxWidth: math.min(1040.0, size.width - 32.0),
      ),
      scrollable: true,
      titlePinned: true,
      actions: [
        ShadButton.outline(
          onPressed: () => Navigator.of(context).pop(),
          child: const Text('关闭窗口（传输继续）'),
        ),
      ],
      child: SizedBox(
        width: 980,
        height: contentHeight,
        child: Column(
          crossAxisAlignment: CrossAxisAlignment.stretch,
          children: [
            Text(
              _browserSupported
                  ? '可用按钮或拖到另一栏的当前目录来复制文件。文件夹用「打开」进入。'
                  : '选择本机普通文件，发送到对方配置的接收目录。',
              style: TextStyle(fontSize: 13, color: tokens.textSecondary),
            ),
            const SizedBox(height: 8),
            Expanded(
              flex: 3,
              child: LayoutBuilder(
                builder: (context, constraints) {
                  final panes = [
                    _pane(_local, local: true),
                    _pane(_remote, local: false),
                  ];
                  if (constraints.maxWidth < 680) {
                    return Column(
                      children: [
                        Expanded(child: panes[0]),
                        const SizedBox(height: 8),
                        Expanded(child: panes[1]),
                      ],
                    );
                  }
                  return Row(
                    children: [
                      Expanded(child: panes[0]),
                      const SizedBox(width: 12),
                      Expanded(child: panes[1]),
                    ],
                  );
                },
              ),
            ),
            const SizedBox(height: 8),
            Wrap(
              spacing: 8,
              runSpacing: 8,
              children: [
                ShadButton(
                  onPressed: _canCopy(download: false)
                      ? () => _copy(download: false)
                      : null,
                  child: Text('发送所选（${_local.selected.length}）→'),
                ),
                ShadButton.outline(
                  onPressed: _canCopy(download: true)
                      ? () => _copy(download: true)
                      : null,
                  child: Text('← 取回所选（${_remote.selected.length}）'),
                ),
              ],
            ),
            if (_error != null || _notice != null) ...[
              const SizedBox(height: 8),
              Semantics(
                liveRegion: true,
                child: Text(
                  _error ?? _notice!,
                  softWrap: true,
                  style: TextStyle(
                    fontSize: 13,
                    color: _error != null
                        ? tokens.danger
                        : tokens.textSecondary,
                  ),
                ),
              ),
            ],
            const SizedBox(height: 8),
            Expanded(flex: 1, child: _tasks(tokens)),
            const SizedBox(height: 8),
            Text(
              '连接级浏览授权持续到断开连接。关闭窗口不取消任务；发送与取回均不覆盖已有同名文件。',
              style: TextStyle(fontSize: 12, color: tokens.textSecondary),
            ),
          ],
        ),
      ),
    );
  }

  Widget _pane(_DirectoryPane pane, {required bool local}) {
    final tokens = FarlinkTokens.of(context);
    final title = local ? '本机' : '对方';
    if (!local && !_browserSupported) {
      return Container(
        padding: const EdgeInsets.all(16),
        decoration: BoxDecoration(
          color: tokens.cardBg,
          border: Border.all(color: tokens.border),
          borderRadius: BorderRadius.circular(8),
        ),
        child: const SingleChildScrollView(
          child: Column(
            crossAxisAlignment: CrossAxisAlignment.start,
            children: [
              Text(
                '对方仅支持旧版文件协议',
                style: TextStyle(fontWeight: FontWeight.w600),
              ),
              SizedBox(height: 12),
              Text('可从左侧选择普通文件，发送到对方配置的接收目录。'),
              SizedBox(height: 8),
              Text(
                '对方未提供远程目录浏览和取回接口，不能在这里浏览或主动取回文件、发送文件夹。'
                '对方主动发送的文件保存到本机核心配置的接收目录（未配置时为桌面），左侧目录不改变此位置。'
                '旧版接收任务不支持逐文件取消，需由对方取消或断开连接。',
              ),
            ],
          ),
        ),
      );
    }
    final panel = Container(
      key: ValueKey(local ? 'file-drop-local' : 'file-drop-remote'),
      decoration: BoxDecoration(
        color: tokens.cardBg,
        border: Border.all(color: tokens.border),
        borderRadius: BorderRadius.circular(8),
      ),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: [
          Padding(
            padding: const EdgeInsets.fromLTRB(12, 8, 12, 0),
            child: Text(
              '$title · 已选 ${pane.selected.length} 项',
              style: const TextStyle(fontWeight: FontWeight.w600),
            ),
          ),
          Padding(
            padding: const EdgeInsets.all(8),
            child: Semantics(
              label: '$title目录路径，按回车进入',
              child: ShadInput(
                controller: pane.pathInput,
                enabled: _ready,
                placeholder: Text('$title目录路径（回车进入）'),
                onSubmitted: (path) => _load(pane, local: local, path: path),
              ),
            ),
          ),
          Padding(
            padding: const EdgeInsets.symmetric(horizontal: 8),
            child: Wrap(
              spacing: 4,
              children: [
                ShadButton.ghost(
                  size: ShadButtonSize.sm,
                  onPressed: _ready
                      ? () => _load(pane, local: local, path: '')
                      : null,
                  child: const Text('主目录'),
                ),
                ShadButton.ghost(
                  size: ShadButtonSize.sm,
                  onPressed: _ready
                      ? () => _load(pane, local: local, path: '@roots')
                      : null,
                  child: const Text('磁盘'),
                ),
                ShadButton.ghost(
                  size: ShadButtonSize.sm,
                  onPressed: _ready && !pane.loading && pane.parent.isNotEmpty
                      ? () => _load(pane, local: local, path: pane.parent)
                      : null,
                  child: const Text('上一级'),
                ),
                ShadButton.ghost(
                  size: ShadButtonSize.sm,
                  onPressed: _ready
                      ? () =>
                            _load(pane, local: local, path: pane.pathInput.text)
                      : null,
                  child: const Text('刷新'),
                ),
              ],
            ),
          ),
          const SizedBox(height: 4),
          Expanded(
            child: pane.loading
                ? const Center(child: Text('正在读取目录…'))
                : pane.error != null
                ? SingleChildScrollView(
                    padding: const EdgeInsets.all(12),
                    child: Text(
                      pane.error!,
                      style: TextStyle(color: tokens.danger),
                    ),
                  )
                : pane.entries.isEmpty
                ? const Center(child: Text('目录为空'))
                : ListView.builder(
                    padding: const EdgeInsets.all(4),
                    itemCount: pane.entries.length,
                    itemBuilder: (context, index) =>
                        _entry(pane, pane.entries[index], local: local),
                  ),
          ),
        ],
      ),
    );
    return DragTarget<_FileDrag>(
      onWillAcceptWithDetails: (details) => _acceptDrop(local, details.data),
      onAcceptWithDetails: (details) {
        if (_acceptDrop(local, details.data)) {
          _copy(download: local, dragged: details.data.entries);
        }
      },
      builder: (context, candidates, _) => AnimatedContainer(
        duration: MediaQuery.disableAnimationsOf(context)
            ? Duration.zero
            : const Duration(milliseconds: 120),
        foregroundDecoration: candidates.isEmpty
            ? null
            : BoxDecoration(
                border: Border.all(color: tokens.textPrimary, width: 2),
                borderRadius: BorderRadius.circular(8),
              ),
        child: panel,
      ),
    );
  }

  Widget _entry(_DirectoryPane pane, _FileEntry entry, {required bool local}) {
    final tokens = FarlinkTokens.of(context);
    final selected = pane.selected.containsKey(entry.path);
    final row = Row(
      key: ValueKey('${local ? 'local' : 'remote'}:${entry.path}'),
      children: [
        Expanded(
          child: Semantics(
            selected: selected,
            label:
                '${entry.directory ? '文件夹' : '文件'} ${entry.name}${entry.link ? '，符号链接不可传输' : ''}',
            child: ShadButton.ghost(
              height: 44,
              expands: true,
              mainAxisAlignment: MainAxisAlignment.start,
              backgroundColor: selected ? tokens.sidebarSelectedBg : null,
              onPressed: _ready && !entry.link && pane.path != '@roots'
                  ? () => setState(() {
                      if (selected) {
                        pane.selected.remove(entry.path);
                      } else {
                        pane.selected[entry.path] = entry;
                      }
                    })
                  : null,
              child: Row(
                children: [
                  Icon(
                    selected
                        ? LucideIcons.check
                        : entry.directory
                        ? LucideIcons.folder
                        : LucideIcons.file,
                    size: 16,
                  ),
                  const SizedBox(width: 8),
                  Expanded(
                    child: Text(
                      entry.name,
                      maxLines: 1,
                      overflow: TextOverflow.ellipsis,
                    ),
                  ),
                  if (!entry.directory) ...[
                    const SizedBox(width: 8),
                    Text(
                      _bytes(entry.size),
                      style: TextStyle(
                        fontSize: 12,
                        color: tokens.textSecondary,
                      ),
                    ),
                  ],
                ],
              ),
            ),
          ),
        ),
        if (entry.directory)
          Semantics(
            label: '打开文件夹 ${entry.name}',
            child: ShadButton.ghost(
              height: 44,
              onPressed: _ready
                  ? () => _load(pane, local: local, path: entry.path)
                  : null,
              child: const Text('打开'),
            ),
          ),
      ],
    );
    if (!_ready || !_browserSupported || entry.link || pane.path == '@roots') {
      return row;
    }
    return Draggable<_FileDrag>(
      data: _FileDrag(local, pane.path, selected ? pane.selected.values.toList() : [entry]),
      maxSimultaneousDrags: 1,
      feedback: Directionality(
        textDirection: Directionality.of(context),
        child: DecoratedBox(
          decoration: BoxDecoration(
            color: tokens.cardBg,
            border: Border.all(color: tokens.border),
            borderRadius: BorderRadius.circular(8),
          ),
          child: Padding(
            padding: const EdgeInsets.symmetric(horizontal: 14, vertical: 10),
            child: Text(entry.name, style: TextStyle(color: tokens.textPrimary)),
          ),
        ),
      ),
      child: row,
    );
  }

  Widget _tasks(FarlinkTokens tokens) {
    final tasks = _snapshot?.tasks ?? const <FarlinkFileTransferTask>[];
    return Container(
      decoration: BoxDecoration(
        border: Border.all(color: tokens.border),
        borderRadius: BorderRadius.circular(8),
      ),
      child: tasks.isEmpty
          ? Center(child: Text(_operationPending ? '等待对方准备文件…' : '暂无传输任务'))
          : ListView.separated(
              padding: const EdgeInsets.all(8),
              itemCount: tasks.length,
              separatorBuilder: (_, __) => const SizedBox(height: 12),
              itemBuilder: (context, index) {
                final task = tasks[index];
                final progress = task.size == 0
                    ? (task.status == 'completed' ? 1.0 : 0.0)
                    : (task.transferred / task.size).clamp(0.0, 1.0);
                final status = switch (task.status) {
                  'queued' => '排队中',
                  'sending' => '发送中',
                  'receiving' => '接收中',
                  'completed' => '已完成',
                  'cancelling' => '取消中',
                  'cancelled' => '已取消',
                  _ => '传输失败',
                };
                return Row(
                  key: ValueKey(task.id),
                  children: [
                    Expanded(
                      child: Column(
                        crossAxisAlignment: CrossAxisAlignment.stretch,
                        children: [
                          Text(
                            '${task.receiving ? '接收' : '发送'} · ${task.name} · $status',
                            maxLines: 1,
                            overflow: TextOverflow.ellipsis,
                            style: TextStyle(
                              color: task.status == 'failed'
                                  ? tokens.danger
                                  : tokens.textPrimary,
                            ),
                          ),
                          const SizedBox(height: 4),
                          ShadProgress(
                            value: progress,
                            minHeight: 5,
                            semanticsLabel: '${task.name}传输进度',
                            semanticsValue: '${(progress * 100).round()}%',
                          ),
                          const SizedBox(height: 4),
                          Text(
                            '${_bytes(task.transferred)} / ${_bytes(task.size)}'
                            '${task.rateBps > 0 ? ' · ${_bytes(task.rateBps ~/ 8)}/s' : ''}',
                            style: TextStyle(
                              fontSize: 12,
                              color: tokens.textSecondary,
                            ),
                          ),
                        ],
                      ),
                    ),
                    if (task.canCancel) ...[
                      const SizedBox(width: 8),
                      ShadButton.outline(
                        size: ShadButtonSize.sm,
                        onPressed:
                            _ready && (!task.receiving || _browserSupported)
                            ? () => _cancel(task)
                            : null,
                        child: const Text('取消传输'),
                      ),
                    ],
                  ],
                );
              },
            ),
    );
  }
}

class _DirectoryPane {
  final pathInput = TextEditingController();
  String path = '';
  String parent = '';
  int requestId = 0;
  bool loading = false;
  String? error;
  List<_FileEntry> entries = const [];
  final selected = <String, _FileEntry>{};
}

class _FileEntry {
  const _FileEntry({
    required this.name,
    required this.path,
    required this.directory,
    required this.size,
    required this.link,
  });
  factory _FileEntry.fromJson(String root, Map<String, dynamic> json) {
    final name = json['name'] as String;
    final windows =
        RegExp(r'^[A-Za-z]:[\\/]').hasMatch(root) || root.startsWith(r'\\');
    final separator = windows ? r'\' : '/';
    final path =
        json['path'] as String? ??
        '$root${root.endsWith('/') || root.endsWith(r'\') ? '' : separator}$name';
    return _FileEntry(
      name: name,
      path: path,
      directory: json['directory'] as bool,
      size: (json['size'] as num).toInt(),
      link: json['link'] as bool,
    );
  }
  final String name;
  final String path;
  final bool directory;
  final int size;
  final bool link;
}

String _bytes(int value) {
  if (value < 1024) return '$value B';
  if (value < 1024 * 1024) return '${(value / 1024).toStringAsFixed(1)} KiB';
  if (value < 1024 * 1024 * 1024) {
    return '${(value / (1024 * 1024)).toStringAsFixed(1)} MiB';
  }
  return '${(value / (1024 * 1024 * 1024)).toStringAsFixed(1)} GiB';
}

String _transferError(Object error) {
  if (error is! FarlinkFileTransferException) return '文件操作失败：$error';
  return switch (error.code) {
    'consent_required' => '本次连接尚未授权文件互传。',
    'session_not_allowed' => '连接不可用或未获得文件传输权限（仅观看连接不可用）。',
    'core_unavailable' => '远控核心已关闭，请重新连接。',
    'browser_unsupported' => '对方未提供目录浏览和取回接口。',
    'browser_not_open' => '对方尚未打开并授权本次连接的文件浏览，请让对方打开文件传输。',
    'host_file_transfer_disabled' => '对方未允许文件互传，或已撤回本次连接的权限。',
    'receive_cancel_unsupported' => '旧版接收任务不支持逐文件取消，请由对方取消或断开连接。',
    'directory_unavailable' => '无法读取目录，请检查路径和当前用户的文件访问权限。',
    'directory_not_writable' => '接收目录无法写入，请选择有写入权限的目录。',
    'file_unreadable' => '无法读取所选文件，请检查文件是否存在及本机权限。',
    'symbolic_link' => '不传输符号链接，请选择实际文件或文件夹。',
    'timeout' => '对方未及时响应，请检查连接后刷新目录。',
    'disconnected' => '连接已断开，请重新连接后授权。',
    'already_finished' => '任务已结束，无法再取消。',
    'too_many_files' => '一次最多传输 4096 个文件或目录，请分批选择。',
    'busy' => '对方文件请求过多，请稍后再试。',
    'invalid_path' => '路径无效，请选择有效的完整目录路径。',
    'invalid_request' => '文件选择或路径无效，请重新选择。',
    'unsupported_file' => '所选项目不是普通文件或文件夹。',
    'cancelled' => '目录读取已取消。',
    'listing_expired' => '目录快照已过期，请刷新。',
    _ => '文件操作失败：${error.code}',
  };
}

class _FileDrag {
  const _FileDrag(this.local, this.from, this.entries);
  final bool local;
  final String from;
  final List<_FileEntry> entries;
}
