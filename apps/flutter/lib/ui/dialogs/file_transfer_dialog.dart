import 'dart:async';
import 'dart:convert';
import 'dart:io';
import 'dart:math' as math;
import 'dart:typed_data';

import 'package:flutter/gestures.dart'
    show PointerDeviceKind, PointerScrollEvent, kDoubleTapTimeout;
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/farlink_controller.dart';
import '../../core/farlink_ffi.dart';
import '../../core/farlink_models.dart';
import '../../theme/farlink_theme.dart';
import '../widgets/mobile_page_route.dart';

part 'mobile_file_transfer.dart';

final _visibleFileTransfers = <String>{};
final _dismissedTasksBySession = <String, Set<int>>{};

String _defaultLocalHostName() {
  try {
    final host = Platform.localHostname.trim();
    if (host.isNotEmpty) {
      return host.endsWith('.local') ? host.substring(0, host.length - 6) : host;
    }
  } catch (_) {}
  return '本机';
}

/// Opens the production desktop file engine for an existing session. This does
/// not create another core or grant consent before the local user accepts.
Future<void> showFileTransferDialog(
  BuildContext context, {
  required FarlinkController controller,
  required RemoteSessionState session,
}) async {
  if (controller.supportsAndroidFiles && session.isConnected &&
      !session.watchOnly && !session.viewOnlyLocked) {
    await showAndroidFileTransfer(context, controller, session: session);
    return;
  }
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
  if (!_visibleFileTransfers.add(session.remoteId)) return;
  try {
    final reduceMotion = MediaQuery.disableAnimationsOf(context);
    final localName = controller.localHostName.trim();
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
        localName: localName.isNotEmpty ? localName : _defaultLocalHostName(),
        remoteId: session.remoteId,
      ),
    );
  } finally {
    _visibleFileTransfers.remove(session.remoteId);
  }
}

enum _SortColumn { name, modified, type, size }

class _TransferPathRecord {
  const _TransferPathRecord({
    required this.name,
    required this.receiving,
    required this.sourcePath,
    required this.destPath,
  });

  final String name;
  final bool receiving;
  final String sourcePath;
  final String destPath;
}

class _QuickAccessItem {
  const _QuickAccessItem({
    required this.label,
    required this.path,
    required this.icon,
  });

  final String label;
  final String path;
  final IconData icon;
}

/// Standalone native window host for File Transfer that runs completely
/// independently of whether a Remote Control session window is open.
class StandaloneFileTransferHost extends ConsumerWidget {
  const StandaloneFileTransferHost({super.key});

  @override
  Widget build(BuildContext context, WidgetRef ref) {
    final state = ref.watch(farlinkControllerProvider);
    final ctrl = ref.read(farlinkControllerProvider.notifier);
    final tokens = FarlinkTokens.of(context);
    final remoteId = state.fileTransferRemoteId;
    if (remoteId == null || remoteId.isEmpty) {
      return ColoredBox(
        color: tokens.workspaceBg,
        child: Center(
          child: Text(
            '未选择文件传输目标设备',
            style: TextStyle(fontSize: 13.5, color: tokens.textSecondary),
          ),
        ),
      );
    }
    RemoteSessionState? session;
    for (final s in state.snapshot.sessions) {
      if (s.remoteId == remoteId) {
        session = s;
        break;
      }
    }
    final peerName = (state.fileTransferDeviceName ?? '').isNotEmpty
        ? state.fileTransferDeviceName!
        : (session?.displayName.isNotEmpty == true
              ? session!.displayName
              : remoteId);
    final client = FarlinkCoreFfi.activeInstance?.fileTransfers(remoteId);
    if (client == null || session == null || !session.isConnected) {
      final failed = session?.isFailed == true;
      return ColoredBox(
        color: tokens.workspaceBg,
        child: Center(
          child: Column(
            mainAxisSize: MainAxisSize.min,
            children: [
              Icon(
                failed ? LucideIcons.circleAlert : LucideIcons.folderSync,
                size: 32,
                color: failed ? tokens.danger : tokens.brandBlue,
              ),
              const SizedBox(height: 12),
              Text(
                failed ? '文件传输连接失败或已断开' : '正在建立独立文件传输通道…',
                style: TextStyle(
                  fontSize: 15,
                  fontWeight: FontWeight.w600,
                  color: tokens.textPrimary,
                ),
              ),
              const SizedBox(height: 6),
              Text(
                session?.connectionDetail.isNotEmpty == true
                    ? session!.connectionDetail
                    : peerName,
                style: TextStyle(fontSize: 12.5, color: tokens.textSecondary),
              ),
              const SizedBox(height: 16),
              ShadButton.outline(
                size: ShadButtonSize.sm,
                onPressed: () => unawaited(ctrl.closeFileTransferWindow()),
                child: const Text('关闭窗口'),
              ),
            ],
          ),
        ),
      );
    }

    final localName = ctrl.localHostName.trim();
    return FileTransferDialog(
      key: ValueKey('standalone-ft-$remoteId'),
      client: client,
      peerName: peerName,
      localName: localName.isNotEmpty ? localName : _defaultLocalHostName(),
      remoteId: remoteId,
      standaloneWindow: true,
      initialViewMode: state.fileTransferViewMode,
      initialLocalPath: state.fileTransferLastLocalPath,
      initialRemotePath: state.fileTransferLastRemotePathByDevice[remoteId] ?? '',
      defaultQuickDir: state.fileTransferDefaultDir,
      onViewModeChanged: ctrl.setFileTransferViewMode,
      onDefaultQuickDirChanged: ctrl.setFileTransferDefaultDir,
      onPathsChanged: ({String? localPath, String? remotePath}) =>
          ctrl.rememberFileTransferPaths(
            localPath: localPath,
            remoteId: remoteId,
            remotePath: remotePath,
          ),
      onCloseStandalone: () => unawaited(ctrl.closeFileTransferWindow()),
    );
  }
}

/// Dual-pane file transfer workspace supporting standalone independent window
/// mode, Windows Explorer Quick Access, real async thumbnails, switchable
/// List/Grid/Large-Icon views, path memory, and configurable default quick dir.
class FileTransferDialog extends StatefulWidget {
  const FileTransferDialog({
    super.key,
    required this.client,
    required this.peerName,
    this.localName = '',
    this.remoteId = '',
    this.standaloneWindow = false,
    this.initialViewMode = 'list',
    this.initialLocalPath = '',
    this.initialRemotePath = '',
    this.defaultQuickDir = '',
    this.onViewModeChanged,
    this.onDefaultQuickDirChanged,
    this.onPathsChanged,
    this.onCloseStandalone,
  });

  final FarlinkFileTransferClient client;
  final String peerName;
  final String localName;
  final String remoteId;
  final bool standaloneWindow;
  final String initialViewMode;
  final String initialLocalPath;
  final String initialRemotePath;
  final String defaultQuickDir;
  final ValueChanged<String>? onViewModeChanged;
  final ValueChanged<String>? onDefaultQuickDirChanged;
  final void Function({String? localPath, String? remotePath})? onPathsChanged;
  final VoidCallback? onCloseStandalone;

  @override
  State<FileTransferDialog> createState() => _FileTransferDialogState();
}

class _FileTransferDialogState extends State<FileTransferDialog> {
  final _local = _DirectoryPane(isLocal: true);
  final _remote = _DirectoryPane(isLocal: false);
  Timer? _pollTimer;
  FarlinkFileTransferSnapshot? _snapshot;
  bool _consented = false;
  bool _grantInvalid = false;
  bool _operationPending = false;
  String? _error;
  String? _notice;

  late String _viewMode = widget.initialViewMode;
  late String _defaultQuickDir = widget.defaultQuickDir;

  final List<_TransferPathRecord> _pendingPathRecords = [];
  final Map<int, _TransferPathRecord> _taskPathRecords = {};
  final Set<int> _mkdirRequestIds = {};
  final Map<int, bool> _thumbnailRequestLocal = {};
  final Map<String, Uint8List?> _thumbnailCache = {};
  String? _lastTapKey;
  Timer? _lastTapTimer;

  bool get _ready =>
      _consented &&
      !_grantInvalid &&
      (_snapshot?.connected ?? false) &&
      (_snapshot?.authorized ?? false);
  bool get _browserSupported => _snapshot?.browserSupported ?? false;

  Set<int> get _dismissedIds {
    final gen = _snapshot?.generation ?? 0;
    final key = '${widget.remoteId}:$gen';
    return _dismissedTasksBySession.putIfAbsent(key, () => <int>{});
  }

  @override
  void initState() {
    super.initState();
    // Auto-authorize and open immediately for active interactive remote sessions
    // (click-to-use, zero redundant local confirmation prompt).
    WidgetsBinding.instance.addPostFrameCallback((_) {
      if (mounted && !_consented) {
        _open();
      }
    });
  }

  @override
  void dispose() {
    _pollTimer?.cancel();
    _lastTapTimer?.cancel();
    for (final pane in [_local, _remote]) {
      if (_ready && pane.requestId != 0) {
        try {
          widget.client.cancelList(pane.requestId);
        } on FarlinkFileTransferException {
          // Disconnect may have already withdrawn this generation.
        }
      }
      if (_ready && pane.rootsRequestId != 0) {
        try {
          widget.client.cancelList(pane.rootsRequestId);
        } on FarlinkFileTransferException {
          // Ignore.
        }
      }
      if (_ready && pane.quickAccessRequestId != 0) {
        try {
          widget.client.cancelList(pane.quickAccessRequestId);
        } on FarlinkFileTransferException {
          // Ignore.
        }
      }
      pane.pathInput.dispose();
      pane.pathFocusNode.dispose();
      pane.quickAccessCtrl.dispose();
      pane.quickJumpScrollCtrl.dispose();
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
      final startLocal = widget.initialLocalPath.trim();
      _local.usedRememberedStartPath = startLocal.isNotEmpty;
      _load(_local, local: true, path: startLocal);
      _loadRoots(_local, local: true);
      _loadQuickAccess(_local, local: true);
      if (_browserSupported) {
        final startRemote = widget.initialRemotePath.trim();
        _remote.usedRememberedStartPath = startRemote.isNotEmpty;
        _load(_remote, local: false, path: startRemote);
        _loadRoots(_remote, local: false);
        _loadQuickAccess(_remote, local: false);
      }
      _pollTimer = Timer.periodic(
        const Duration(milliseconds: 250),
        (_) => _poll(),
      );
    } catch (error) {
      setState(() => _error = _transferError(error));
    }
  }

  void _loadRoots(_DirectoryPane pane, {required bool local}) {
    if (!_ready) return;
    try {
      pane.rootsRequestId = widget.client.list('@roots', local: local);
    } catch (_) {
      pane.rootsRequestId = 0;
    }
  }

  void _loadQuickAccess(_DirectoryPane pane, {required bool local}) {
    if (!_ready) return;
    try {
      pane.quickAccessRequestId = widget.client.list(
        '@quick_access',
        local: local,
      );
    } catch (_) {
      pane.quickAccessRequestId = 0;
    }
  }

  // Batch up to 32 paths per thumbnail request (matching backend cap) and
  // proactively preload the full directory so thumbnails appear immediately
  // without waiting for the user to scroll down.
  static const int _thumbnailBatch = 32;
  static const int _thumbnailCacheEntries = 2048;

  void _requestThumbnails(_DirectoryPane pane) {
    // Typed as Object so the capability check promotes to the thumbnail API.
    final Object client = widget.client;
    if (client is! FarlinkFileThumbnailClient ||
        !_ready ||
        pane.path == '@roots' ||
        pane.thumbRequestId != 0 ||
        pane.thumbWanted.isEmpty) {
      return;
    }
    // Prioritize recently built viewport rows at the tail of thumbWanted.
    final wanted = pane.thumbWanted.toList();
    final pending = wanted.sublist(math.max(0, wanted.length - _thumbnailBatch));
    pane.thumbWanted.removeAll(pending);
    pane.thumbRequested.addAll(pending);
    final reqId = client.thumbnails(pending, local: pane.isLocal, size: 96);
    if (reqId != null && reqId > 0) {
      _thumbnailRequestLocal[reqId] = pane.isLocal;
      pane.thumbRequestId = reqId;
    }
  }

  void _preloadDirectoryThumbnails(_DirectoryPane pane) {
    if (pane.path == '@roots' || pane.entries.isEmpty) return;
    // Queue in reverse order so the top entries sit at the tail (highest priority)
    // while off-screen entries still preload automatically right after them.
    var added = false;
    for (var i = pane.entries.length - 1; i >= 0; i--) {
      final entry = pane.entries[i];
      if (!entry.directory && entry.link) continue;
      if (pane.thumbRequested.contains(entry.path)) continue;
      final prefix = pane.isLocal ? 'L:' : 'R:';
      if (_thumbnailCache.containsKey('$prefix${entry.path}')) {

        continue;
      }
      if (pane.thumbWanted.add(entry.path)) {
        added = true;
      }
    }
    if (added && !pane.thumbRequestScheduled) {
      pane.thumbRequestScheduled = true;
      WidgetsBinding.instance.addPostFrameCallback((_) {
        pane.thumbRequestScheduled = false;
        if (mounted) _requestThumbnails(pane);
      });
    }
  }

  // Called while a row or tile is built so visible items jump to front of queue.
  void _wantThumbnail(_DirectoryPane pane, _FileEntry entry) {
    // Allow Windows special/junction folders (entry.directory && entry.link)
    // so they receive their real Windows system folder icons.
    if ((!entry.directory && entry.link) ||
        pane.path == '@roots' ||
        pane.thumbRequested.contains(entry.path)) {
      return;
    }
    // Re-insert at tail so currently visible rows are prioritized ahead of preload.
    pane.thumbWanted.remove(entry.path);
    pane.thumbWanted.add(entry.path);
    if (pane.thumbRequestScheduled) return;
    pane.thumbRequestScheduled = true;
    WidgetsBinding.instance.addPostFrameCallback((_) {
      pane.thumbRequestScheduled = false;
      if (mounted) _requestThumbnails(pane);
    });
  }

  // The first tap selects at once. A second one on the same folder within the
  // double-click time opens it. A double-tap recognizer would hold every tap
  // in the row back for that time, the checkbox included.
  void _tapEntry(_DirectoryPane pane, _FileEntry entry, {required bool local}) {
    if (!_ready) return;
    if (pane.path == '@roots') {
      if (entry.directory) _load(pane, local: local, path: entry.path);
      return;
    }
    final key = '${local ? 'L:' : 'R:'}${entry.path}';
    final open = entry.directory && _lastTapKey == key;
    _lastTapTimer?.cancel();
    _lastTapKey = open ? null : key;
    if (!open) {
      _lastTapTimer = Timer(kDoubleTapTimeout, () => _lastTapKey = null);
    }
    if (!entry.link) {
      setState(() {
        if (pane.selected.remove(entry.path) == null) {
          pane.selected[entry.path] = entry;
        }
      });
    }
    if (open) _load(pane, local: local, path: entry.path);
  }

  void _applyQuickAccess(_DirectoryPane pane, Map<String, dynamic> result) {
    pane.quickAccessRequestId = 0;
    if (result['ok'] != true) return;
    final raw = result['entries'] as List<dynamic>? ?? const [];
    final items = <_QuickAccessItem>[];
    final seen = <String>{};
    for (final item in raw) {
      if (item is! Map) continue;
      final name = (item['name'] as String? ?? '').trim();
      final path = (item['path'] as String? ?? '').trim();
      final kind = (item['kind'] as String? ?? '').trim();
      if (name.isEmpty || path.isEmpty || !seen.add(path.toLowerCase())) {
        continue;
      }
      items.add(
        _QuickAccessItem(
          label: name,
          path: path,
          icon: _quickAccessIconForKind(kind),
        ),
      );
    }
    if (items.isNotEmpty) {
      pane.nativeQuickAccess = items;
      _preloadQuickAccessThumbnails(pane);
    }
  }

  void _preloadQuickAccessThumbnails(_DirectoryPane pane) {
    final Object client = widget.client;
    if (client is! FarlinkFileThumbnailClient) return;
    final prefix = pane.isLocal ? 'L:' : 'R:';
    var added = false;
    for (final item in pane.nativeQuickAccess) {
      if (item.path.isEmpty || item.path.startsWith('@')) continue;
      if (_thumbnailCache.containsKey('$prefix${item.path}')) continue;
      if (pane.thumbRequested.contains(item.path)) continue;
      if (pane.thumbWanted.contains(item.path)) continue;
      pane.thumbWanted.add(item.path);
      added = true;
    }
    if (added && pane.thumbRequestId == 0 && !pane.thumbRequestScheduled) {
      pane.thumbRequestScheduled = true;
      WidgetsBinding.instance.addPostFrameCallback((_) {
        pane.thumbRequestScheduled = false;
        if (mounted) _requestThumbnails(pane);
      });
    }
  }

  bool _applyThumbnails(bool isLocal, Map<String, dynamic> result) {
    if (result['ok'] != true) return false;
    final raw = result['items'] as List<dynamic>? ?? const [];
    final prefix = isLocal ? 'L:' : 'R:';
    for (final item in raw) {
      if (item is! Map) continue;
      final path = (item['path'] as String? ?? '').trim();
      if (path.isEmpty) continue;
      final b64 = (item['data_b64'] as String? ?? '').trim();
      Uint8List? bytes;
      if (b64.isNotEmpty) {
        try {
          bytes = base64Decode(b64);
        } catch (_) {
          bytes = null;
        }
      }
      if (_thumbnailCache.length >= _thumbnailCacheEntries) {
        final oldest = _thumbnailCache.keys.first;
        _thumbnailCache.remove(oldest);
        // Scrolling back to that entry asks for its picture again.
        (oldest.startsWith('L:') ? _local : _remote).thumbRequested.remove(
          oldest.substring(2),
        );
      }
      _thumbnailCache['$prefix$path'] = bytes;
    }
    return true;
  }

  void _load(
    _DirectoryPane pane, {
    required bool local,
    required String path,
    bool recordHistory = true,
  }) {
    if (!_ready) return;
    try {
      if (pane.requestId != 0) widget.client.cancelList(pane.requestId);
      final requestId = widget.client.list(path, local: local);
      setState(() {
        pane.requestId = requestId;
        pane.pendingRecordHistory = recordHistory;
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

  void _goBack(_DirectoryPane pane) {
    if (!_ready || pane.historyIndex <= 0) return;
    pane.historyIndex -= 1;
    final target = pane.history[pane.historyIndex];
    _load(pane, local: pane.isLocal, path: target, recordHistory: false);
  }

  void _goUp(_DirectoryPane pane) {
    if (!_ready || pane.loading) return;
    if (pane.parent.isNotEmpty && pane.parent != pane.path) {
      _load(pane, local: pane.isLocal, path: pane.parent);
      return;
    }
    if (pane.path.isNotEmpty && pane.path != '@roots') {
      _load(pane, local: pane.isLocal, path: '@roots');
    }
  }

  void _applyRoots(_DirectoryPane pane, Map<String, dynamic> result) {
    pane.rootsRequestId = 0;
    if (result['ok'] != true) return;
    final raw = result['entries'] as List<dynamic>? ?? const [];
    pane.rootEntries = raw
        .whereType<Map<String, dynamic>>()
        .map((e) => _FileEntry.fromJson('@roots', e))
        .toList();
  }

  void _applyListing(_DirectoryPane pane, Map<String, dynamic> result) {
    if (result['loading'] == true) return;
    pane.loading = false;
    pane.requestId = 0;
    if (result['ok'] != true) {
      if (pane.usedRememberedStartPath) {
        pane.usedRememberedStartPath = false;
        _load(pane, local: pane.isLocal, path: '');
        return;
      }
      pane.error = _transferError(
        FarlinkFileTransferException(result['error'] as String),
      );
      return;
    }
    pane.usedRememberedStartPath = false;
    final resolvedPath = result['path'] as String;
    pane.path = resolvedPath;
    pane.parent = result['parent'] as String;
    pane.pathInput.text = resolvedPath;
    final entries = (result['entries'] as List<dynamic>)
        .map(
          (entry) =>
              _FileEntry.fromJson(pane.path, entry as Map<String, dynamic>),
        )
        .toList();
    pane.rawEntries = entries;
    pane.sortEntries();
    pane.error = null;

    if (resolvedPath.isNotEmpty && resolvedPath != '@roots') {
      if (pane.isLocal) {
        widget.onPathsChanged?.call(localPath: resolvedPath);
      } else {
        widget.onPathsChanged?.call(remotePath: resolvedPath);
      }
    }
    if (pane.homePath.isEmpty && resolvedPath != '@roots') {
      pane.homePath = resolvedPath;
      pane.detectQuickFolders(entries);
    }
    pane.thumbRequested.clear();
    pane.thumbWanted.clear();
    pane.thumbRequestId = 0;
    _preloadDirectoryThumbnails(pane);
    if (pane.pendingRecordHistory) {
      if (pane.historyIndex < pane.history.length - 1) {
        pane.history.removeRange(pane.historyIndex + 1, pane.history.length);
      }
      if (pane.history.isEmpty || pane.history.last != resolvedPath) {
        pane.history.add(resolvedPath);
        pane.historyIndex = pane.history.length - 1;
      }
    }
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
          } else if (_local.rootsRequestId != 0 &&
              event.id == _local.rootsRequestId) {
            _applyRoots(_local, event.result);
          } else if (_remote.rootsRequestId != 0 &&
              event.id == _remote.rootsRequestId) {
            _applyRoots(_remote, event.result);
          } else if (_local.quickAccessRequestId != 0 &&
              event.id == _local.quickAccessRequestId) {
            _applyQuickAccess(_local, event.result);
          } else if (_remote.quickAccessRequestId != 0 &&
              event.id == _remote.quickAccessRequestId) {
            _applyQuickAccess(_remote, event.result);
          } else if (_thumbnailRequestLocal.containsKey(event.id)) {
            final isLocalThumb = _thumbnailRequestLocal.remove(event.id) ?? true;
            final thumbPane = isLocalThumb ? _local : _remote;
            final applied = _applyThumbnails(isLocalThumb, event.result);
            // Only the newest request of the current listing continues the
            // chain; a failed batch ends it instead of retrying forever.
            if (thumbPane.thumbRequestId == event.id) {
              thumbPane.thumbRequestId = 0;
              if (applied) _requestThumbnails(thumbPane);
            }
          } else if (_mkdirRequestIds.remove(event.id)) {
            if (event.result['ok'] == true) {
              _notice = '已新建文件夹「${event.result['name'] ?? ''}」';
              _error = null;
              final parent = event.result['parent'] as String? ?? '';
              if (parent == _local.path || _local.path.isEmpty) {
                _load(_local, local: true, path: _local.path, recordHistory: false);
              }
              if (_browserSupported &&
                  (parent == _remote.path || _remote.path.isEmpty)) {
                _load(_remote, local: false, path: _remote.path, recordHistory: false);
              }
            } else {
              _error = _transferError(
                FarlinkFileTransferException(
                  event.result['error'] as String? ?? 'mkdir_failed',
                ),
              );
            }
          } else if (event.id == 0) {
            if (event.result['ok'] == false) {
              _operationPending = false;
              _error = _transferError(
                FarlinkFileTransferException(event.result['error'] as String),
              );
            } else if (event.result['message'] == 'queued') {
              _operationPending = false;
              _notice = '文件已加入传输队列。';
            }
          }
        }
        // Match newly created tasks to their recorded source/dest paths.
        for (final task in snapshot.tasks) {
          if (!_taskPathRecords.containsKey(task.id)) {
            final idx = _pendingPathRecords.indexWhere(
              (r) => r.receiving == task.receiving && r.name == task.name,
            );
            if (idx >= 0) {
              _taskPathRecords[task.id] = _pendingPathRecords.removeAt(idx);
            }
          }
        }
      });
      if (_ready &&
          snapshot.browserSupported &&
          !(previous?.browserSupported ?? false)) {
        widget.client.open();
        final startRemote = widget.initialRemotePath.trim();
        _remote.usedRememberedStartPath = startRemote.isNotEmpty;
        _load(_remote, local: false, path: startRemote);
        _loadRoots(_remote, local: false);
        _loadQuickAccess(_remote, local: false);
      }
    } catch (error) {
      setState(() => _invalidateGrant(_transferError(error)));
    }
  }

  Future<void> _promptNewFolder(_DirectoryPane pane) async {
    if (!_ready || pane.path == '@roots' || (!pane.isLocal && !_browserSupported)) {
      return;
    }
    final nameCtrl = TextEditingController();
    final createdName = await showShadDialog<String>(
      context: context,
      builder: (ctx) => ShadDialog(
        title: const Text('新建文件夹'),
        description: Text('将在 ${pane.path.isEmpty ? '主目录' : pane.path} 中创建文件夹'),
        actions: [
          ShadButton.outline(
            onPressed: () => Navigator.of(ctx).pop(),
            child: const Text('取消'),
          ),
          ShadButton(
            onPressed: () => Navigator.of(ctx).pop(nameCtrl.text.trim()),
            child: const Text('创建'),
          ),
        ],
        child: ShadInput(
          controller: nameCtrl,
          autofocus: true,
          placeholder: const Text('请输入文件夹名称'),
          onSubmitted: (v) => Navigator.of(ctx).pop(v.trim()),
        ),
      ),
    );
    nameCtrl.dispose();
    if (!mounted || createdName == null || createdName.isEmpty) return;
    try {
      final reqId = widget.client.mkdir(
        pane.path,
        createdName,
        local: pane.isLocal,
      );
      setState(() {
        _mkdirRequestIds.add(reqId);
        _error = null;
      });
    } catch (error) {
      setState(() => _error = _transferError(error));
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
        for (final entry in selected) {
          _pendingPathRecords.add(
            _TransferPathRecord(
              name: entry.name,
              receiving: download,
              sourcePath: entry.path,
              destPath: destination.path,
            ),
          );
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
          _pendingPathRecords.add(
            _TransferPathRecord(
              name: entry.name,
              receiving: false,
              sourcePath: entry.path,
              destPath: '对方默认接收目录',
            ),
          );
          widget.client.send(entry.path);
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
        _notice = '已请求取消「${task.name}」';
        _error = null;
      });
      _poll();
    } catch (error) {
      setState(() => _error = _transferError(error));
    }
  }

  void _cancelAll(List<FarlinkFileTransferTask> tasks) {
    var count = 0;
    for (final task in tasks) {
      if (task.canCancel && _ready && (!task.receiving || _browserSupported)) {
        try {
          widget.client.cancel(task.id);
          count++;
        } catch (_) {}
      }
    }
    if (count > 0) {
      setState(() => _notice = '已请求取消 $count 个传输任务');
      _poll();
    }
  }

  void _clearFinished(List<FarlinkFileTransferTask> tasks) {
    setState(() {
      for (final task in tasks) {
        if (!task.canCancel) _dismissedIds.add(task.id);
      }
    });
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
        ? math.max(compact ? 820.0 : 620.0, 660.0 * textScale)
        : math.max(420.0, math.min(680.0, size.height - 140.0));
    final localTitle =
        widget.localName.isNotEmpty ? widget.localName : _defaultLocalHostName();

    final workspace = Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: [
        _buildToolbarStrip(tokens),
        const SizedBox(height: 8),
        _buildTopHeaderRow(tokens, localTitle),
        const SizedBox(height: 10),
        Expanded(
          flex: 3,
          child: LayoutBuilder(
            builder: (context, constraints) {
              final panes = [
                _pane(_local, local: true, tokens: tokens),
                _pane(_remote, local: false, tokens: tokens),
              ];
              if (constraints.maxWidth < 700) {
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
        if (_error != null || _notice != null) ...[
          const SizedBox(height: 6),
          Semantics(
            liveRegion: true,
            child: Text(
              _error ?? _notice!,
              softWrap: true,
              style: TextStyle(
                fontSize: 12,
                color: _error != null ? tokens.danger : tokens.textSecondary,
              ),
            ),
          ),
        ],
        const SizedBox(height: 10),
        Expanded(flex: 2, child: _buildTransferList(tokens)),
      ],
    );

    if (widget.standaloneWindow) {
      return ColoredBox(
        color: tokens.workspaceBg,
        child: Padding(
          padding: const EdgeInsets.fromLTRB(16, 12, 16, 14),
          child: workspace,
        ),
      );
    }

    return ShadDialog(
      title: const Text('文件传输'),
      constraints: BoxConstraints(
        maxWidth: math.min(1080.0, size.width - 28.0),
      ),
      scrollable: true,
      titlePinned: true,
      actions: [
        ShadButton.outline(
          size: ShadButtonSize.sm,
          onPressed: () => Navigator.of(context).pop(),
          child: const Text('关闭窗口（传输继续）'),
        ),
      ],
      child: SizedBox(
        width: 1020,
        height: contentHeight,
        child: workspace,
      ),
    );
  }

  Widget _buildToolbarStrip(FarlinkTokens tokens) {
    Widget viewBtn(String mode, IconData icon, String label) {
      final active = _viewMode == mode;
      return GestureDetector(
        onTap: () {
          if (_viewMode == mode) return;
          setState(() => _viewMode = mode);
          widget.onViewModeChanged?.call(mode);
        },
        child: MouseRegion(
          cursor: SystemMouseCursors.click,
          child: Container(
            padding: const EdgeInsets.symmetric(horizontal: 8, vertical: 4),
            decoration: BoxDecoration(
              color: active ? tokens.brandBlue.withValues(alpha: 0.14) : null,
              borderRadius: BorderRadius.circular(6),
            ),
            child: Row(
              mainAxisSize: MainAxisSize.min,
              children: [
                Icon(
                  icon,
                  size: 13,
                  color: active ? tokens.brandBlue : tokens.textSecondary,
                ),
                const SizedBox(width: 4),
                Text(
                  label,
                  style: TextStyle(
                    fontSize: 11.5,
                    fontWeight: active ? FontWeight.w600 : FontWeight.w400,
                    color: active ? tokens.brandBlue : tokens.textSecondary,
                  ),
                ),
              ],
            ),
          ),
        ),
      );
    }

    return Row(
      children: [
        Container(
          padding: const EdgeInsets.all(2),
          decoration: BoxDecoration(
            color: tokens.cardBg,
            borderRadius: BorderRadius.circular(8),
            border: Border.all(color: tokens.border),
          ),
          child: Row(
            mainAxisSize: MainAxisSize.min,
            children: [
              viewBtn('list', LucideIcons.list, '列表'),
              viewBtn('grid', LucideIcons.layoutGrid, '网格'),
              viewBtn('large', LucideIcons.image, '大图标'),
            ],
          ),
        ),
        const SizedBox(width: 10),
        ShadButton.outline(
          size: ShadButtonSize.sm,
          height: 28,
          padding: const EdgeInsets.symmetric(horizontal: 10),
          onPressed: _promptDefaultQuickDir,
          child: Row(
            mainAxisSize: MainAxisSize.min,
            children: [
              Icon(LucideIcons.folderInput, size: 13, color: tokens.brandBlue),
              const SizedBox(width: 5),
              Text(
                _defaultQuickDir.isNotEmpty
                    ? '默认快捷目录：${_shortDirName(_defaultQuickDir)}'
                    : '设置默认快捷目录',
                style: const TextStyle(fontSize: 11.5),
              ),
            ],
          ),
        ),
        if (_defaultQuickDir.isNotEmpty) ...[
          const SizedBox(width: 6),
          ShadButton.ghost(
            size: ShadButtonSize.sm,
            height: 28,
            padding: const EdgeInsets.symmetric(horizontal: 8),
            onPressed: _ready
                ? () => _load(_local, local: true, path: _defaultQuickDir)
                : null,
            child: const Text('定位到默认目录', style: TextStyle(fontSize: 11.5)),
          ),
        ],
        const Spacer(),
        if (widget.standaloneWindow && widget.onCloseStandalone != null)
          ShadButton.outline(
            size: ShadButtonSize.sm,
            height: 28,
            padding: const EdgeInsets.symmetric(horizontal: 10),
            onPressed: widget.onCloseStandalone,
            child: const Text('关闭窗口', style: TextStyle(fontSize: 11.5)),
          ),
      ],
    );
  }

  String _shortDirName(String path) {
    final clean = path.replaceAll(RegExp(r'[\\/]+$'), '');
    final idx = math.max(clean.lastIndexOf('/'), clean.lastIndexOf(r'\'));
    if (idx >= 0 && idx + 1 < clean.length) return clean.substring(idx + 1);
    return clean;
  }

  Future<void> _promptDefaultQuickDir() async {
    final ctrl = TextEditingController(text: _defaultQuickDir);
    final res = await showShadDialog<String>(
      context: context,
      builder: (ctx) => ShadDialog(
        title: const Text('设置默认快捷传输目录'),
        description: const Text('选择远端文件后可一键快捷下载到此本机目录。'),
        actions: [
          if (_local.path.isNotEmpty && _local.path != '@roots')
            ShadButton.ghost(
              size: ShadButtonSize.sm,
              onPressed: () {
                ctrl.text = _local.path;
              },
              child: const Text('使用当前本机目录'),
            ),
          ShadButton.outline(
            size: ShadButtonSize.sm,
            onPressed: () => Navigator.of(ctx).pop(),
            child: const Text('取消'),
          ),
          ShadButton(
            size: ShadButtonSize.sm,
            onPressed: () => Navigator.of(ctx).pop(ctrl.text.trim()),
            child: const Text('保存'),
          ),
        ],
        child: Padding(
          padding: const EdgeInsets.symmetric(vertical: 10),
          child: ShadInput(
            controller: ctrl,
            autofocus: true,
            placeholder: const Text('输入本机绝对目录路径（留空则清除）'),
          ),
        ),
      ),
    );
    ctrl.dispose();
    if (res != null && mounted) {
      setState(() => _defaultQuickDir = res);
      widget.onDefaultQuickDirChanged?.call(res);
    }
  }

  void _quickDownloadToDefaultDir() {
    if (!_ready || _operationPending || _defaultQuickDir.isEmpty) return;
    final items = _remote.selected.values.where((e) => !e.link).toList();
    if (items.isEmpty) return;
    try {
      for (final item in items) {
        _pendingPathRecords.add(
          _TransferPathRecord(
            name: item.name,
            receiving: true,
            sourcePath: item.path,
            destPath: _defaultQuickDir,
          ),
        );
      }
      widget.client.copy(
        items.map((e) => e.path).toList(),
        _defaultQuickDir,
        download: true,
      );
      setState(() {
        _operationPending = true;
        _error = null;
        _notice = '已加入快捷下载队列 → $_defaultQuickDir';
        _remote.selected.clear();
      });
    } catch (error) {
      setState(() {
        _operationPending = false;
        _error = _transferError(error);
      });
    }
  }

  Widget _buildEntryVisual(
    _DirectoryPane pane,
    _FileEntry entry, {
    required bool local,
    required bool isRoot,
    required double size,
    required FarlinkTokens tokens,
  }) {
    final prefix = local ? 'L:' : 'R:';
    final key = '$prefix${entry.path}';
    final thumb = _thumbnailCache[key];
    if (thumb == null && !_thumbnailCache.containsKey(key)) {
      _wantThumbnail(pane, entry);
    }
    if (thumb != null && thumb.isNotEmpty) {
      return ClipRRect(
        borderRadius: BorderRadius.circular(size >= 40 ? 8 : 4),
        child: Image.memory(
          thumb,
          width: size,
          height: size,
          // A folder or file icon must stay whole. A photo fills its tile.
          fit: entry.directory ? BoxFit.contain : BoxFit.cover,
          filterQuality: FilterQuality.medium,
          gaplessPlayback: true,
          errorBuilder: (_, _, _) => Icon(
            _entryIcon(entry, isRoot),
            size: size * 0.72,
            color: entry.directory ? tokens.brandBlue : tokens.textSecondary,
          ),
        ),
      );
    }
    return Icon(
      _entryIcon(entry, isRoot),
      size: size >= 40 ? size * 0.62 : math.min(size, 15.0),
      color: entry.directory ? tokens.brandBlue : tokens.textSecondary,
    );
  }

  Widget _buildEntryGrid(
    _DirectoryPane pane, {
    required bool local,
    required FarlinkTokens tokens,
    required bool large,
  }) {
    final tileExtent = large ? 124.0 : 94.0;
    final iconSize = large ? 64.0 : 44.0;
    return GridView.builder(
      padding: const EdgeInsets.all(8),
      gridDelegate: SliverGridDelegateWithMaxCrossAxisExtent(
        maxCrossAxisExtent: tileExtent,
        mainAxisSpacing: 8,
        crossAxisSpacing: 8,
        childAspectRatio: large ? 0.86 : 0.90,
      ),
      itemCount: pane.entries.length,
      itemBuilder: (context, index) {
        final entry = pane.entries[index];
        final selected = pane.selected.containsKey(entry.path);
        final canSelect = _ready && !entry.link && pane.path != '@roots';
        return GestureDetector(
          behavior: HitTestBehavior.opaque,
          onTap: canSelect || (entry.directory && _ready)
              ? () => _tapEntry(pane, entry, local: local)
              : null,
          child: Container(
            padding: const EdgeInsets.all(6),
            decoration: BoxDecoration(
              color: selected
                  ? tokens.brandBlue.withValues(alpha: 0.12)
                  : tokens.cardBg,
              borderRadius: BorderRadius.circular(8),
              border: Border.all(
                color: selected
                    ? tokens.brandBlue.withValues(alpha: 0.55)
                    : tokens.border,
              ),
            ),
            child: Column(
              mainAxisAlignment: MainAxisAlignment.center,
              children: [
                Expanded(
                  child: Center(
                    child: _buildEntryVisual(
                      pane,
                      entry,
                      local: local,
                      isRoot: pane.path == '@roots',
                      size: iconSize,
                      tokens: tokens,
                    ),
                  ),
                ),
                const SizedBox(height: 4),
                Text(
                  entry.name,
                  maxLines: 2,
                  textAlign: TextAlign.center,
                  overflow: TextOverflow.ellipsis,
                  style: TextStyle(
                    fontSize: large ? 11.5 : 11,
                    color: tokens.textPrimary,
                  ),
                ),
              ],
            ),
          ),
        );
      },
    );
  }

  Widget _buildTopHeaderRow(FarlinkTokens tokens, String localTitle) {
    final localSelected = _local.selected.length;
    final remoteSelected = _remote.selected.length;
    final isDark = ShadTheme.of(context).brightness == Brightness.dark;

    Widget pillBadge(String text, {bool green = false}) {
      return Container(
        padding: const EdgeInsets.symmetric(horizontal: 7, vertical: 2),
        decoration: BoxDecoration(
          color: green
              ? (isDark ? const Color(0xFF174D2E) : const Color(0xFF22A06B))
              : tokens.softButtonBg,
          borderRadius: BorderRadius.circular(5),
        ),
        child: Text(
          text,
          style: TextStyle(
            fontSize: 11,
            fontWeight: FontWeight.w500,
            color: green ? const Color(0xFFFFFFFF) : tokens.textSecondary,
          ),
        ),
      );
    }

    return LayoutBuilder(
      builder: (context, constraints) {
        final leftBar = Row(
          children: [
            Flexible(
              child: Text(
                localTitle,
                maxLines: 1,
                overflow: TextOverflow.ellipsis,
                style: TextStyle(
                  fontSize: 14,
                  fontWeight: FontWeight.w600,
                  color: tokens.textPrimary,
                ),
              ),
            ),
            const SizedBox(width: 8),
            pillBadge('本机'),
            const Spacer(),
            ShadButton.outline(
              key: const ValueKey('ft-send-local'),
              size: ShadButtonSize.sm,
              height: 28,
              padding: const EdgeInsets.symmetric(horizontal: 10),
              onPressed: _canCopy(download: false)
                  ? () => _copy(download: false)
                  : null,
              child: Row(
                mainAxisSize: MainAxisSize.min,
                children: [
                  Text(
                    localSelected > 0 ? '发送 ($localSelected)' : '发送',
                    style: const TextStyle(fontSize: 12),
                  ),
                  const SizedBox(width: 4),
                  const Icon(LucideIcons.arrowRight, size: 13),
                ],
              ),
            ),
          ],
        );

        final rightBar = Row(
          children: [
            ShadButton.outline(
              key: const ValueKey('ft-send-remote'),
              size: ShadButtonSize.sm,
              height: 28,
              padding: const EdgeInsets.symmetric(horizontal: 10),
              onPressed: _canCopy(download: true)
                  ? () => _copy(download: true)
                  : null,
              child: Row(
                mainAxisSize: MainAxisSize.min,
                children: [
                  const Icon(LucideIcons.arrowLeft, size: 13),
                  const SizedBox(width: 4),
                  Text(
                    remoteSelected > 0 ? '发送 ($remoteSelected)' : '发送',
                    style: const TextStyle(fontSize: 12),
                  ),
                ],
              ),
            ),
            if (_defaultQuickDir.isNotEmpty && remoteSelected > 0) ...[
              const SizedBox(width: 6),
              ShadButton.ghost(
                size: ShadButtonSize.sm,
                height: 28,
                padding: const EdgeInsets.symmetric(horizontal: 8),
                onPressed: _ready && !_operationPending
                    ? _quickDownloadToDefaultDir
                    : null,
                child: const Text('快捷下载', style: TextStyle(fontSize: 11.5)),
              ),
            ],
            const Spacer(),
            pillBadge('远端', green: true),
            const SizedBox(width: 8),
            Flexible(
              child: Text(
                widget.peerName,
                maxLines: 1,
                overflow: TextOverflow.ellipsis,
                style: TextStyle(
                  fontSize: 14,
                  fontWeight: FontWeight.w600,
                  color: tokens.textPrimary,
                ),
              ),
            ),
          ],
        );

        if (constraints.maxWidth < 700) {
          return Column(
            children: [leftBar, const SizedBox(height: 6), rightBar],
          );
        }
        return Row(
          children: [
            Expanded(child: leftBar),
            const SizedBox(width: 12),
            Expanded(child: rightBar),
          ],
        );
      },
    );
  }

  Widget _pane(
    _DirectoryPane pane, {
    required bool local,
    required FarlinkTokens tokens,
  }) {
    if (!local && !_browserSupported) {
      return Container(
        padding: const EdgeInsets.all(16),
        decoration: BoxDecoration(
          color: tokens.cardBg,
          border: Border.all(color: tokens.border),
          borderRadius: BorderRadius.circular(10),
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
              Text('可从左侧选择普通文件，点击「发送 ➔」发送到对方配置的接收目录。'),
              SizedBox(height: 8),
              Text(
                '对方未提供远程目录浏览和取回接口，不能在这里浏览或主动取回文件、发送文件夹。'
                '对方主动发送的文件保存到本机核心配置的接收目录（未配置时为桌面）。',
              ),
            ],
          ),
        ),
      );
    }
    final canGoUp =
        _ready &&
        !pane.loading &&
        ((pane.parent.isNotEmpty && pane.parent != pane.path) ||
            (pane.path.isNotEmpty && pane.path != '@roots'));
    final canGoBack = _ready && !pane.loading && pane.historyIndex > 0;
    final canMkdir = _ready && !pane.loading && pane.path != '@roots';

    final selectable = pane.entries
        .where((e) => !e.link && pane.path != '@roots')
        .toList();
    final allSelected =
        selectable.isNotEmpty &&
        selectable.every((e) => pane.selected.containsKey(e.path));

    final panel = Container(
      key: ValueKey(local ? 'file-drop-local' : 'file-drop-remote'),
      decoration: BoxDecoration(
        color: tokens.workspaceBg,
        border: Border.all(color: tokens.border),
        borderRadius: BorderRadius.circular(10),
        boxShadow: const [
          BoxShadow(
            color: Color(0x0A000000),
            blurRadius: 8,
            offset: Offset(0, 2),
          ),
        ],
      ),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: [
          Padding(
            padding: const EdgeInsets.fromLTRB(8, 8, 8, 6),
            child: Row(
              children: [
                _NavIconGroup(
                  canBack: canGoBack,
                  canUp: canGoUp,
                  canRefresh: _ready,
                  canMkdir: canMkdir,
                  onBack: () => _goBack(pane),
                  onUp: () => _goUp(pane),
                  onRefresh: () => _load(
                    pane,
                    local: local,
                    path: pane.pathInput.text,
                    recordHistory: false,
                  ),
                  onMkdir: () => _promptNewFolder(pane),
                ),
                const SizedBox(width: 8),
                Expanded(child: _buildPathCombo(pane, local: local, tokens: tokens)),
              ],
            ),
          ),
          if (pane.nativeQuickAccess.isNotEmpty)
            SizedBox(
              height: 32,
              child: Listener(
                onPointerSignal: (event) {
                  if (event is PointerScrollEvent &&
                      pane.quickJumpScrollCtrl.hasClients) {
                    final delta = event.scrollDelta.dx != 0
                        ? event.scrollDelta.dx
                        : event.scrollDelta.dy;
                    if (delta != 0) {
                      final pos = pane.quickJumpScrollCtrl.position;
                      final target = (pos.pixels + delta)
                          .clamp(pos.minScrollExtent, pos.maxScrollExtent);
                      pane.quickJumpScrollCtrl.jumpTo(target);
                    }
                  }
                },
                child: ScrollConfiguration(
                  behavior: ScrollConfiguration.of(context).copyWith(
                    dragDevices: const {
                      PointerDeviceKind.touch,
                      PointerDeviceKind.mouse,
                      PointerDeviceKind.trackpad,
                    },
                  ),
                  child: ListView.separated(
                    controller: pane.quickJumpScrollCtrl,
                    scrollDirection: Axis.horizontal,
                    padding: const EdgeInsets.fromLTRB(8, 0, 8, 6),
                    itemCount: pane.nativeQuickAccess.length,
                    separatorBuilder: (_, _) => const SizedBox(width: 6),
                    itemBuilder: (ctx, i) {
                      final qa = pane.nativeQuickAccess[i];
                      final active = pane.path == qa.path;
                      return GestureDetector(
                        onTap: _ready
                            ? () => _load(pane, local: local, path: qa.path)
                            : null,
                        child: MouseRegion(
                          cursor: SystemMouseCursors.click,
                          child: Container(
                            padding: const EdgeInsets.symmetric(
                              horizontal: 8,
                              vertical: 2,
                            ),
                            decoration: BoxDecoration(
                              color: active
                                  ? tokens.brandBlue.withValues(alpha: 0.14)
                                  : tokens.softButtonBg,
                              borderRadius: BorderRadius.circular(6),
                              border: Border.all(
                                color: active
                                    ? tokens.brandBlue.withValues(alpha: 0.45)
                                    : tokens.border,
                              ),
                            ),
                            child: Row(
                              mainAxisSize: MainAxisSize.min,
                              children: [
                                Builder(
                                  builder: (_) {
                                    final qaThumb = _thumbnailCache[
                                        '${local ? 'L:' : 'R:'}${qa.path}'];
                                    if (qaThumb != null && qaThumb.isNotEmpty) {
                                      return Image.memory(
                                        qaThumb,
                                        width: 14,
                                        height: 14,
                                        fit: BoxFit.contain,
                                        gaplessPlayback: true,
                                        errorBuilder: (_, _, _) => Icon(
                                          qa.icon,
                                          size: 12,
                                          color: active
                                              ? tokens.brandBlue
                                              : tokens.textSecondary,
                                        ),
                                      );
                                    }
                                    return Icon(
                                      qa.icon,
                                      size: 12,
                                      color: active
                                          ? tokens.brandBlue
                                          : tokens.textSecondary,
                                    );
                                  },
                                ),
                                const SizedBox(width: 4),
                                Text(
                                  qa.label,
                                  style: TextStyle(
                                    fontSize: 11,
                                    color: active
                                        ? tokens.brandBlue
                                        : tokens.textPrimary,
                                  ),
                                ),
                              ],
                            ),
                          ),
                        ),
                      );
                    },
                  ),
                ),
              ),
            ),
          Container(height: 1, color: tokens.separator),
          if (_viewMode == 'list') ...[
            _buildPaneTableHeader(pane, tokens, allSelected, selectable),
            Container(height: 1, color: tokens.separator),
          ],
          Expanded(
            child: pane.loading
                ? Center(
                    child: Text(
                      '正在读取目录…',
                      style: TextStyle(fontSize: 12.5, color: tokens.textMuted),
                    ),
                  )
                : pane.error != null
                ? SingleChildScrollView(
                    padding: const EdgeInsets.all(12),
                    child: Text(
                      pane.error!,
                      style: TextStyle(fontSize: 12.5, color: tokens.danger),
                    ),
                  )
                : pane.entries.isEmpty
                ? Center(
                    child: Text(
                      '目录为空',
                      style: TextStyle(fontSize: 12.5, color: tokens.textMuted),
                    ),
                  )
                : _viewMode == 'list'
                ? ListView.builder(
                    itemCount: pane.entries.length,
                    itemExtent: 34,
                    itemBuilder: (context, index) => _buildEntryRow(
                      pane,
                      pane.entries[index],
                      local: local,
                      tokens: tokens,
                    ),
                  )
                : _buildEntryGrid(
                    pane,
                    local: local,
                    tokens: tokens,
                    large: _viewMode == 'large',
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

  Widget _buildPathCombo(
    _DirectoryPane pane, {
    required bool local,
    required FarlinkTokens tokens,
  }) {
    final quickItems = pane.buildQuickAccessItems();
    return LayoutBuilder(
      builder: (_, box) {
        final popoverWidth = math.max(260.0, box.maxWidth);
        return ShadPopover(
          controller: pane.quickAccessCtrl,
          anchor: const ShadAnchorAuto(offset: Offset(0, 4)),
          popover: (_) => Container(
            width: popoverWidth,
            constraints: const BoxConstraints(maxHeight: 340),
            padding: const EdgeInsets.symmetric(vertical: 6),
            decoration: BoxDecoration(
              color: tokens.workspaceBg,
              borderRadius: BorderRadius.circular(10),
              border: Border.all(color: tokens.border),
              boxShadow: const [
                BoxShadow(
                  color: Color(0x22000000),
                  blurRadius: 18,
                  offset: Offset(0, 8),
                ),
              ],
            ),
            child: SingleChildScrollView(
              child: Column(
                mainAxisSize: MainAxisSize.min,
                children: [
                  for (final item in quickItems)
                    _QuickAccessRow(
                      item: item,
                      active: pane.path == item.path,
                      onTap: () {
                        pane.quickAccessCtrl.hide();
                        _load(pane, local: local, path: item.path);
                      },
                    ),
                ],
              ),
            ),
          ),
          child: Container(
            height: 30,
            decoration: BoxDecoration(
              color: tokens.cardBg,
              borderRadius: BorderRadius.circular(7),
              border: Border.all(color: tokens.border),
            ),
            child: Row(
              children: [
                const SizedBox(width: 8),
                Icon(
                  pane.path == '@roots'
                      ? LucideIcons.monitor
                      : LucideIcons.folder,
                  size: 14,
                  color: tokens.brandBlue,
                ),
                const SizedBox(width: 4),
                Expanded(
                  child: Semantics(
                    label: '${local ? '本机' : '远端'}目录路径',
                    child: ShadInput(
                      controller: pane.pathInput,
                      focusNode: pane.pathFocusNode,
                      readOnly: !_ready,
                      padding: const EdgeInsets.symmetric(
                        horizontal: 4,
                        vertical: 4,
                      ),
                      decoration: const ShadDecoration(
                        border: ShadBorder.none,
                        focusedBorder: ShadBorder.none,
                        secondaryBorder: ShadBorder.none,
                        secondaryFocusedBorder: ShadBorder.none,
                        disableSecondaryBorder: true,
                      ),
                      style: TextStyle(fontSize: 12, color: tokens.textPrimary),
                      onSubmitted: (value) =>
                          _load(pane, local: local, path: value.trim()),
                    ),
                  ),
                ),
                GestureDetector(
                  onTap: _ready ? pane.quickAccessCtrl.toggle : null,
                  child: MouseRegion(
                    cursor: SystemMouseCursors.click,
                    child: Container(
                      width: 26,
                      height: 28,
                      alignment: Alignment.center,
                      child: Icon(
                        LucideIcons.chevronsUpDown,
                        size: 13,
                        color: tokens.textMuted,
                        semanticLabel: '${local ? '本机' : '远端'}快速访问',
                      ),
                    ),
                  ),
                ),
              ],
            ),
          ),
        );
      },
    );
  }

  Widget _buildPaneTableHeader(
    _DirectoryPane pane,
    FarlinkTokens tokens,
    bool allSelected,
    List<_FileEntry> selectable,
  ) {
    Widget sortHeader(String title, _SortColumn col, int flex) {
      final active = pane.sortColumn == col;
      return Expanded(
        flex: flex,
        child: GestureDetector(
          behavior: HitTestBehavior.opaque,
          onTap: () => setState(() => pane.toggleSort(col)),
          child: MouseRegion(
            cursor: SystemMouseCursors.click,
            child: Row(
              children: [
                Flexible(
                  child: Text(
                    title,
                    maxLines: 1,
                    overflow: TextOverflow.ellipsis,
                    style: TextStyle(
                      fontSize: 11.5,
                      fontWeight: active ? FontWeight.w600 : FontWeight.w500,
                      color: active ? tokens.textPrimary : tokens.textMuted,
                    ),
                  ),
                ),
                if (active) ...[
                  const SizedBox(width: 3),
                  Icon(
                    pane.sortAscending
                        ? LucideIcons.chevronUp
                        : LucideIcons.chevronDown,
                    size: 11,
                    color: tokens.textMuted,
                  ),
                ],
              ],
            ),
          ),
        ),
      );
    }

    return Container(
      height: 28,
      padding: const EdgeInsets.symmetric(horizontal: 10),
      color: tokens.cardBg,
      child: Row(
        children: [
          ShadCheckbox(
            value: allSelected,
            enabled: _ready && selectable.isNotEmpty,
            onChanged: (checked) => setState(() {
              if (checked) {
                for (final e in selectable) {
                  pane.selected[e.path] = e;
                }
              } else {
                pane.selected.clear();
              }
            }),
          ),
          const SizedBox(width: 8),
          sortHeader('名称', _SortColumn.name, 5),
          sortHeader('修改日期', _SortColumn.modified, 3),
          sortHeader('类型', _SortColumn.type, 2),
          sortHeader('大小', _SortColumn.size, 2),
        ],
      ),
    );
  }

  Widget _buildEntryRow(
    _DirectoryPane pane,
    _FileEntry entry, {
    required bool local,
    required FarlinkTokens tokens,
  }) {
    final selected = pane.selected.containsKey(entry.path);
    final canSelect = _ready && !entry.link && pane.path != '@roots';
    final row = Semantics(
      key: ValueKey('${local ? 'local' : 'remote'}:${entry.path}'),
      selected: selected,
      label:
          '${entry.directory ? '文件夹' : '文件'} ${entry.name}${entry.link ? '，符号链接不可传输' : ''}',
      child: GestureDetector(
        behavior: HitTestBehavior.opaque,
        onTap: canSelect || (entry.directory && _ready)
            ? () => _tapEntry(pane, entry, local: local)
            : null,
        child: Container(
          height: 34,
          padding: const EdgeInsets.symmetric(horizontal: 10),
          color: selected ? tokens.sidebarSelectedBg : null,
          child: Row(
            children: [
              ShadCheckbox(
                value: selected,
                enabled: canSelect,
                onChanged: (checked) => setState(() {
                  if (checked) {
                    pane.selected[entry.path] = entry;
                  } else {
                    pane.selected.remove(entry.path);
                  }
                }),
              ),
              const SizedBox(width: 8),
              Expanded(
                flex: 5,
                child: Row(
                  children: [
                    _buildEntryVisual(
                      pane,
                      entry,
                      local: local,
                      isRoot: pane.path == '@roots',
                      size: 18,
                      tokens: tokens,
                    ),
                    const SizedBox(width: 6),
                    Expanded(
                      child: Text(
                        entry.name,
                        maxLines: 1,
                        overflow: TextOverflow.ellipsis,
                        style: TextStyle(
                          fontSize: 12,
                          color: tokens.textPrimary,
                        ),
                      ),
                    ),
                    if (entry.directory && _ready)
                      GestureDetector(
                        onTap: () => _load(pane, local: local, path: entry.path),
                        child: MouseRegion(
                          cursor: SystemMouseCursors.click,
                          child: Padding(
                            padding: const EdgeInsets.symmetric(horizontal: 4),
                            child: Icon(
                              LucideIcons.chevronRight,
                              size: 13,
                              color: tokens.textMuted,
                              semanticLabel: '打开文件夹 ${entry.name}',
                            ),
                          ),
                        ),
                      ),
                  ],
                ),
              ),
              Expanded(
                flex: 3,
                child: Text(
                  entry.modifiedDisplay,
                  maxLines: 1,
                  overflow: TextOverflow.ellipsis,
                  style: TextStyle(fontSize: 11.5, color: tokens.textSecondary),
                ),
              ),
              Expanded(
                flex: 2,
                child: Text(
                  entry.typeLabel,
                  maxLines: 1,
                  overflow: TextOverflow.ellipsis,
                  style: TextStyle(fontSize: 11.5, color: tokens.textSecondary),
                ),
              ),
              Expanded(
                flex: 2,
                child: Text(
                  entry.directory ? '--' : _formatSize(entry.size),
                  maxLines: 1,
                  overflow: TextOverflow.ellipsis,
                  style: TextStyle(
                    fontSize: 11.5,
                    color: tokens.textSecondary,
                    fontFeatures: const [FontFeature.tabularFigures()],
                  ),
                ),
              ),
            ],
          ),
        ),
      ),
    );
    if (!_ready || !_browserSupported || entry.link || pane.path == '@roots') {
      return row;
    }
    return Draggable<_FileDrag>(
      data: _FileDrag(
        local,
        pane.path,
        selected ? pane.selected.values.toList() : [entry],
      ),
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

  Widget _buildTransferList(FarlinkTokens tokens) {
    final allTasks = _snapshot?.tasks ?? const <FarlinkFileTransferTask>[];
    final dismissed = _dismissedIds;
    final tasks = allTasks.where((t) => !dismissed.contains(t.id)).toList();
    final completedCount = allTasks.where((t) => t.status == 'completed').length;
    final hasCancelable = tasks.any(
      (t) => t.canCancel && _ready && (!t.receiving || _browserSupported),
    );
    final hasFinished = tasks.any((t) => !t.canCancel);
    final isDark = ShadTheme.of(context).brightness == Brightness.dark;

    Widget dirBadge(bool isRemote) => Container(
      padding: const EdgeInsets.symmetric(horizontal: 5, vertical: 1),
      decoration: BoxDecoration(
        color: isRemote
            ? (isDark ? const Color(0xFF174D2E) : const Color(0xFF22A06B))
            : tokens.softButtonBg,
        borderRadius: BorderRadius.circular(4),
      ),
      child: Text(
        isRemote ? '远端' : '本机',
        style: TextStyle(
          fontSize: 10,
          fontWeight: FontWeight.w500,
          color: isRemote ? const Color(0xFFFFFFFF) : tokens.textSecondary,
        ),
      ),
    );

    return Container(
      decoration: BoxDecoration(
        color: tokens.workspaceBg,
        border: Border.all(color: tokens.border),
        borderRadius: BorderRadius.circular(10),
      ),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: [
          Padding(
            padding: const EdgeInsets.fromLTRB(12, 8, 10, 8),
            child: Row(
              children: [
                Text(
                  '传输列表',
                  style: TextStyle(
                    fontSize: 13.5,
                    fontWeight: FontWeight.w600,
                    color: tokens.textPrimary,
                  ),
                ),
                const SizedBox(width: 8),
                Text(
                  '已传输 $completedCount 个文件',
                  style: TextStyle(fontSize: 12, color: tokens.textMuted),
                ),
                const Spacer(),
                ShadButton.outline(
                  size: ShadButtonSize.sm,
                  height: 26,
                  padding: const EdgeInsets.symmetric(horizontal: 8),
                  onPressed: hasCancelable ? () => _cancelAll(tasks) : null,
                  child: const Row(
                    mainAxisSize: MainAxisSize.min,
                    children: [
                      Icon(LucideIcons.circleX, size: 12),
                      SizedBox(width: 4),
                      Text('全部取消', style: TextStyle(fontSize: 11.5)),
                    ],
                  ),
                ),
                const SizedBox(width: 6),
                ShadButton.outline(
                  size: ShadButtonSize.sm,
                  height: 26,
                  padding: const EdgeInsets.symmetric(horizontal: 8),
                  onPressed: hasFinished ? () => _clearFinished(tasks) : null,
                  child: const Row(
                    mainAxisSize: MainAxisSize.min,
                    children: [
                      Icon(LucideIcons.trash2, size: 12),
                      SizedBox(width: 4),
                      Text('清除完结任务', style: TextStyle(fontSize: 11.5)),
                    ],
                  ),
                ),
              ],
            ),
          ),
          Container(height: 1, color: tokens.separator),
          Container(
            height: 28,
            padding: const EdgeInsets.symmetric(horizontal: 12),
            color: tokens.cardBg,
            child: Row(
              children: [
                Expanded(
                  flex: 3,
                  child: Text(
                    '名称',
                    style: TextStyle(fontSize: 11.5, color: tokens.textMuted),
                  ),
                ),
                Expanded(
                  flex: 2,
                  child: Text(
                    '状态',
                    style: TextStyle(fontSize: 11.5, color: tokens.textMuted),
                  ),
                ),
                Expanded(
                  flex: 2,
                  child: Text(
                    '大小',
                    style: TextStyle(fontSize: 11.5, color: tokens.textMuted),
                  ),
                ),
                Expanded(
                  flex: 3,
                  child: Text(
                    '发送路径',
                    style: TextStyle(fontSize: 11.5, color: tokens.textMuted),
                  ),
                ),
                Expanded(
                  flex: 3,
                  child: Text(
                    '接收路径',
                    style: TextStyle(fontSize: 11.5, color: tokens.textMuted),
                  ),
                ),
                SizedBox(
                  width: 52,
                  child: Text(
                    '操作',
                    textAlign: TextAlign.center,
                    style: TextStyle(fontSize: 11.5, color: tokens.textMuted),
                  ),
                ),
              ],
            ),
          ),
          Container(height: 1, color: tokens.separator),
          Expanded(
            child: tasks.isEmpty
                ? Center(
                    child: Text(
                      _operationPending ? '等待对方准备文件…' : '暂无传输任务',
                      style: TextStyle(fontSize: 12.5, color: tokens.textMuted),
                    ),
                  )
                : ListView.separated(
                    itemCount: tasks.length,
                    separatorBuilder: (_, __) =>
                        Container(height: 1, color: tokens.separator),
                    itemBuilder: (context, index) {
                      final task = tasks[index];
                      final progress = task.size == 0
                          ? (task.status == 'completed' ? 1.0 : 0.0)
                          : (task.transferred / task.size).clamp(0.0, 1.0);
                      final record = _taskPathRecords[task.id];
                      final sendPath = task.receiving
                          ? (record?.sourcePath ?? '远端')
                          : (task.localPath.isNotEmpty
                                ? task.localPath
                                : (record?.sourcePath ?? '本机'));
                      final recvPath = task.receiving
                          ? (task.localPath.isNotEmpty
                                ? task.localPath
                                : (record?.destPath ?? '本机'))
                          : (record?.destPath ?? '远端');

                      return Container(
                        key: ValueKey(task.id),
                        height: 40,
                        padding: const EdgeInsets.symmetric(horizontal: 12),
                        child: Row(
                          children: [
                            Expanded(
                              flex: 3,
                              child: Row(
                                children: [
                                  Icon(
                                    LucideIcons.file,
                                    size: 14,
                                    color: tokens.textSecondary,
                                  ),
                                  const SizedBox(width: 6),
                                  Expanded(
                                    child: Text(
                                      task.name,
                                      maxLines: 1,
                                      overflow: TextOverflow.ellipsis,
                                      style: TextStyle(
                                        fontSize: 12,
                                        color: tokens.textPrimary,
                                      ),
                                    ),
                                  ),
                                ],
                              ),
                            ),
                            Expanded(
                              flex: 2,
                              child: _buildTaskStatusCell(
                                task,
                                progress,
                                tokens,
                              ),
                            ),
                            Expanded(
                              flex: 2,
                              child: Text(
                                _formatSize(task.size),
                                style: TextStyle(
                                  fontSize: 12,
                                  color: tokens.textPrimary,
                                  fontFeatures: const [
                                    FontFeature.tabularFigures(),
                                  ],
                                ),
                              ),
                            ),
                            Expanded(
                              flex: 3,
                              child: Row(
                                children: [
                                  dirBadge(task.receiving),
                                  const SizedBox(width: 5),
                                  Expanded(
                                    child: Text(
                                      sendPath,
                                      maxLines: 1,
                                      overflow: TextOverflow.ellipsis,
                                      style: TextStyle(
                                        fontSize: 11.5,
                                        color: tokens.textSecondary,
                                      ),
                                    ),
                                  ),
                                ],
                              ),
                            ),
                            Expanded(
                              flex: 3,
                              child: Row(
                                children: [
                                  dirBadge(!task.receiving),
                                  const SizedBox(width: 5),
                                  Expanded(
                                    child: Text(
                                      recvPath,
                                      maxLines: 1,
                                      overflow: TextOverflow.ellipsis,
                                      style: TextStyle(
                                        fontSize: 11.5,
                                        color: tokens.textSecondary,
                                      ),
                                    ),
                                  ),
                                ],
                              ),
                            ),
                            SizedBox(
                              width: 52,
                              child: Center(
                                child: task.canCancel
                                    ? ShadButton.ghost(
                                        size: ShadButtonSize.sm,
                                        width: 28,
                                        height: 28,
                                        padding: EdgeInsets.zero,
                                        onPressed: _ready &&
                                                (!task.receiving ||
                                                    _browserSupported)
                                            ? () => _cancel(task)
                                            : null,
                                        child: Icon(
                                          LucideIcons.circleX,
                                          size: 14,
                                          color: tokens.danger,
                                          semanticLabel: '取消传输',
                                        ),
                                      )
                                    : ShadButton.ghost(
                                        size: ShadButtonSize.sm,
                                        width: 28,
                                        height: 28,
                                        padding: EdgeInsets.zero,
                                        onPressed: () => setState(
                                          () => _dismissedIds.add(task.id),
                                        ),
                                        child: Icon(
                                          LucideIcons.trash2,
                                          size: 14,
                                          color: tokens.textMuted,
                                          semanticLabel: '移除任务记录',
                                        ),
                                      ),
                              ),
                            ),
                          ],
                        ),
                      );
                    },
                  ),
          ),
        ],
      ),
    );
  }

  Widget _buildTaskStatusCell(
    FarlinkFileTransferTask task,
    double progress,
    FarlinkTokens tokens,
  ) {
    if (task.status == 'completed') {
      return Row(
        children: [
          Icon(LucideIcons.check, size: 13.5, color: tokens.brandBlue),
          const SizedBox(width: 4),
          Text(
            task.receiving ? '已接收' : '已发送',
            style: TextStyle(fontSize: 12, color: tokens.textPrimary),
          ),
        ],
      );
    }
    if (task.status == 'cancelled' || task.status == 'cancelling') {
      return Text(
        task.status == 'cancelling' ? '取消中' : '已取消',
        style: TextStyle(fontSize: 12, color: tokens.textMuted),
      );
    }
    if (task.status == 'failed') {
      return Text(
        '传输失败',
        style: TextStyle(fontSize: 12, color: tokens.danger),
      );
    }
    final pct = (progress * 100).round();
    final rate = task.rateBps > 0 ? ' · ${_formatSize(task.rateBps ~/ 8)}/s' : '';
    return Padding(
      padding: const EdgeInsets.only(right: 8),
      child: Column(
        mainAxisAlignment: MainAxisAlignment.center,
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: [
          Text(
            '${task.status == 'queued' ? '排队中' : '$pct%'}$rate',
            maxLines: 1,
            overflow: TextOverflow.ellipsis,
            style: TextStyle(fontSize: 11, color: tokens.textSecondary),
          ),
          const SizedBox(height: 3),
          ShadProgress(
            value: progress,
            minHeight: 4,
            semanticsLabel: '${task.name}传输进度',
            semanticsValue: '$pct%',
          ),
        ],
      ),
    );
  }
}

class _NavIconGroup extends StatelessWidget {
  const _NavIconGroup({
    required this.canBack,
    required this.canUp,
    required this.canRefresh,
    required this.canMkdir,
    required this.onBack,
    required this.onUp,
    required this.onRefresh,
    required this.onMkdir,
  });

  final bool canBack;
  final bool canUp;
  final bool canRefresh;
  final bool canMkdir;
  final VoidCallback onBack;
  final VoidCallback onUp;
  final VoidCallback onRefresh;
  final VoidCallback onMkdir;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    Widget btn(IconData icon, String label, bool enabled, VoidCallback onTap) {
      return ShadButton.ghost(
        size: ShadButtonSize.sm,
        width: 26,
        height: 28,
        padding: EdgeInsets.zero,
        onPressed: enabled ? onTap : null,
        child: Icon(
          icon,
          size: 14,
          color: enabled ? tokens.textPrimary : tokens.textMuted,
          semanticLabel: label,
        ),
      );
    }

    return Container(
      height: 30,
      decoration: BoxDecoration(
        color: tokens.cardBg,
        borderRadius: BorderRadius.circular(7),
        border: Border.all(color: tokens.border),
      ),
      child: Row(
        mainAxisSize: MainAxisSize.min,
        children: [
          btn(LucideIcons.chevronLeft, '后退', canBack, onBack),
          btn(LucideIcons.chevronUp, '上一级', canUp, onUp),
          btn(LucideIcons.rotateCw, '刷新', canRefresh, onRefresh),
          btn(LucideIcons.folderPlus, '新建文件夹', canMkdir, onMkdir),
        ],
      ),
    );
  }
}

class _QuickAccessRow extends StatefulWidget {
  const _QuickAccessRow({
    required this.item,
    required this.active,
    required this.onTap,
  });

  final _QuickAccessItem item;
  final bool active;
  final VoidCallback onTap;

  @override
  State<_QuickAccessRow> createState() => _QuickAccessRowState();
}

class _QuickAccessRowState extends State<_QuickAccessRow> {
  bool _hovered = false;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    return MouseRegion(
      cursor: SystemMouseCursors.click,
      onEnter: (_) => setState(() => _hovered = true),
      onExit: (_) => setState(() => _hovered = false),
      child: GestureDetector(
        onTap: widget.onTap,
        child: Container(
          height: 30,
          margin: const EdgeInsets.symmetric(horizontal: 6),
          padding: const EdgeInsets.symmetric(horizontal: 8),
          decoration: BoxDecoration(
            color: _hovered || widget.active ? tokens.sidebarSelectedBg : null,
            borderRadius: BorderRadius.circular(6),
          ),
          child: Row(
            children: [
              SizedBox(
                width: 14,
                child: widget.active
                    ? Icon(LucideIcons.check, size: 12, color: tokens.brandBlue)
                    : null,
              ),
              const SizedBox(width: 4),
              Icon(widget.item.icon, size: 14, color: tokens.brandBlue),
              const SizedBox(width: 8),
              Expanded(
                child: Text(
                  widget.item.label,
                  maxLines: 1,
                  overflow: TextOverflow.ellipsis,
                  style: TextStyle(fontSize: 12, color: tokens.textPrimary),
                ),
              ),
            ],
          ),
        ),
      ),
    );
  }
}

class _DirectoryPane {
  _DirectoryPane({required this.isLocal});

  final bool isLocal;
  final pathInput = TextEditingController();
  final pathFocusNode = FocusNode();
  final quickAccessCtrl = ShadPopoverController();
  final quickJumpScrollCtrl = ScrollController();
  String path = '';
  String parent = '';
  String homePath = '';
  int requestId = 0;
  int rootsRequestId = 0;
  int quickAccessRequestId = 0;
  int thumbRequestId = 0;
  bool thumbRequestScheduled = false;
  final Set<String> thumbRequested = <String>{};
  // Insertion ordered: the most recently built rows are served first.
  final Set<String> thumbWanted = <String>{};
  bool usedRememberedStartPath = false;
  bool loading = false;
  bool pendingRecordHistory = true;
  String? error;
  List<_FileEntry> rawEntries = const [];
  List<_FileEntry> entries = const [];
  List<_FileEntry> rootEntries = const [];
  List<_QuickAccessItem> nativeQuickAccess = const [];
  final List<_QuickAccessItem> quickFolders = [];
  final selected = <String, _FileEntry>{};
  final List<String> history = [];
  int historyIndex = -1;
  _SortColumn sortColumn = _SortColumn.name;
  bool sortAscending = true;

  void detectQuickFolders(List<_FileEntry> homeEntries) {
    quickFolders.clear();
    const candidates = [
      ('Documents', '文档', LucideIcons.fileText),
      ('Desktop', '桌面', LucideIcons.monitor),
      ('Pictures', '图片', LucideIcons.image),
      ('Videos', '视频', LucideIcons.video),
      ('Movies', '视频', LucideIcons.video),
      ('Music', '音乐', LucideIcons.music),
      ('Downloads', '下载', LucideIcons.download),
    ];
    for (final (folderName, label, icon) in candidates) {
      for (final entry in homeEntries) {
        if (entry.directory &&
            entry.name.toLowerCase() == folderName.toLowerCase()) {
          quickFolders.add(
            _QuickAccessItem(label: label, path: entry.path, icon: icon),
          );
          break;
        }
      }
    }
  }

  List<_QuickAccessItem> buildQuickAccessItems() {
    final seen = <String>{};
    final items = <_QuickAccessItem>[
      const _QuickAccessItem(
        label: '此电脑',
        path: '@roots',
        icon: LucideIcons.monitor,
      ),
    ];
    seen.add('@roots');
    for (final qa in nativeQuickAccess) {
      if (seen.add(qa.path.toLowerCase())) items.add(qa);
    }
    for (final root in rootEntries) {
      if (seen.add(root.path.toLowerCase())) {
        items.add(
          _QuickAccessItem(
            label: root.name,
            path: root.path,
            icon: LucideIcons.hardDrive,
          ),
        );
      }
    }
    if (homePath.isNotEmpty && seen.add(homePath.toLowerCase())) {
      items.add(
        _QuickAccessItem(
          label: '主目录',
          path: homePath,
          icon: LucideIcons.house,
        ),
      );
    }
    for (final q in quickFolders) {
      if (seen.add(q.path.toLowerCase())) items.add(q);
    }
    return items;
  }

  void toggleSort(_SortColumn column) {
    if (sortColumn == column) {
      sortAscending = !sortAscending;
    } else {
      sortColumn = column;
      sortAscending = true;
    }
    sortEntries();
  }

  void sortEntries() {
    final list = List<_FileEntry>.from(rawEntries);
    list.sort((a, b) {
      if (a.directory != b.directory) return a.directory ? -1 : 1;
      final cmp = switch (sortColumn) {
        _SortColumn.name =>
          a.name.toLowerCase().compareTo(b.name.toLowerCase()),
        _SortColumn.modified => a.modifiedMs.compareTo(b.modifiedMs),
        _SortColumn.type => a.typeLabel.compareTo(b.typeLabel),
        _SortColumn.size => a.size.compareTo(b.size),
      };
      return sortAscending ? cmp : -cmp;
    });
    entries = list;
  }
}

class _FileEntry {
  const _FileEntry({
    required this.name,
    required this.path,
    required this.directory,
    required this.size,
    required this.link,
    this.modified = '',
    this.modifiedMs = 0,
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
      modified: json['modified'] as String? ?? '',
      modifiedMs: (json['modified_ms'] as num?)?.toInt() ?? 0,
    );
  }

  final String name;
  final String path;
  final bool directory;
  final int size;
  final bool link;
  final String modified;
  final int modifiedMs;

  String get modifiedDisplay {
    if (modified.isEmpty) return '--';
    final parts = modified.split(' ');
    if (parts.isEmpty) return modified;
    final date = parts.first.split('-');
    if (date.length == 3) {
      final m = int.tryParse(date[1]);
      final d = int.tryParse(date[2]);
      if (m != null && d != null) {
        return '${date[0]}年$m月$d日';
      }
    }
    return modified;
  }

  String get typeLabel {
    if (link) return '符号链接';
    if (directory) return '文件夹';
    final dot = name.lastIndexOf('.');
    if (dot <= 0 || dot == name.length - 1) return '文件';
    final ext = name.substring(dot + 1).toLowerCase();
    return switch (ext) {
      'dmg' => '磁盘镜像',
      'zip' || 'gz' || 'tar' || '7z' || 'rar' => '压缩文件',
      'png' || 'jpg' || 'jpeg' || 'gif' || 'webp' || 'svg' => '图片',
      'mp4' || 'mov' || 'mkv' || 'avi' => '视频',
      'mp3' || 'wav' || 'flac' || 'aac' => '音频',
      'pdf' => 'PDF 文档',
      'md' || 'txt' || 'log' => '文本文档',
      'exe' || 'msi' || 'app' => '应用程序',
      _ => '${ext.toUpperCase()} 文件',
    };
  }
}

IconData _quickAccessIconForKind(String kind) => switch (kind) {
  'desktop' => LucideIcons.monitor,
  'downloads' => LucideIcons.download,
  'documents' => LucideIcons.fileText,
  'pictures' => LucideIcons.image,
  'videos' => LucideIcons.video,
  'music' => LucideIcons.music,
  'home' => LucideIcons.house,
  'applications' => LucideIcons.appWindow,
  'pinned' => LucideIcons.pin,
  'drive' => LucideIcons.hardDrive,
  _ => LucideIcons.folder,
};

IconData _entryIcon(_FileEntry entry, bool isRoot) {
  if (isRoot) return LucideIcons.hardDrive;
  if (entry.directory) return LucideIcons.folder;
  if (entry.link) return LucideIcons.link;
  final dot = entry.name.lastIndexOf('.');
  if (dot > 0) {
    final ext = entry.name.substring(dot + 1).toLowerCase();
    if (const {'png', 'jpg', 'jpeg', 'gif', 'webp', 'bmp', 'svg', 'heic'}
        .contains(ext)) {
      return LucideIcons.image;
    }
    if (const {'mp4', 'mov', 'mkv', 'avi', 'webm', 'flv'}.contains(ext)) {
      return LucideIcons.video;
    }
    if (const {'mp3', 'wav', 'flac', 'aac', 'ogg', 'm4a'}.contains(ext)) {
      return LucideIcons.music;
    }
    if (const {'pdf', 'doc', 'docx', 'xls', 'xlsx', 'ppt', 'pptx', 'txt', 'md'}
        .contains(ext)) {
      return LucideIcons.fileText;
    }
    if (const {'exe', 'msi', 'app', 'dmg', 'apk', 'pkg'}.contains(ext)) {
      return LucideIcons.appWindow;
    }
    if (const {'zip', 'gz', 'tar', '7z', 'rar', 'xz'}.contains(ext)) {
      return LucideIcons.fileArchive;
    }
  }
  return LucideIcons.file;
}

String _formatSize(int value) {
  if (value < 1024) return '$value B';
  if (value < 1024 * 1024) return '${(value / 1024).toStringAsFixed(2)} KB';
  if (value < 1024 * 1024 * 1024) {
    return '${(value / (1024 * 1024)).toStringAsFixed(2)} MB';
  }
  return '${(value / (1024 * 1024 * 1024)).toStringAsFixed(2)} GB';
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
    'already_exists' => '同名文件夹已存在。',
    'invalid_name' => '文件夹名称无效。',
    'unsupported' => '对方版本暂不支持此操作。',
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
