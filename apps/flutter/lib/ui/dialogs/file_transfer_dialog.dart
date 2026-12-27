import 'dart:async';
import 'dart:convert';
import 'dart:io';
import 'dart:math' as math;
import 'dart:typed_data';

import 'package:fluent_ui/fluent_ui.dart' as fluent;
import 'package:flutter/foundation.dart' show TargetPlatform, defaultTargetPlatform;
import 'package:flutter/services.dart' show Clipboard, HardwareKeyboard, LogicalKeyboardKey;
import 'package:flutter/gestures.dart'
    show GestureBinding, PointerDeviceKind, PointerScrollEvent, kDoubleTapTimeout;
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/farlink_controller.dart';
import '../../core/farlink_ffi.dart';
import '../../core/farlink_models.dart';
import '../../theme/farlink_theme.dart';
import '../widgets/mobile_page_route.dart';
import 'macos_transfer_window.dart';
import 'windows_transfer_window.dart';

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
/// not create another core. The core verifies the active session and grant.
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
  final client = controller.fileTransferClient(session.remoteId);
  final String? unavailable;
  if (!session.isConnected) {
    unavailable = '请先连接设备，再打开文件传输。';
  } else if (session.watchOnly || session.viewOnlyLocked) {
    unavailable = '仅观看连接不能传输文件。请使用已授权的控制连接。';
  } else if (client == null) {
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
    final state = ProviderScope.containerOf(context, listen: false).read(farlinkControllerProvider);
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
        initialViewMode: state.fileTransferViewMode,
        initialLocalPath: state.fileTransferLastLocalPath,
        initialRemotePath: state.fileTransferLastRemotePathByDevice[session.remoteId] ?? '',
        defaultQuickDir: state.fileTransferDefaultDir,
        rememberPaths: state.rememberTransferPaths,
        onRememberPathsChanged: controller.setRememberTransferPaths,
        initialColumns: controller.transferWidths,
        onColumnsChanged: controller.setTransferWidths,
        onViewModeChanged: controller.setFileTransferViewMode,
        onDefaultQuickDirChanged: controller.setFileTransferDefaultDir,
        onPathsChanged: ({String? localPath, String? remotePath}) =>
            controller.rememberFileTransferPaths(
              localPath: localPath, remoteId: session.remoteId, remotePath: remotePath,
            ),
      ),
    );
  } finally {
    _visibleFileTransfers.remove(session.remoteId);
  }
}

enum _SortColumn { name, modified, type, size }

enum _TaskAction { pause, resume, cancel, delete }

enum _Selection { all, clear, invert }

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

Widget _transferFrame(String name, Widget body, {Widget? tools}) =>
    switch (defaultTargetPlatform) {
      TargetPlatform.windows => WindowsTransferWindow(peerName: name, tools: tools, child: body),
      TargetPlatform.macOS => MacTransferWindow(peerName: name, tools: tools, child: body),
      _ => body,
    };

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
      final empty = ColoredBox(
        color: tokens.workspaceBg,
        child: Center(
          child: Text(
            '未选择文件传输目标设备',
            style: TextStyle(fontSize: 13.5, color: tokens.textSecondary),
          ),
        ),
      );
      return _transferFrame('', empty);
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
    final client = ctrl.fileTransferClient(remoteId);
    if (client == null || session == null || !session.isConnected) {
      final failed = session?.isFailed == true;
      final status = ColoredBox(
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
                failed ? '文件传输连接失败或已断开' : '正在打开文件传输…',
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
      return _transferFrame(peerName, status);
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
      rememberPaths: state.rememberTransferPaths,
      onRememberPathsChanged: ctrl.setRememberTransferPaths,
      initialColumns: ctrl.transferWidths,
      onColumnsChanged: ctrl.setTransferWidths,
      onViewModeChanged: ctrl.setFileTransferViewMode,
      onDefaultQuickDirChanged: ctrl.setFileTransferDefaultDir,
      onPathsChanged: ({String? localPath, String? remotePath}) =>
          ctrl.rememberFileTransferPaths(
            localPath: localPath,
            remoteId: remoteId,
            remotePath: remotePath,
          ),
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
    this.rememberPaths = true,
    this.initialColumns = const {},
    this.onColumnsChanged,
    this.onRememberPathsChanged,
    this.onViewModeChanged,
    this.onDefaultQuickDirChanged,
    this.onPathsChanged,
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
  final bool rememberPaths;
  final Map<String, List<double>> initialColumns;
  final void Function(String, List<double>)? onColumnsChanged;
  final ValueChanged<bool>? onRememberPathsChanged;
  final ValueChanged<String>? onViewModeChanged;
  final ValueChanged<String>? onDefaultQuickDirChanged;
  final void Function({String? localPath, String? remotePath})? onPathsChanged;

  @override
  State<FileTransferDialog> createState() => _FileTransferDialogState();
}

class _FileTransferDialogState extends State<FileTransferDialog> {
  bool get _macWindow => widget.standaloneWindow && _finderStyle;
  bool get _windowsWindow => widget.standaloneWindow && defaultTargetPlatform == TargetPlatform.windows;
  bool get _desktopWindow => _macWindow || _windowsWindow;

  final _local = _DirectoryPane(isLocal: true);
  final _remote = _DirectoryPane(isLocal: false);
  Timer? _pollTimer;
  int _compactSection = 0;
  final _queueRevision = ValueNotifier<int>(0);
  final _cancelling = <int, Timer>{};
  final _confirmed = <int, int>{};
  FarlinkFileTransferSnapshot? _snapshot;
  bool _consented = false;
  int _openingRetries = 0;
  bool _grantInvalid = false;
  bool _operationPending = false;
  String? _error;
  String? _notice;

  late String _viewMode = widget.initialViewMode;
  late String _defaultQuickDir = widget.defaultQuickDir;
  late bool _rememberPaths = widget.rememberPaths;
  final _selectedTasks = <int>{};
  late final _columnWidths = {...widget.initialColumns};
  int? _taskAnchor;
  final _taskFocus = FocusNode();
  final _taskScroll = _WheelController();

  void _rememberTransfer({String? destination}) {
    if (_rememberPaths) {
      widget.onPathsChanged?.call(
        localPath: destination ?? _local.path,
        remotePath: _browserSupported ? _remote.path : null,
      );
    }
  }

  final List<_TransferPathRecord> _pendingPathRecords = [];
  final Map<int, _TransferPathRecord> _taskPathRecords = {};
  final Set<int> _mkdirRequestIds = {};
  final Map<int, bool> _thumbnailRequestLocal = {};
  final Map<String, Uint8List?> _thumbnailCache = {};
  Uint8List? _computerIcon;
  String? _lastTapKey;
  Timer? _lastTapTimer;

  bool get _ready =>
      _consented &&
      !_grantInvalid &&
      (_snapshot?.connected ?? false) &&
      (_snapshot?.authorized ?? false);
  bool get _browserSupported => _snapshot?.browserSupported ?? false;

  final _localDismissedIds = <int>{};
  Set<int> get _dismissedIds {
    if (widget.remoteId.isEmpty) return _localDismissedIds;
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
    _queueRevision.dispose();
    for (final timer in _cancelling.values) {
      timer.cancel();
    }
    _lastTapTimer?.cancel();
    _taskFocus.dispose();
    _taskScroll.dispose();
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
      pane.quickRevision.dispose();
      pane.quickJumpScrollCtrl.dispose();
      pane.listScroll.dispose();
      pane.menuScroll.dispose();
      pane.selectionFocus.dispose();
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
      final startLocal = _defaultQuickDir.trim().isNotEmpty
          ? _defaultQuickDir.trim()
          : _rememberPaths ? widget.initialLocalPath.trim() : '';
      _local.usedRememberedStartPath = startLocal.isNotEmpty;
      _load(_local, local: true, path: startLocal);
      // Let remote enumeration start before invoking Explorer Quick Access.
      if (_browserSupported) {
        final startRemote = _rememberPaths ? widget.initialRemotePath.trim() : '';
        _remote.usedRememberedStartPath = startRemote.isNotEmpty;
        _load(_remote, local: false, path: startRemote);
        _loadRoots(_remote, local: false);
        _loadQuickAccess(_remote, local: false);
      }
      _loadRoots(_local, local: true);
      _loadQuickAccess(_local, local: true);
      _schedulePoll();
    } catch (error) {
      if (error is FarlinkFileTransferException && error.code == 'session_pending' &&
          _openingRetries++ < 60) {
        _pollTimer = Timer(const Duration(milliseconds: 50), _open);
        return;
      }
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

  // Short parallel batches let the first visible rows paint independently.
  static const int _thumbnailBatch = 16;
  static const int _parallelBatches = 2;
  static const int _thumbnailCacheEntries = 2048;

  void _requestThumbnails(_DirectoryPane pane) {
    final Object client = widget.client;
    if (client is! FarlinkFileThumbnailClient || !_ready || pane.loading) return;
    while (pane.thumbRequests.length < _parallelBatches) {
      if (!_startThumbnailBatch(pane, client)) break;
    }
  }

  bool _startThumbnailBatch(_DirectoryPane pane, FarlinkFileThumbnailClient client) {
    // Only the viewport and shortcuts are queued. Walk the existing directory
    // list once in the background instead of copying all remaining paths for
    // each batch.
    final prefix = pane.isLocal ? 'L:' : 'R:';
    final pending = <String>[];
    void enqueue(String path) {
      if (!_thumbnailCache.containsKey('$prefix$path') && pane.thumbRequested.add(path)) {
        pending.add(path);
      }
    }

    final visible = pane.thumbWanted.toList();
    for (final path in visible.reversed) {
      if (pending.length == _thumbnailBatch) break;
      pane.thumbWanted.remove(path);
      enqueue(path);
    }
    while (pending.length < _thumbnailBatch &&
        pane.thumbIndex < pane.thumbEntries.length) {
      final entry = pane.thumbEntries[pane.thumbIndex++];
      if (entry.directory || !entry.link) enqueue(entry.path);
    }
    if (pending.isEmpty) return false;
    final reqId = client.thumbnails(pending, local: pane.isLocal, size: 96);
    if (reqId != null && reqId > 0) {
      _thumbnailRequestLocal[reqId] = pane.isLocal;
      pane.thumbRequests.add(reqId);
      _schedulePoll();
      return true;
    }
    return false;
  }

  void _preloadDirectoryThumbnails(_DirectoryPane pane) {
    pane.thumbIndex = 0;
    pane.thumbEntries = pane.path == '@roots' ? const [] : pane.entries;
    if (pane.path.isNotEmpty && !pane.path.startsWith('@')) pane.thumbWanted.add(pane.path);
    if ((pane.thumbEntries.isNotEmpty || pane.thumbWanted.isNotEmpty) && !pane.thumbRequestScheduled) {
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
    if (pane.loading || (!entry.directory && entry.link) ||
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
  Widget _selectionArea(FocusNode focus, ValueChanged<_Selection> select, Widget child) {
    return CallbackShortcuts(
      bindings: {
        for (final mac in [false, true]) ...{
          SingleActivator(LogicalKeyboardKey.keyA, meta: mac, control: !mac):
              () => select(_Selection.all),
          SingleActivator(LogicalKeyboardKey.keyI, meta: mac, control: !mac):
              () => select(_Selection.invert),
        },
      },
      child: Focus(focusNode: focus, child: child),
    );
  }

  void _selectFiles(_DirectoryPane pane, _Selection how) {
    if (!_ready || pane.loading || pane.selectableCount == 0) return;
    pane.selectionFocus.requestFocus();
    _clearFileTap();
    setState(() {
      pane.selectionAnchor = null;
      if (how != _Selection.invert) pane.selected.clear();
      if (how == _Selection.clear) return;
      for (final entry in pane.entries) {
        if (entry.link) continue;
        if (pane.selected.remove(entry.path) == null) pane.selected[entry.path] = entry;
      }
    });
  }

  void _tapEntry(_DirectoryPane pane, _FileEntry entry, {required bool local, bool check = false}) {
    if (!_ready) return;
    if (pane.path == '@roots') {
      if (entry.directory) _load(pane, local: local, path: entry.path);
      return;
    }
    final key = '${local ? 'L:' : 'R:'}${entry.path}';
    final keys = HardwareKeyboard.instance;
    final extend = keys.isShiftPressed;
    pane.selectionFocus.requestFocus();
    final toggle = keys.isControlPressed || keys.isMetaPressed || (check && !extend);
    final open = !extend && !toggle && entry.directory && _lastTapKey == key;
    _clearFileTap();
    if (open) {
      _load(pane, local: local, path: entry.path);
      return;
    }
    if (entry.directory && !extend && !toggle) {
      _lastTapKey = key;
      _lastTapTimer = Timer(kDoubleTapTimeout, _clearFileTap);
    }
    if (entry.link) return;
    setState(() {
      if (extend && pane.selectionAnchor != null) {
        final start = pane.entries.indexWhere((e) => e.path == pane.selectionAnchor);
        final end = pane.entries.indexOf(entry);
        if (start >= 0 && end >= 0) {
          if (!toggle) pane.selected.clear();
          for (var i = math.min(start, end); i <= math.max(start, end); i++) {
            final item = pane.entries[i];
            if (!item.link) pane.selected[item.path] = item;
          }
          return;
        }
      }
      if (!toggle && (_finderStyle || defaultTargetPlatform == TargetPlatform.windows)) {
        pane.selected.clear();
      }
      pane.toggleSelection(entry);
    });
  }

  void _clearFileTap() {
    _lastTapTimer?.cancel();
    _lastTapKey = null;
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
      pane.quickRevision.value++;
      _preloadQuickAccessThumbnails(pane);
    }
  }

  void _preloadQuickAccessThumbnails(_DirectoryPane pane) {
    final Object client = widget.client;
    if (client is! FarlinkFileThumbnailClient) return;
    final prefix = pane.isLocal ? 'L:' : 'R:';
    var added = false;
    for (final item in pane.buildQuickAccessItems()) {
      if (item.path.isEmpty || item.path.startsWith('@')) continue;
      if (_thumbnailCache.containsKey('$prefix${item.path}')) continue;
      if (pane.thumbRequested.contains(item.path)) continue;
      if (pane.thumbWanted.contains(item.path)) continue;
      pane.thumbWanted.add(item.path);
      added = true;
    }
    if (added && pane.thumbRequests.length < _parallelBatches && !pane.thumbRequestScheduled) {
      pane.thumbRequestScheduled = true;
      WidgetsBinding.instance.addPostFrameCallback((_) {
        pane.thumbRequestScheduled = false;
        if (mounted) _requestThumbnails(pane);
      });
    }
  }

  static Uint8List? _decodeThumbnail(Object? encoded) {
    if (encoded is! String || encoded.isEmpty) return null;
    try {
      return base64Decode(encoded.trim());
    } on FormatException {
      return null;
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
      final bytes = _decodeThumbnail(item['data_b64']);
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
    (isLocal ? _local : _remote).quickRevision.value++;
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
      _clearFileTap();
      if (pane.requestId != 0) widget.client.cancelList(pane.requestId);
      for (final id in pane.thumbRequests) {
        _thumbnailRequestLocal.remove(id);
      }
      pane.thumbRequests.clear();
      pane.thumbWanted.clear();
      pane.thumbRequested.clear();
      pane.thumbEntries = const [];
      final requestId = widget.client.list(path, local: local);
      setState(() {
        pane.requestId = requestId;
        pane.pendingRecordHistory = recordHistory;
        pane.loading = true;
        pane.pathInput.text = path == '@roots' ? _computerLabel : path;
        pane.submittedPath = pane.pathInput.text;
        pane.clearListing();
        // Paint the last visit immediately. Enable operations only after
        // this generation's live listing has passed validation.
        final cached = pane.recent[path];
        if (cached != null) {
          pane.rawEntries = cached;
          pane.sortEntries();
        }
        pane.error = null;
        _error = null;
      });
      _schedulePoll();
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
    // The root shortcut is client chrome, including in the remote pane.
    if (pane.isLocal) {
      _computerIcon = _decodeThumbnail(result['computer_icon_b64']);
      _remote.quickRevision.value++;
    }
    pane.rootEntries = raw
        .whereType<Map<String, dynamic>>()
        .map((e) => _FileEntry.fromJson('@roots', e))
        .toList();
    pane.quickRevision.value++;
  }

  void _applyListing(_DirectoryPane pane, Map<String, dynamic> result) {
    if (result['loading'] == true) {
      final first = result['entries'];
      if (first is List && pane.entries.isEmpty && result['path'] is String) {
        pane.rawEntries = first.whereType<Map<String, dynamic>>()
            .map((row) => _FileEntry.fromJson(result['path'] as String, row)).toList();
        pane.sortEntries();
      }
      return;
    }
    pane.loading = false;
    pane.requestId = 0;
    if (result['ok'] != true) {
      pane.clearListing();
      pane.recent.remove(pane.submittedPath);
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
    if (!pane.pathFocusNode.hasFocus || pane.pathInput.text == pane.submittedPath) {
      pane.pathInput.text = resolvedPath == '@roots' ? _computerLabel : resolvedPath;
    }
    final entries = (result['entries'] as List<dynamic>)
        .map(
          (entry) =>
              _FileEntry.fromJson(pane.path, entry as Map<String, dynamic>),
        )
        .toList();
    final old = pane.recent[resolvedPath];
    if (old != null) {
      final byPath = {for (final item in old) item.path: item};
      final prefix = pane.isLocal ? 'L:' : 'R:';
      for (final item in entries) {
        final previous = byPath[item.path];
        if (previous == null || previous.modifiedMs != item.modifiedMs ||
            previous.size != item.size || previous.directory != item.directory) {
          _thumbnailCache.remove(prefix + item.path);
        }
      }
    }
    pane.rememberDirectory(resolvedPath, entries);
    pane.rawEntries = entries;
    pane.selectableCount = pane.path == '@roots' ? 0 : entries.where((e) => !e.link).length;
    pane.sortEntries();
    pane.error = null;

    if (pane.homePath.isEmpty && resolvedPath != '@roots') {
      pane.homePath = resolvedPath;
      pane.detectQuickFolders(entries);
    }
    pane.thumbRequested.clear();
    pane.thumbWanted.clear();
    _preloadDirectoryThumbnails(pane);
    if (pane.nativeQuickAccess.isNotEmpty || pane.quickAccessCtrl.isOpen) {
      _preloadQuickAccessThumbnails(pane);
    }
    pane.quickRevision.value++;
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
    _thumbnailCache.clear();
    _thumbnailRequestLocal.clear();
    for (final timer in _cancelling.values) {
      timer.cancel();
    }
    _cancelling.clear();
    _confirmed.clear();
    _operationPending = false;
    _error = error;
    _notice = null;
    _pollTimer?.cancel();
    for (final pane in [_local, _remote]) {
      pane.recent.clear();
      pane.requestId = 0;
      pane.loading = false;
      pane.path = pane.parent = '';
      pane.pathInput.clear();
      pane.thumbEntries = const [];
      pane.thumbWanted.clear();
      pane.clearListing();
      pane.error = null;
    }
  }

  void _schedulePoll() {
    _pollTimer?.cancel();
    if (!_ready) return;
    // Directory actions should not wait behind the idle progress refresh.
    final busy = _local.loading || _remote.loading || _mkdirRequestIds.isNotEmpty || _operationPending;
    final moving = _snapshot?.tasks.any((t) => t.canCancel && !t.paused) ?? false;
    final delay = busy ? 16 : _thumbnailRequestLocal.isNotEmpty ? 24 : moving ? 100 : 250;
    _pollTimer = Timer(Duration(milliseconds: delay), _poll);
  }

  bool _sameTasks(List<FarlinkFileTransferTask> a, List<FarlinkFileTransferTask> b) {
    if (a.length != b.length) return false;
    for (var i = 0; i < a.length; i++) {
      final x = a[i], y = b[i];
      if (x.id != y.id || x.status != y.status || x.paused != y.paused ||
          x.transferred != y.transferred || x.rateBps != y.rateBps ||
          x.size != y.size || x.name != y.name || x.localPath != y.localPath ||
          x.receiving != y.receiving) {
        return false;
      }
    }
    return true;
  }

  void _poll() {
    if (!mounted) return;
    try {
      final previous = _snapshot;
      final snapshot = widget.client.poll();
      // Keep checking the grant, without rebuilding two idle panes every tick.
      final tasksOnly = previous != null && snapshot.connected && snapshot.authorized &&
          snapshot.generation == previous.generation &&
          snapshot.browserSupported == previous.browserSupported &&
          snapshot.pauseSupported == previous.pauseSupported &&
          snapshot.events.isEmpty;
      if (tasksOnly && _sameTasks(snapshot.tasks, previous.tasks)) return;
      void applySnapshot() {
        _snapshot = snapshot;
        final active = <int>{};
        for (final task in snapshot.tasks) {
          if (!task.canCancel) continue;
          active.add(task.id);
          _confirmed[task.id] = math.max(_confirmed[task.id] ?? 0, task.transferred);
        }
        _confirmed.removeWhere((id, _) => !active.contains(id));
        for (final id in _cancelling.keys.toList()) {
          if (!active.contains(id)) _cancelling.remove(id)?.cancel();
        }
        if (_selectedTasks.isNotEmpty) {
          _selectedTasks.retainAll(snapshot.tasks.map((t) => t.id));
        }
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
            if (thumbPane.thumbRequests.remove(event.id) &&
                _applyThumbnails(isLocalThumb, event.result)) {
              _requestThumbnails(thumbPane);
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
              _cancelling.remove(event.result['cancel_id'])?.cancel();
              _error = _transferError(
                FarlinkFileTransferException(event.result['error'] as String),
              );
            } else if (event.result['message'] == 'directory_changed') {
              // Only refresh a directory that is still visible. A late event
              // must never navigate to a path supplied by the peer.
              final pane = event.result['local'] == true ? _local : _remote;
              if (pane.path == event.result['path'] && !pane.loading &&
                  pane.selected.isEmpty && !pane.pathFocusNode.hasFocus &&
                  _validDestination(pane)) {
                _load(pane, local: pane.isLocal, path: pane.path, recordHistory: false);
              }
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
      }
      if (tasksOnly) {
        applySnapshot();
        _queueRevision.value++;
      } else {
        setState(applySnapshot);
      }
      if (_ready &&
          snapshot.browserSupported &&
          !(previous?.browserSupported ?? false)) {
        widget.client.open();
        final startRemote = _rememberPaths ? widget.initialRemotePath.trim() : '';
        _remote.usedRememberedStartPath = startRemote.isNotEmpty;
        _load(_remote, local: false, path: startRemote);
        _loadRoots(_remote, local: false);
        _loadQuickAccess(_remote, local: false);
      }
    } catch (error) {
      setState(() => _invalidateGrant(_transferError(error)));
    } finally {
      if (mounted) _schedulePoll();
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
          _fileAction(
            FarlinkTokens.of(ctx),
            onPressed: () => Navigator.of(ctx).pop(),
            child: const Text('取消'),
          ),
          ValueListenableBuilder<TextEditingValue>(
            valueListenable: nameCtrl,
            builder: (_, value, _) => _fileAction(
              FarlinkTokens.of(ctx),
              onPressed: value.text.trim().isEmpty
                  ? null
                  : () => Navigator.of(ctx).pop(value.text.trim()),
              child: const Text('创建'),
            ),
          ),
        ],
        child: ShadInput(
          controller: nameCtrl,
          autofocus: true,
          placeholder: const Text('请输入文件夹名称'),
          onSubmitted: (v) {
            if (v.trim().isNotEmpty) Navigator.of(ctx).pop(v.trim());
          },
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
      _schedulePoll();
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
        _rememberTransfer();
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
          _rememberTransfer();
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

  bool _canManage(FarlinkFileTransferTask task, _TaskAction action) {
    if (action == _TaskAction.delete) {
      return const {'completed', 'failed', 'cancelled'}.contains(task.status);
    }
    if (!_ready || _cancelling.containsKey(task.id) || !task.canCancel || (task.receiving && !_browserSupported)) return false;
    if (action == _TaskAction.cancel) return true;
    return _snapshot?.pauseSupported == true && task.paused == (action == _TaskAction.resume);
  }

  void _manageTasks(List<FarlinkFileTransferTask> tasks, _TaskAction action) {
    String? failure;
    for (final task in tasks) {
      if (!_canManage(task, action)) continue;
      try {
        switch (action) {
          case _TaskAction.delete:
            _dismissedIds.add(task.id);
            _selectedTasks.remove(task.id);
            if (_taskAnchor == task.id) _taskAnchor = null;
          case _TaskAction.cancel:
            widget.client.cancel(task.id);
            _cancelling[task.id] = Timer(const Duration(seconds: 15), () {
              if (!mounted) return;
              setState(() {
                _cancelling.remove(task.id);
                _error = '未收到取消「${task.name}」的确认，请重试。';
              });
            });
          case _TaskAction.pause:
          case _TaskAction.resume:
            widget.client.setPaused(task.id, action == _TaskAction.pause);
        }
      } catch (error) {
        failure ??= _transferError(error);
      }
    }
    setState(() {
      _notice = null;
      _error = failure;
    });
    if (action != _TaskAction.delete) _poll();
  }

  void _selectTasks(List<FarlinkFileTransferTask> tasks, _Selection how) {
    _taskFocus.requestFocus();
    setState(() {
      _taskAnchor = null;
      if (how != _Selection.invert) _selectedTasks.clear();
      if (how == _Selection.clear) return;
      for (final task in tasks) {
        if (!_selectedTasks.remove(task.id)) _selectedTasks.add(task.id);
      }
    });
  }

  void _tapTask(List<FarlinkFileTransferTask> tasks, int index, {bool check = false}) {
    _taskFocus.requestFocus();
    final keys = HardwareKeyboard.instance;
    final toggle = keys.isMetaPressed || keys.isControlPressed;
    final id = tasks[index].id;
    setState(() {
      if (keys.isShiftPressed && _taskAnchor != null) {
        final anchor = tasks.indexWhere((t) => t.id == _taskAnchor);
        if (anchor >= 0) {
          if (!toggle) _selectedTasks.clear();
          for (var i = math.min(anchor, index); i <= math.max(anchor, index); i++) {
            _selectedTasks.add(tasks[i].id);
          }
          return;
        }
      }
      if (!toggle && !check) _selectedTasks.clear();
      _taskAnchor = id;
      if (!_selectedTasks.remove(id)) _selectedTasks.add(id);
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
      // Opening was already requested by the user. An admission failure is
      // not a consent prompt, and local consent cannot grant remote access.
      final message = _error;
      final status = Center(
        child: Column(
          mainAxisSize: MainAxisSize.min,
          children: [
            Icon(message == null ? LucideIcons.folderSync : LucideIcons.circleAlert,
                color: message == null ? tokens.brandBlue : tokens.danger),
            const SizedBox(height: 12),
            Text(message ?? '正在打开文件传输…'),
            if (message != null) ...[
              const SizedBox(height: 12),
              ShadButton.outline(
                onPressed: () {
                  setState(() {
                    _openingRetries = 0;
                    _error = null;
                  });
                  _open();
                },
                child: const Text('重试'),
              ),
            ],
            if (!widget.standaloneWindow)
              ShadButton.ghost(
                onPressed: () => Navigator.of(context).pop(),
                child: const Text('关闭'),
              ),
          ],
        ),
      );
      return _desktopWindow ? _transferFrame(widget.peerName, status) : status;
    }

    final size = MediaQuery.sizeOf(context);
    final compact = size.width < 780;
    final textScale = MediaQuery.textScalerOf(context).scale(14) / 14;
    // Windows reserves the rightmost 138 logical pixels for the caption.
    // A custom quick directory adds a second action and a longer label.
    final inlineTools = _macWindow && size.width >= MacTransferWindow.inlineWidth ||
        _windowsWindow && textScale <= 1.1 &&
            size.width >= (_defaultQuickDir.isEmpty ? 850 : 1040);
    final contentHeight = compact || textScale > 1.3
        ? math.max(compact ? 820.0 : 620.0, 660.0 * textScale)
        : math.max(420.0, math.min(680.0, size.height - 140.0));
    final localTitle =
        widget.localName.isNotEmpty ? widget.localName : _defaultLocalHostName();

    final feedback = _error == null && _notice == null ? null : Padding(
      padding: const EdgeInsets.only(top: 6),
      child: Semantics(liveRegion: true, child: Text(
        _error ?? _notice!, maxLines: 2, overflow: TextOverflow.ellipsis,
        style: TextStyle(fontSize: 12, color: _error != null ? tokens.danger : tokens.textSecondary),
      )),
    );
    Widget queue({bool threeRows = false}) => ValueListenableBuilder<int>(
      valueListenable: _queueRevision,
      builder: (_, _, _) => _buildTransferList(tokens, threeRows: threeRows),
    );
    final workspace = Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: [
        if (!inlineTools) ...[
          _buildToolbarStrip(tokens),
          const SizedBox(height: 8),
        ],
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
        if (feedback != null) feedback,
        const SizedBox(height: 10),
        if (_desktopWindow) queue(threeRows: true) else Expanded(flex: 2, child: queue()),
      ],
    );

    if (widget.standaloneWindow) {
      final body = LayoutBuilder(
        builder: (context, bounds) {
          final narrow = bounds.maxWidth < MacTransferWindow.inlineWidth;
          // With the tools in the window header, this height is measured
          // below them. The other layouts still need 48 pt for their strip.
          final minWorkspaceHeight = narrow ? 784 : inlineTools ? 414 : 462;
          final short = bounds.maxHeight < minWorkspaceHeight;
          if (!short) {
            return Padding(
              padding: EdgeInsets.fromLTRB(16, inlineTools ? 0 : 12, 16, 14),
              child: workspace,
            );
          }
          // The native file window can shrink to 480 × 320, including chrome.
          // Keep the three panes accessible without compressing their headers.
          final isLocal = _compactSection == 0;
          final files = _compactSection != 2;
          final content = Column(crossAxisAlignment: CrossAxisAlignment.stretch, children: [
            _buildTopHeaderRow(tokens, localTitle, tabbed: true),
            if (files && !inlineTools) ...[
              const SizedBox(height: 6),
              SingleChildScrollView(scrollDirection: Axis.horizontal, child: _buildToolbarStrip(tokens)),
            ],
            if (feedback != null) feedback,
            const SizedBox(height: 6),
            Expanded(child: files
                ? _pane(isLocal ? _local : _remote, local: isLocal, tokens: tokens)
                : queue()),
          ]);
          final minHeight = (files ? 246.0 : 202.0) * math.max(1.0, textScale);
          const inset = EdgeInsets.all(8);
          return Padding(
            padding: inset,
            child: bounds.maxHeight >= minHeight + inset.vertical ? content :
                SingleChildScrollView(child: SizedBox(height: minHeight, child: content)),
          );
        },
      );
      return _desktopWindow
          ? _transferFrame(widget.peerName, body,
              tools: inlineTools ? _buildToolbarStrip(tokens) : null)
          : ColoredBox(color: tokens.workspaceBg, child: body);
    }

    return ShadDialog(
      title: const Text('文件传输'),
      constraints: BoxConstraints(
        maxWidth: math.min(1080.0, size.width - 28.0),
      ),
      scrollable: true,
      titlePinned: true,
      actions: [
        _fileAction(
          tokens,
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
      void select() {
        if (_viewMode == mode) return;
        setState(() => _viewMode = mode);
        widget.onViewModeChanged?.call(mode);
      }
      if (_windowsWindow) {
        return WindowsViewButton(
          selected: active, label: label, icon: icon, onPressed: select,
        );
      }
      return GestureDetector(
        onTap: select,
        child: MouseRegion(
          cursor: SystemMouseCursors.click,
          child: Container(
            padding: const EdgeInsets.symmetric(horizontal: 8, vertical: 4),
            decoration: BoxDecoration(
              color: active ? tokens.brandBlue.withValues(alpha: 0.14) : null,
              borderRadius: farlinkCompactButtonRadius,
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

    return Wrap(
      alignment: _desktopWindow ? WrapAlignment.end : WrapAlignment.start,
      runSpacing: 6,
      crossAxisAlignment: WrapCrossAlignment.center,
      children: [
        Container(
          padding: const EdgeInsets.all(2),
          decoration: BoxDecoration(
            color: _windowsWindow ? tokens.softButtonBg : tokens.cardBg,
            borderRadius: farlinkButtonRadius,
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
        if (_windowsWindow)
          fluent.Checkbox(
            key: const ValueKey('ft-remember'),
            checked: _rememberPaths,
            content: const Text('记住传输路径', style: TextStyle(fontSize: 12)),
            onChanged: (_) => _toggleMemory(),
          )
        else Row(mainAxisSize: MainAxisSize.min, children: [
          _FileCheck(
            key: const ValueKey('ft-remember'),
            label: '记住传输路径',
            value: _rememberPaths,
            onTap: _toggleMemory,
          ),
          GestureDetector(
            onTap: _toggleMemory,
            child: MouseRegion(
              cursor: SystemMouseCursors.click,
              child: Text('记住传输路径', style: TextStyle(fontSize: 12, color: tokens.textPrimary)),
            ),
          ),
        ]),
        const SizedBox(width: 12),
        _fileAction(tokens,
          outlined: _desktopWindow, windows: _windowsWindow,
          height: 28,
          padding: const EdgeInsets.symmetric(horizontal: 10),
          onPressed: _promptDefaultQuickDir,
          child: Row(
            mainAxisSize: MainAxisSize.min,
            children: [
              _folderImage(_defaultQuickDir, size: 16),
              const SizedBox(width: 5),
              ConstrainedBox(
                constraints: const BoxConstraints(maxWidth: 160),
                child: Text(
                  _defaultQuickDir.isNotEmpty
                      ? '默认快捷目录：${_shortDirName(_defaultQuickDir)}'
                      : '设置默认快捷目录',
                  overflow: TextOverflow.ellipsis,
                  style: const TextStyle(fontSize: 11.5),
                ),
              ),
            ],
          ),
        ),
        if (_defaultQuickDir.isNotEmpty) ...[
          const SizedBox(width: 6),
          _fileAction(tokens,
            outlined: _desktopWindow, windows: _windowsWindow,
            height: 28,
            padding: const EdgeInsets.symmetric(horizontal: 8),
            onPressed: _ready && !_local.loading && _local.path != _defaultQuickDir
                ? () => _load(_local, local: true, path: _defaultQuickDir)
                : null,
            child: const Text('定位到默认目录', style: TextStyle(fontSize: 11.5)),
          ),
        ],
      ],
    );
  }

  void _toggleMemory() {
    setState(() => _rememberPaths = !_rememberPaths);
    widget.onRememberPathsChanged?.call(_rememberPaths);
  }

  String _shortDirName(String path) {
    final clean = path.replaceAll(RegExp(r'[\\/]+$'), '');
    final idx = math.max(clean.lastIndexOf('/'), clean.lastIndexOf(r'\'));
    if (idx >= 0 && idx + 1 < clean.length) return clean.substring(idx + 1);
    return clean;
  }

  Future<void> _promptDefaultQuickDir() async {
    final tokens = FarlinkTokens.of(context);
    final ctrl = TextEditingController(text: _defaultQuickDir);
    final res = await showShadDialog<String>(
      context: context,
      builder: (ctx) => ShadDialog(
        title: const Text('默认本机目录'),
        actions: [
          if (_local.path.isNotEmpty && _local.path != '@roots')
            _fileAction(tokens,
              onPressed: () {
                ctrl.text = _local.path;
              },
              child: const Text('使用当前本机目录'),
            ),
          _fileAction(tokens,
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
    if (!_ready || _remote.loading || _operationPending || _defaultQuickDir.isEmpty) return;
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
      _rememberTransfer(destination: _defaultQuickDir);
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
    if (entry.directory && !isRoot) {
      return _folderImage(entry.path, size: size, thumbnail: thumb);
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
      controller: pane.listScroll,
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
        final tile = GestureDetector(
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
              borderRadius: farlinkFieldRadius,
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
        if (!canSelect) return tile;
        return Stack(fit: StackFit.expand, children: [
          tile,
          Positioned(
            top: 0, left: 0,
            child: _FileCheck(
              key: ValueKey('tile-check-${entry.path}'),
              label: entry.name, value: selected,
              onTap: () => _tapEntry(pane, entry, local: local, check: true),
            ),
          ),
        ]);
      },
    );
  }

  Widget _buildTopHeaderRow(FarlinkTokens tokens, String localTitle, {bool tabbed = false}) {
    final localSelected = _local.selected.length;
    final remoteSelected = _remote.selected.length;
    final isDark = ShadTheme.of(context).brightness == Brightness.dark;
    final desktopHeader = _desktopWindow && !tabbed;

    Widget pillBadge(String text, {bool green = false}) {
      final lightHeader = desktopHeader && !isDark;
      return Container(
        padding: const EdgeInsets.symmetric(horizontal: 7, vertical: 2),
        decoration: BoxDecoration(
          color: lightHeader
              ? (green ? const Color(0xFFBDE8D1) : const Color(0xFFD6D6D6))
              : green
                  ? (isDark ? const Color(0xFF174D2E) : const Color(0xFF22A06B))
                  : tokens.softButtonBg,
          borderRadius: BorderRadius.circular(desktopHeader ? 4 : 5),
        ),
        child: Text(
          text,
          style: TextStyle(
            fontSize: desktopHeader ? 11.5 : 11,
            fontWeight: FontWeight.w500,
            color: green
                ? (lightHeader ? const Color(0xFF34594A) : const Color(0xFFFFFFFF))
                : tokens.textSecondary,
          ),
        ),
      );
    }

    Widget hostLabel(String name, {required bool remote}) {
      final label = Flexible(
        child: Text(
          name,
          maxLines: 1,
          overflow: TextOverflow.ellipsis,
          style: TextStyle(
            fontSize: desktopHeader ? 20 : 14,
            fontWeight: FontWeight.w600,
            color: tokens.textPrimary,
          ),
        ),
      );
      const gap = SizedBox(width: 8);
      return Expanded(
        child: Row(
          mainAxisAlignment: remote ? MainAxisAlignment.end : MainAxisAlignment.start,
          children: remote
              ? [if (!tabbed) ...[pillBadge('远端', green: true), gap], label]
              : [label, if (!tabbed) ...[gap, pillBadge('本机')]],
        ),
      );
    }

    return LayoutBuilder(
      builder: (context, constraints) {
        final leftBar = Row(
          children: [
            hostLabel(localTitle, remote: false),
            const SizedBox(width: 8),
            _fileAction(tokens,
              key: const ValueKey('ft-send-local'),
              outlined: desktopHeader, windows: _windowsWindow,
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
            _fileAction(tokens,
              key: const ValueKey('ft-send-remote'),
              outlined: desktopHeader, windows: _windowsWindow,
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
              _fileAction(tokens,
                height: 28,
                padding: const EdgeInsets.symmetric(horizontal: 8),
                onPressed: _ready && !_operationPending && !_remote.loading && _browserSupported
                    ? _quickDownloadToDefaultDir
                    : null,
                child: const Text('快捷下载', style: TextStyle(fontSize: 11.5)),
              ),
            ],
            const SizedBox(width: 8),
            hostLabel(widget.peerName, remote: true),
          ],
        );

        if (tabbed) {
          Widget tab(int index, String label) {
            final selected = _compactSection == index;
            return Semantics(selected: selected, child: ShadButton.ghost(
              key: ValueKey('transfer-pane-$index'),
              size: ShadButtonSize.sm, height: 30,
              padding: const EdgeInsets.symmetric(horizontal: 9),
              backgroundColor: selected ? tokens.keycapBg : null,
              foregroundColor: selected ? tokens.keycapText : tokens.textSecondary,
              onPressed: () {
                if (!selected) setState(() => _compactSection = index);
              },
              child: Text(label, style: const TextStyle(fontSize: 12, fontWeight: FontWeight.w600)),
            ));
          }
          return Row(children: [
            tab(0, '本机'), tab(1, '远端'),
            ValueListenableBuilder<int>(
              valueListenable: _queueRevision,
              builder: (_, _, _) {
                final count = _snapshot?.tasks.where((t) => t.canCancel).length ?? 0;
                return tab(2, count > 0 ? '传输 ($count)' : '传输列表');
              },
            ),
            const SizedBox(width: 8),
            if (_compactSection != 2)
              Expanded(child: _compactSection == 0 ? leftBar : rightBar),
          ]);
        }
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
          borderRadius: farlinkPanelRadius,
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
    final canMkdir = _ready && _validDestination(pane) && _mkdirRequestIds.isEmpty;

    // Visible drag sources share a single selection snapshot for this build.
    late final selectedDrag = _FileDrag(local, pane.path, pane.selected.values.toList(growable: false));

    final panel = Container(
      key: ValueKey(local ? 'file-drop-local' : 'file-drop-remote'),
      decoration: BoxDecoration(
        color: tokens.workspaceBg,
        border: Border.all(color: tokens.border),
        borderRadius: _desktopWindow ? farlinkFieldRadius : farlinkPanelRadius,
        boxShadow: _desktopWindow ? null : const [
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
            padding: _desktopWindow ? const EdgeInsets.symmetric(horizontal: 8, vertical: 5)
                : const EdgeInsets.fromLTRB(8, 8, 8, 6),
            child: Row(
              children: [
                _NavIconGroup(
                  macWindow: _macWindow,
                  path: pane.path,
                  canBack: canGoBack,
                  canUp: canGoUp,
                  canRefresh: _ready && !pane.loading,
                  canMkdir: canMkdir,
                  onBack: () => _goBack(pane),
                  onUp: () => _goUp(pane),
                  onRefresh: () => _load(
                    pane,
                    local: local,
                    path: pane.inputPath,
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
                    // Scrollable handles horizontal wheels and Shift+wheel itself.
                    if (event.scrollDelta.dx == 0 && event.scrollDelta.dy != 0) {
                      GestureBinding.instance.pointerSignalResolver.register(event, (_) {
                        if (pane.quickJumpScrollCtrl.hasClients) {
                          pane.quickJumpScrollCtrl.position.pointerScroll(event.scrollDelta.dy);
                        }
                      });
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
                              borderRadius: farlinkCompactButtonRadius,
                              border: Border.all(
                                color: active
                                    ? tokens.brandBlue.withValues(alpha: 0.45)
                                    : tokens.border,
                              ),
                            ),
                            child: Row(
                              mainAxisSize: MainAxisSize.min,
                              children: [
                                _quickIcon(
                                  qa, _thumbnailCache['${local ? 'L:' : 'R:'}${qa.path}'],
                                  active ? tokens.brandBlue : tokens.textSecondary,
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
          Container(height: 1, color: _desktopWindow ? tokens.border : tokens.separator),
          _buildPaneTableHeader(pane, tokens),
          Container(height: 1, color: _desktopWindow ? tokens.border : tokens.separator),
          Expanded(
            child: _selectionArea(
              pane.selectionFocus,
              (how) => _selectFiles(pane, how),
              IgnorePointer(
                ignoring: pane.loading,
                child: pane.loading && pane.entries.isEmpty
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
                    controller: pane.listScroll,
                    itemCount: pane.entries.length,
                    itemExtent: 34,
                    itemBuilder: (context, index) => _buildEntryRow(
                      pane,
                      pane.entries[index],
                      selection: pane.selected.containsKey(pane.entries[index].path) ? selectedDrag : null,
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
            : farlinkButtonFeedback,
        foregroundDecoration: candidates.isEmpty
            ? null
            : BoxDecoration(
                border: Border.all(color: tokens.textPrimary, width: 2),
                borderRadius: _desktopWindow ? farlinkFieldRadius : farlinkPanelRadius,
              ),
        child: panel,
      ),
    );
  }

  Future<void> _pastePath(_DirectoryPane pane) async {
    if (!_ready || !pane.pathFocusNode.hasFocus) return;
    final old = pane.pathInput.value;
    try {
      final text = (await Clipboard.getData(Clipboard.kTextPlain))?.text;
      if (!mounted || !_ready || !pane.pathFocusNode.hasFocus ||
          old != pane.pathInput.value || text == null || text.isEmpty) {
        return;
      }
      final range = old.selection.isValid ? old.selection : TextRange.collapsed(old.text.length);
      final path = text.split(RegExp(r'[\r\n]')).first;
      pane.pathInput.value = old.replaced(range, path).copyWith(
        selection: TextSelection.collapsed(offset: range.start + path.length),
        composing: TextRange.empty,
      );
    } catch (_) {
      if (mounted) setState(() => _error = '无法读取剪贴板');
    }
  }

  Widget _buildPathCombo(
    _DirectoryPane pane, {
    required bool local,
    required FarlinkTokens tokens,
  }) {
    final prefix = local ? 'L:' : 'R:';
    return LayoutBuilder(
      builder: (_, box) {
        final popoverWidth = box.maxWidth;
        return ShadPopover(
          controller: pane.quickAccessCtrl,
          anchor: const ShadAnchorAuto(offset: Offset(0, 4)),
          popover: (_) => Container(
            width: popoverWidth,
            constraints: const BoxConstraints(maxHeight: 340),
            padding: const EdgeInsets.symmetric(vertical: 6),
            decoration: BoxDecoration(
              color: tokens.workspaceBg,
              borderRadius: farlinkPanelRadius,
              border: Border.all(color: tokens.border),
              boxShadow: const [
                BoxShadow(
                  color: Color(0x22000000),
                  blurRadius: 18,
                  offset: Offset(0, 8),
                ),
              ],
            ),
            child: ValueListenableBuilder<int>(
              valueListenable: pane.quickRevision,
              builder: (context, _, _) => SingleChildScrollView(
                controller: pane.menuScroll,
                child: Column(
                  mainAxisSize: MainAxisSize.min,
                  children: [
                    for (final item in pane.buildQuickAccessItems())
                      _QuickAccessRow(
                        item: item,
                        thumbnail: item.path == '@roots'
                            ? _computerIcon
                            : _thumbnailCache['$prefix${item.path}'],
                        active: pane.path == item.path,
                        onTap: () {
                          pane.quickAccessCtrl.hide();
                          if (pane.path != item.path) _load(pane, local: local, path: item.path);
                        },
                      ),
                  ],
                ),
              ),
            ),
          ),
          child: Container(
            height: 30,
            decoration: _macWindow ? _macControlDecoration(tokens) : BoxDecoration(
              color: tokens.cardBg,
              borderRadius: farlinkFieldRadius,
              border: Border.all(color: tokens.border),
            ),
            child: Row(
              children: [
                const SizedBox(width: 8),
                if (pane.path == '@roots')
                  _quickIcon(_computerItem, _computerIcon, tokens.brandBlue)
                else
                  _folderImage(pane.path, size: 18, thumbnail: _thumbnailCache['$prefix${pane.path}']),
                const SizedBox(width: 4),
                Expanded(
                  child: Semantics(
                    label: '${local ? '本机' : '远端'}目录路径',
                    child: CallbackShortcuts(
                      bindings: {
                        for (final mac in [false, true]) ...{
                          SingleActivator(LogicalKeyboardKey.keyV, control: !mac, meta: mac):
                              () => _pastePath(pane),
                          SingleActivator(LogicalKeyboardKey.keyA, control: !mac, meta: mac):
                              () => pane.pathInput.selection = TextSelection(
                                baseOffset: 0, extentOffset: pane.pathInput.text.length,
                              ),
                        },
                        const SingleActivator(LogicalKeyboardKey.insert, shift: true): () => _pastePath(pane),
                      },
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
                      onSubmitted: (_) =>
                          _load(pane, local: local, path: pane.inputPath),
                      ),
                    ),
                  ),
                ),
                GestureDetector(
                  onTap: _ready ? () {
                    _preloadQuickAccessThumbnails(pane);
                    pane.quickAccessCtrl.toggle();
                  } : null,
                  child: MouseRegion(
                    cursor: SystemMouseCursors.click,
                    child: Container(
                      width: 26,
                      height: 28,
                      alignment: Alignment.center,
                      child: Icon(
                        LucideIcons.chevronsUpDown,
                        size: 13,
                        color: _desktopWindow && _ready ? tokens.brandBlue : tokens.textMuted,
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

  Widget _invertButton(FarlinkTokens tokens, String scope, VoidCallback? onTap) =>
      ShadButton.ghost(
        key: ValueKey('invert-$scope'),
        height: 24, width: 34, padding: EdgeInsets.zero,
        enabled: onTap != null, onPressed: onTap,
        child: Text('反选', style: TextStyle(
          fontSize: 11.5, color: onTap != null ? tokens.brandBlue : tokens.textMuted,
        )),
      );

  // Both headings and rows get the same space after their fixed controls.
  // Redistribute only columns above their minimum when shrinking the window.
  Widget _columns(String scope, List<Widget> cells, {
    Iterable<String> Function(int)? samples,
  }) {
    final queue = scope == 'queue';
    // Leave room for the unit in a three-digit size (e.g. 512.00 MB)
    // with Windows UI fonts. A user's saved column split takes precedence.
    final defaults = queue
        ? const <double>[205, 170, 90, 168, 168]
        : _windowsWindow
        ? const <double>[160, 115, 72, 97]
        : const <double>[185, 115, 72, 72];
    final minima = queue ? <double>[96, 132, 60, 78, 78] : <double>[90, 64, 45, 46];
    final n = cells.length;
    return Expanded(child: LayoutBuilder(builder: (context, box) {
      final total = box.maxWidth;
      final saved = _columnWidths[scope] ?? defaults;
      final minTotal = minima.take(n).reduce((a, b) => a + b);
      final minScale = math.min(1.0, total / minTotal);
      final limits = [for (final m in minima.take(n)) m * minScale];
      final free = [for (var i = 0; i < n; i++) math.max(0.0, saved[i] - minima[i])];
      final sum = free.reduce((a, b) => a + b);
      final widths = [for (var i = 0; i < n; i++)
        limits[i] + math.max(0.0, total - minTotal) * (sum == 0 ? 1 / n : free[i] / sum)];
      void persist() => widget.onColumnsChanged?.call(scope, _columnWidths[scope]!);
      void resize(int i, double delta) {
        final amount = delta.clamp(limits[i] - widths[i], widths[i + 1] - limits[i + 1]);
        if (amount == 0) return;
        widths[i] += amount;
        widths[i + 1] -= amount;
        final updated = <double>[...widths, ...saved.skip(n)];
        if (n < saved.length) {
          // A compact queue changes only the split between name and status.
          final spare = saved[0] + saved[1] - minTotal;
          for (var j = 0; j < n; j++) {
            updated[j] = minima[j] + (widths[j] - limits[j]) * spare / (total - minTotal);
          }
        }
        setState(() => _columnWidths[scope] = updated);
      }
      void fit(int i) {
        final painter = TextPainter(textDirection: Directionality.of(context), maxLines: 1,
            textScaler: MediaQuery.textScalerOf(context));
        var desired = limits[i];
        for (final value in samples!(i).take(500)) {
          painter.text = TextSpan(text: value, style: DefaultTextStyle.of(context).style.copyWith(fontSize: 12));
          painter.layout();
          desired = math.max(desired, painter.width.ceilToDouble() +
              (!queue && i == 0 ? 44 : queue && i >= 3 ? 54 : 22));
        }
        painter.dispose();
        resize(i, desired - widths[i]);
        if (_columnWidths.containsKey(scope)) persist();
      }
      final row = Row(children: [
        for (var i = 0; i < n; i++)
          SizedBox(width: widths[i], child: Padding(
            padding: EdgeInsets.only(left: i == 0 ? 0 : 8, right: 6),
            child: cells[i],
          )),
      ]);
      if (samples == null) return row;
      final color = FarlinkTokens.of(context).border;
      return Stack(fit: StackFit.expand, children: [
        row,
        for (var i = 0; i < n - 1; i++) Positioned(
          left: widths.take(i + 1).reduce((a, b) => a + b) - 5,
          width: 10, top: 0, bottom: 0,
          child: MouseRegion(
            cursor: SystemMouseCursors.resizeColumn,
            child: GestureDetector(
              key: ValueKey('divider-$scope-$i'),
              behavior: HitTestBehavior.opaque,
              onHorizontalDragUpdate: (event) => resize(i, event.delta.dx),
              onHorizontalDragEnd: (_) { if (_columnWidths.containsKey(scope)) persist(); },
              onHorizontalDragCancel: () { if (_columnWidths.containsKey(scope)) persist(); },
              onDoubleTap: () => fit(i),
              child: Center(child: Container(width: 1, height: 15, color: Color.lerp(color, FarlinkTokens.of(context).textMuted, .36))),
            ),
          ),
        ),
      ]);
    }));
  }

  Widget _buildPaneTableHeader(
    _DirectoryPane pane,
    FarlinkTokens tokens,
  ) {
    final allSelected = pane.selectableCount > 0 && pane.selected.length == pane.selectableCount;
    Widget sortHeader(String title, _SortColumn col) {
      final active = pane.sortColumn == col;
      return Padding(
        padding: EdgeInsets.only(left: col == _SortColumn.name ? 24 : 0),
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
                      color: active || _desktopWindow ? tokens.textPrimary : tokens.textMuted,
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
      color: _desktopWindow ? tokens.workspaceBg : tokens.cardBg,
      child: Row(
        children: [
          _FileCheck(
            key: ValueKey('select-all-${pane.isLocal ? 'local' : 'remote'}'),
            value: pane.selected.isEmpty ? false : allSelected ? true : null,
            label: '全选',
            onTap: _ready && pane.selectableCount > 0
                ? () => _selectFiles(pane, allSelected ? _Selection.clear : _Selection.all)
                : null,
          ),
          if (_viewMode == 'list') ...[
            const SizedBox(width: 5),
            _columns(pane.isLocal ? 'local' : 'remote', [
              sortHeader('名称', _SortColumn.name),
              sortHeader('修改日期', _SortColumn.modified),
              sortHeader('类型', _SortColumn.type),
              sortHeader('大小', _SortColumn.size),
            ], samples: (i) => pane.entries.map((e) => switch (i) {
              0 => e.name, 1 => e.modifiedDisplay, 2 => e.typeLabel, _ => _formatSize(e.size),
            })),
          ] else
            Expanded(child: Text('已选 ${pane.selected.length} 项',
                style: TextStyle(fontSize: 11.5, color: tokens.textSecondary))),
          _invertButton(tokens, pane.isLocal ? 'local' : 'remote',
              _ready && pane.selectableCount > 0 ? () => _selectFiles(pane, _Selection.invert) : null),
        ],
      ),
    );
  }

  Widget _buildEntryRow(
    _DirectoryPane pane,
    _FileEntry entry, {
    required _FileDrag? selection,
    required bool local,
    required FarlinkTokens tokens,
  }) {
    final selected = selection != null;
    final canSelect = _ready && !entry.link && pane.path != '@roots';
    final highlighted = selected && _finderStyle;
    final detailColor = highlighted ? tokens.onBrand : tokens.textSecondary;
    final item = Semantics(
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
          decoration: BoxDecoration(
            color: highlighted ? tokens.brandBlue
                : selected ? tokens.brandBlue.withValues(alpha: .13) : null,
            borderRadius: BorderRadius.circular(_finderStyle ? 5 : 3),
          ),
          child: Row(
            children: [
              _FileCheck(
                key: ValueKey('check-${local ? 'local' : 'remote'}:${entry.path}'),
                label: entry.name,
                value: selected,
                onTap: canSelect ? () => _tapEntry(pane, entry, local: local, check: true) : null,
              ),
              const SizedBox(width: 5),
              _columns(local ? 'local' : 'remote', [
                Row(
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
                          color: highlighted ? tokens.onBrand : tokens.textPrimary,
                        ),
                      ),
                    ),
                  ],
                ),
                Text(
                  entry.modifiedDisplay,
                  maxLines: 1,
                  overflow: TextOverflow.ellipsis,
                  style: TextStyle(fontSize: 11.5, color: detailColor),
                ),
                Text(
                  entry.typeLabel,
                  maxLines: 1,
                  overflow: TextOverflow.ellipsis,
                  style: TextStyle(fontSize: 11.5, color: detailColor),
                ),
                Text(
                  entry.directory ? '--' : _formatSize(entry.size),
                  maxLines: 1,
                  overflow: TextOverflow.ellipsis,
                  style: TextStyle(
                    fontSize: 11.5,
                    color: detailColor,
                    fontFeatures: const [FontFeature.tabularFigures()],
                  ),
                ),
              ]),
              const SizedBox(width: 34),
            ],
          ),
        ),
      ),
    );
    final row = item;
    if (!canSelect || !_browserSupported) return row;
    return Draggable<_FileDrag>(
      data: selection ?? _FileDrag(local, pane.path, [entry]),
      maxSimultaneousDrags: 1,
      feedback: Directionality(
        textDirection: Directionality.of(context),
        child: DecoratedBox(
          decoration: BoxDecoration(
            color: tokens.cardBg,
            border: Border.all(color: tokens.border),
            borderRadius: farlinkFieldRadius,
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

  Widget _taskButton(
    FarlinkTokens tokens,
    List<FarlinkFileTransferTask> tasks,
    _TaskAction action, {
    String? batchLabel,
    bool iconsOnly = false,
  }) {
    final dark = ShadTheme.of(context).brightness == Brightness.dark;
    final (icon, label, ink) = switch (action) {
      _TaskAction.pause => (LucideIcons.pause, '暂停传输',
          dark ? const Color(0xFFFFD454) : const Color(0xFFA87500)),
      _TaskAction.resume => (LucideIcons.play, '继续传输', tokens.brandBlue),
      _TaskAction.cancel => (LucideIcons.circleX, '取消传输',
          dark ? const Color(0xFFFFA55C) : const Color(0xFFD65300)),
      _TaskAction.delete => (LucideIcons.trash2, '删除任务记录',
          dark ? const Color(0xFFFF757E) : tokens.danger),
    };
    final enabled = tasks.any((t) => _canManage(t, action));
    final single = batchLabel == null;
    // ShadButton dims disabled content by 50%. Keep its ink neutral on both themes.
    final batchInk = _desktopWindow && !single && action != _TaskAction.cancel
        ? tokens.textPrimary : ink;
    final color = enabled ? batchInk : tokens.textSecondary;
    Color feedback(double amount) =>
        enabled ? Color.lerp(color, tokens.textPrimary, amount)! : color;
    const transparent = Color(0x00000000);
    final key = ValueKey('task-${action.name}-${single ? tasks.first.id : 'batch'}');
    if (_windowsWindow && !single) {
      return windowsTransferButton(
        key: key, height: 27, onPressed: enabled ? () => _manageTasks(tasks, action) : null,
        padding: const EdgeInsets.symmetric(horizontal: 8),
        child: Row(mainAxisSize: MainAxisSize.min, children: [
          Icon(icon, size: 14, color: color, semanticLabel: iconsOnly ? batchLabel : null),
          if (!iconsOnly) ...[
            const SizedBox(width: 4),
            Text(batchLabel, style: TextStyle(fontSize: 12, color: color)),
          ],
        ]),
      );
    }
    final button = ShadButton.ghost(
      key: key,
      width: single ? 26 : null, height: 26,
      size: ShadButtonSize.sm,
      padding: single ? EdgeInsets.zero : const EdgeInsets.symmetric(horizontal: 8),
      enabled: enabled,
      onPressed: enabled ? () => _manageTasks(tasks, action) : null,
      decoration: ShadDecoration.none,
      shadows: const [],
      backgroundColor: transparent,
      hoverBackgroundColor: transparent,
      pressedBackgroundColor: transparent,
      foregroundColor: color,
      hoverForegroundColor: feedback(.18),
      pressedForegroundColor: feedback(.36),
      child: Row(mainAxisSize: MainAxisSize.min, children: [
        Icon(icon, size: single ? 16 : 14, semanticLabel: single ? label : iconsOnly ? batchLabel : null),
        if (!single && !iconsOnly) ...[
          const SizedBox(width: 4),
          Text(batchLabel, style: const TextStyle(fontSize: 12, fontWeight: FontWeight.w600)),
        ],
      ]),
    );
    if (!single) {
      return _macWindow ? DecoratedBox(decoration: _macControlDecoration(tokens), child: button) : button;
    }
    final hint = enabled ? label
        : _cancelling.containsKey(tasks.first.id) ? '取消中'
        : !_ready ? '当前连接不可用'
        : !tasks.first.canCancel ? '当前状态无法$label'
        : tasks.first.receiving && !_browserSupported ? '对方版本不支持远程取消'
        : action == _TaskAction.delete ? '任务结束后可删除'
        : '对方版本不支持暂停和继续';
    return ShadTooltip(
      builder: (_) => Text(hint),
      child: enabled ? button : GestureDetector(
        behavior: HitTestBehavior.opaque, excludeFromSemantics: true,
        // Disabled commands must not change the row selection.
        onTap: () {}, child: button,
      ),
    );
  }

  Widget _buildTransferList(FarlinkTokens tokens, {required bool threeRows}) {
    const rowHeight = 40.0;
    const divider = 1.0;
    // Let the toolbar and column headings take their natural height. Cap only
    // the scroll viewport in the split desktop browser, not the task-only tab.
    Widget viewport({required Widget child}) => threeRows
        ? SizedBox(height: 3 * rowHeight + 2 * divider, child: child)
        : Expanded(child: child);
    final dismissed = _dismissedIds;
    final tasks = (_snapshot?.tasks ?? const <FarlinkFileTransferTask>[])
        .where((t) => !dismissed.contains(t.id)).toList();
    final indexById = {for (var i = 0; i < tasks.length; ++i) tasks[i].id: i};
    final completed = tasks.where((t) => t.status == 'completed').length;
    final hasSelection = _selectedTasks.isNotEmpty;
    final allSelected = hasSelection && _selectedTasks.length == tasks.length;
    final targets = hasSelection ? tasks.where((t) => _selectedTasks.contains(t.id)).toList() : tasks;
    final resume = !_desktopWindow && targets.any((t) => t.paused) && !targets.any((t) => t.canCancel && !t.paused);
    final pauseLabel = resume ? '继续' : '暂停';
    final headerColor = _desktopWindow ? tokens.textPrimary : tokens.textMuted;

    Widget cell(String text, {bool title = false, bool name = false}) =>
        Text(text, maxLines: 1, overflow: TextOverflow.ellipsis,
          style: TextStyle(fontSize: name ? 12 : 11.5,
              color: title ? headerColor : name ? tokens.textPrimary : tokens.textSecondary));

    Widget pathCell(bool remote, String path) => Row(children: [
        Container(
          padding: const EdgeInsets.symmetric(horizontal: 5, vertical: 1),
          decoration: BoxDecoration(
            color: remote ? const Color(0xFF14835B) : tokens.softButtonBg,
            borderRadius: BorderRadius.circular(3),
          ),
          child: Text(remote ? '远端' : '本机', style: TextStyle(
              fontSize: 10, color: remote ? const Color(0xFFFFFFFF) : tokens.textSecondary)),
        ),
        const SizedBox(width: 5),
        Expanded(child: cell(path)),
      ]);

    return _selectionArea(_taskFocus, (how) => _selectTasks(tasks, how), Container(
      decoration: BoxDecoration(
        color: tokens.workspaceBg,
        border: Border.all(color: tokens.border),
        borderRadius: _desktopWindow ? farlinkFieldRadius : farlinkPanelRadius,
      ),
      child: LayoutBuilder(builder: (context, constraints) {
        final compact = constraints.maxWidth < (_desktopWindow ? 740 : 670);
        final batchIconsOnly = _desktopWindow && (constraints.maxWidth < 420 ||
            MediaQuery.textScalerOf(context).scale(12) > 15);
        return Column(
          crossAxisAlignment: CrossAxisAlignment.stretch,
          children: [
            Padding(
              padding: _desktopWindow && !compact ? const EdgeInsets.fromLTRB(15, 9, 10, 9)
                  : const EdgeInsets.fromLTRB(12, 8, 10, 8),
              child: Row(children: [
                if (!compact) ...[
                  Text('传输列表', style: TextStyle(fontSize: 13.5, fontWeight: FontWeight.w600, color: tokens.textPrimary)),
                  const SizedBox(width: 8),
                ],
                Expanded(child: Text(hasSelection ? '已选 ${_selectedTasks.length} 项' : '已传输 $completed 个文件',
                    maxLines: 1, overflow: TextOverflow.ellipsis,
                    style: TextStyle(fontSize: 12, color: tokens.textMuted))),
                _invertButton(tokens, 'tasks', tasks.isEmpty ? null : () => _selectTasks(tasks, _Selection.invert)),
                const SizedBox(width: 6),
                if (_desktopWindow) ...[
                  _taskButton(tokens, targets, _TaskAction.resume, iconsOnly: batchIconsOnly,
                      batchLabel: compact ? '开始' : hasSelection ? '开始所选' : '全部开始'),
                  const SizedBox(width: 6),
                ],
                _taskButton(tokens, targets, resume ? _TaskAction.resume : _TaskAction.pause,
                    iconsOnly: batchIconsOnly, batchLabel: compact ? pauseLabel : hasSelection ? '$pauseLabel所选' : '全部$pauseLabel'),
                const SizedBox(width: 6),
                _taskButton(tokens, targets, _TaskAction.cancel, iconsOnly: batchIconsOnly, batchLabel: compact ? '取消' : hasSelection ? '取消所选' : '全部取消'),
                const SizedBox(width: 6),
                _taskButton(tokens, targets, _TaskAction.delete,
                    iconsOnly: batchIconsOnly, batchLabel: compact ? '删除' : hasSelection ? '删除所选' : '删除已结束'),
              ]),
            ),
            Container(height: 1, color: _desktopWindow ? tokens.border : tokens.separator),
            Container(
              height: 28,
              padding: const EdgeInsets.symmetric(horizontal: 10),
              color: _desktopWindow ? tokens.workspaceBg : tokens.cardBg,
              child: Row(children: [
                _FileCheck(
                  key: const ValueKey('select-all-tasks'), label: '全选任务',
                  value: !hasSelection ? false : allSelected ? true : null,
                  onTap: tasks.isEmpty ? null : () => _selectTasks(tasks, allSelected ? _Selection.clear : _Selection.all),
                ),
                const SizedBox(width: 5),
                _columns('queue', [
                  cell('名称', title: true),
                  cell('状态', title: true),
                  if (!compact) ...[
                    cell('大小', title: true),
                    cell('发送路径', title: true),
                    cell('接收路径', title: true),
                  ],
                ], samples: (i) => tasks.map((task) {
                  final record = _taskPathRecords[task.id];
                  return switch (i) {
                    0 => task.name, 1 => '99% · 999.9 MB/s', 2 => _formatSize(task.size),
                    3 => task.receiving ? record?.sourcePath ?? '' : task.localPath,
                    _ => task.receiving ? task.localPath : record?.destPath ?? '',
                  };
                })),
                SizedBox(width: 88, child: Text('操作', textAlign: TextAlign.center,
                    style: TextStyle(fontSize: 11.5, color: headerColor))),
              ]),
            ),
            Container(height: 1, color: _desktopWindow ? tokens.border : tokens.separator),
            viewport(
              child: tasks.isEmpty
                  ? Center(child: Text(_operationPending ? '等待对方准备文件…' : '暂无传输任务',
                      style: TextStyle(fontSize: 12.5, color: tokens.textMuted)))
                  : ListView.separated(
                      controller: _taskScroll,
                      padding: threeRows ? EdgeInsets.zero : null,
                      itemCount: tasks.length,
                      findItemIndexCallback: (key) => key is ValueKey<int> ? indexById[key.value] : null,
                      separatorBuilder: (_, _) => Container(height: divider, color: tokens.separator),
                      itemBuilder: (context, index) {
                        final task = tasks[index];
                        final selected = _selectedTasks.contains(task.id);
                        final progress = task.size == 0
                            ? (task.status == 'completed' ? 1.0 : 0.0)
                            : ((_confirmed[task.id] ?? task.transferred) / task.size)
                                .clamp(0.0, task.canCancel ? .999 : 1.0);
                        final record = _taskPathRecords[task.id];
                        final sendPath = task.receiving ? record?.sourcePath
                            : task.localPath.isNotEmpty ? task.localPath : record?.sourcePath;
                        final recvPath = task.receiving && task.localPath.isNotEmpty
                            ? task.localPath : record?.destPath;
                        return GestureDetector(
                          key: ValueKey(task.id),
                          behavior: HitTestBehavior.opaque,
                          onTap: () => _tapTask(tasks, index),
                          child: Container(
                            height: rowHeight,
                            color: selected ? tokens.brandBlue.withValues(alpha: .12) : null,
                            padding: const EdgeInsets.symmetric(horizontal: 10),
                            child: Row(children: [
                              _FileCheck(
                                key: ValueKey('check-task-${task.id}'),
                                label: '选择 ${task.name}',
                                value: selected,
                                onTap: () => _tapTask(tasks, index, check: true),
                              ),
                              const SizedBox(width: 5),
                              _columns('queue', [
                                cell(task.name, name: true),
                                _buildTaskStatusCell(task, progress, tokens),
                                if (!compact) ...[
                                  cell(_formatSize(task.size)),
                                  pathCell(task.receiving, sendPath ?? '—'),
                                  pathCell(!task.receiving, recvPath ?? '—'),
                                ],
                              ]),
                              _taskButton(tokens, [task], task.paused ? _TaskAction.resume : _TaskAction.pause),
                              const SizedBox(width: 5),
                              _taskButton(tokens, [task], _TaskAction.cancel),
                              const SizedBox(width: 5),
                              _taskButton(tokens, [task], _TaskAction.delete),
                            ]),
                          ),
                        );
                      },
                    ),
            ),
          ],
        );
      }),
    ));
  }

  Widget _buildTaskStatusCell(
    FarlinkFileTransferTask task,
    double progress,
    FarlinkTokens tokens,
  ) {
    if (_cancelling.containsKey(task.id)) return const Text('取消中');
    if (task.status == 'completed') {
      return Row(
        children: [
          Icon(LucideIcons.check, size: 13.5, color: tokens.brandBlue),
          const SizedBox(width: 4),
          Flexible(child: Text(
            task.receiving ? '已接收' : '已发送',
            maxLines: 1, overflow: TextOverflow.ellipsis,
            style: TextStyle(fontSize: 12, color: tokens.textPrimary),
          )),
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
    final pct = (progress * 100).floor();
    final kb = task.rateBps / 8192;
    final rate = kb >= 1048576 ? '${(kb / 1048576).toStringAsFixed(1)} GB/s'
        : kb >= 1024 ? '${(kb / 1024).toStringAsFixed(1)} MB/s'
        : '${kb.toStringAsFixed(kb > 0 && kb < 1 ? 2 : 0)} KB/s';
    return Padding(
      padding: const EdgeInsets.only(right: 8),
      child: Column(
        mainAxisAlignment: MainAxisAlignment.center,
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: [
          Text(
            task.paused ? '已暂停 · $pct%' : task.status == 'queued' ? '排队中' : '$pct% · $rate',
            maxLines: 1,
            overflow: TextOverflow.ellipsis,
            style: TextStyle(fontSize: 11, color: tokens.textSecondary),
          ),
          const SizedBox(height: 3),
          TweenAnimationBuilder<double>(
            key: ValueKey(task.id),
            tween: Tween(begin: progress, end: progress),
            duration: MediaQuery.disableAnimationsOf(context) ? Duration.zero : const Duration(milliseconds: 100),
            builder: (_, value, _) => ShadProgress(
              value: value, minHeight: 4,
              semanticsLabel: '${task.name}传输进度',
              semanticsValue: '$pct%',
            ),
          ),
        ],
      ),
    );
  }
}

Widget _fileAction(
  FarlinkTokens tokens, {
  Key? key,
  bool outlined = false,
  bool windows = false,
  required VoidCallback? onPressed,
  required Widget child,
  double? width,
  double? height,
  EdgeInsets? padding,
}) {
  final enabled = onPressed != null;
  if (windows) {
    return windowsTransferButton(
      key: key, height: height, padding: padding, onPressed: onPressed, child: child,
    );
  }
  if (outlined) {
    return ShadButton.outline(
      key: key, size: ShadButtonSize.sm, width: width, height: height, padding: padding,
      enabled: enabled, onPressed: onPressed,
      backgroundColor: enabled ? tokens.workspaceBg : tokens.softButtonBg,
      foregroundColor: enabled ? tokens.textPrimary : tokens.textSecondary,
      child: child,
    );
  }
  return ShadButton(
    key: key, size: ShadButtonSize.sm, width: width, height: height, padding: padding,
    enabled: enabled, onPressed: onPressed,
    backgroundColor: enabled ? tokens.brandBlue : tokens.softButtonBg,
    foregroundColor: enabled ? tokens.onBrand : tokens.textSecondary,
    child: child,
  );
}

bool get _finderStyle => defaultTargetPlatform == TargetPlatform.macOS;

class _FileCheck extends StatelessWidget {
  const _FileCheck({
    super.key,
    required this.value,
    required this.label,
    required this.onTap,
  });

  final bool? value;
  final String label;
  final VoidCallback? onTap;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    if (fluent.FluentTheme.maybeOf(context) != null) {
      return SizedBox.square(
        dimension: 26,
        child: Center(child: fluent.Checkbox(
          checked: value, semanticLabel: label,
          onChanged: onTap == null ? null : (_) => onTap!(),
        )),
      );
    }
    final marked = value != false;
    final enabled = onTap != null;
    final color = enabled ? tokens.brandBlue : tokens.textMuted;
    return Semantics(
      container: true, label: label, checked: value,
      mixed: value == null ? true : null,
      enabled: enabled, onTap: onTap, excludeSemantics: true,
      child: CallbackShortcuts(
        bindings: {
          if (enabled) const SingleActivator(LogicalKeyboardKey.space): onTap!,
          if (enabled) const SingleActivator(LogicalKeyboardKey.enter): onTap!,
        },
        child: Focus(
          canRequestFocus: enabled,
          child: Builder(builder: (context) {
            final focused = Focus.of(context).hasFocus;
            return MouseRegion(
              cursor: enabled ? SystemMouseCursors.click : MouseCursor.defer,
              child: GestureDetector(
                behavior: HitTestBehavior.opaque, onTap: onTap,
                child: SizedBox.square(
                  dimension: 26,
                  child: Center(
                    child: Container(
                      width: 15, height: 15,
                      decoration: BoxDecoration(
                        color: marked ? color : tokens.workspaceBg,
                        border: Border.all(
                          color: marked && _finderStyle ? tokens.onBrand.withValues(alpha: .85)
                              : marked || focused ? color : tokens.textMuted.withValues(alpha: enabled ? .85 : .4),
                        ),
                        borderRadius: BorderRadius.circular(_finderStyle ? 4 : 3),
                        boxShadow: focused ? [BoxShadow(color: color.withValues(alpha: .24), spreadRadius: 2)] : null,
                      ),
                      child: marked ? Icon(value == null ? LucideIcons.minus : LucideIcons.check,
                          size: 12, color: tokens.onBrand) : null,
                    ),
                  ),
                ),
              ),
            );
          }),
        ),
      ),
    );
  }
}

// Shell/NSWorkspace images win, including special folders. Keep a matching
// folder silhouette for the creation tool and while previews are in flight.
Widget _folderImage(String path, {
  required double size, Uint8List? thumbnail, bool create = false,
  bool enabled = true, Color? accent,
}) {
  final windows = path.isEmpty || path.startsWith('@')
      ? defaultTargetPlatform == TargetPlatform.windows
      : !path.startsWith('/');
  final fallback = CustomPaint(
    size: Size.square(size),
    painter: _FolderPainter(windows, enabled, create ? accent : null),
  );
  if (thumbnail == null || thumbnail.isEmpty) return fallback;
  return Image.memory(thumbnail, width: size, height: size, fit: BoxFit.contain,
      filterQuality: FilterQuality.medium, gaplessPlayback: true,
      errorBuilder: (_, _, _) => fallback);
}

class _FolderPainter extends CustomPainter {
  const _FolderPainter(this.windows, this.enabled, this.plus);
  final bool windows;
  final bool enabled;
  final Color? plus;

  @override
  void paint(Canvas canvas, Size size) {
    canvas.scale(size.width / 24, size.height / 24);
    final paint = Paint();
    final back = Path()
      ..moveTo(1, 6)..quadraticBezierTo(1, 3, 4, 3)
      ..lineTo(9, 3)..lineTo(12, 5.5)..lineTo(20.5, 5.5)
      ..quadraticBezierTo(23, 5.5, 23, 8)..lineTo(23, 18)
      ..quadraticBezierTo(23, 21, 20, 21)..lineTo(4, 21)
      ..quadraticBezierTo(1, 21, 1, 18)..close();
    paint.color = !enabled ? const Color(0xFF939AA3)
        : windows ? const Color(0xFFF4A923) : const Color(0xFF3296DA);
    canvas.drawPath(back, paint);
    canvas.drawRRect(RRect.fromRectAndRadius(
        const Rect.fromLTRB(2.3, 7.2, 21.7, 15), const Radius.circular(1)),
        paint..color = const Color(0xFFEFF7FF));
    const front = Rect.fromLTRB(1, 8.5, 23, 21);
    paint.shader = LinearGradient(
      begin: Alignment.topCenter, end: Alignment.bottomCenter,
      colors: !enabled ? const [Color(0xFFC8CCD1), Color(0xFFA7ADB5)]
          : windows ? const [Color(0xFFFFE591), Color(0xFFFFCA47)]
          : const [Color(0xFF8CD8FF), Color(0xFF4AAAF2)],
    ).createShader(front);
    canvas.drawRRect(RRect.fromRectAndRadius(front, Radius.circular(windows ? 1.8 : 2.5)), paint);
    if (plus == null) return;
    paint.shader = null;
    canvas.drawCircle(const Offset(18, 17), 6, paint..color = const Color(0xFFFFFFFF));
    canvas.drawCircle(const Offset(18, 17), 5.2,
        paint..color = enabled ? plus! : const Color(0xFF9298A1));
    paint..color = const Color(0xFFFFFFFF)..strokeWidth = 1.7..strokeCap = StrokeCap.round;
    canvas.drawLine(const Offset(15.4, 17), const Offset(20.6, 17), paint);
    canvas.drawLine(const Offset(18, 14.4), const Offset(18, 19.6), paint);
  }

  @override
  bool shouldRepaint(_FolderPainter old) =>
      windows != old.windows || enabled != old.enabled || plus != old.plus;
}

BoxDecoration _macControlDecoration(FarlinkTokens tokens) => BoxDecoration(
  color: tokens.workspaceBg,
  border: Border.all(color: tokens.border),
  borderRadius: farlinkPanelRadius,
  boxShadow: const [BoxShadow(color: Color(0x1F000000), blurRadius: 3, offset: Offset(0, 1))],
);

class _NavIconGroup extends StatelessWidget {
  const _NavIconGroup({
    required this.macWindow,
    required this.path,
    required this.canBack,
    required this.canUp,
    required this.canRefresh,
    required this.canMkdir,
    required this.onBack,
    required this.onUp,
    required this.onRefresh,
    required this.onMkdir,
  });

  final bool macWindow;
  final String path;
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
    Widget btn(IconData? icon, String label, bool enabled, VoidCallback onTap) {
      if (fluent.FluentTheme.maybeOf(context) != null) {
        return SizedBox.square(
          dimension: 28,
          child: fluent.IconButton(
            onPressed: enabled ? onTap : null,
            style: const fluent.ButtonStyle(padding: WidgetStatePropertyAll(EdgeInsets.zero)),
            icon: icon == null
                ? Semantics(label: label, child: _folderImage(path, size: 19,
                    create: true, enabled: enabled, accent: tokens.brandBlue))
                : Icon(icon, size: 16, semanticLabel: label),
          ),
        );
      }
      final button = ShadButton.ghost(
        width: macWindow ? 29 : 27, height: 28, padding: EdgeInsets.zero,
        enabled: enabled, onPressed: enabled ? onTap : null,
        backgroundColor: const Color(0x00000000),
        hoverBackgroundColor: tokens.brandBlue.withValues(alpha: .08),
        pressedBackgroundColor: tokens.brandBlue.withValues(alpha: .15),
        child: icon == null
            ? Semantics(label: label, child: _folderImage(path, size: 19,
                create: true, enabled: enabled, accent: tokens.brandBlue))
            : Icon(icon, size: 15, semanticLabel: label,
                color: !enabled ? tokens.textSecondary : macWindow ? tokens.textPrimary : tokens.brandBlue),
      );
      return macWindow ? DecoratedBox(decoration: _macControlDecoration(tokens), child: button) : button;
    }

    final gap = SizedBox(width: macWindow ? 6 : 3);
    return SizedBox(
      height: 30,
      child: Row(
        mainAxisSize: MainAxisSize.min,
        children: [
          btn(LucideIcons.chevronLeft, '后退', canBack, onBack),
          gap,
          btn(LucideIcons.chevronUp, '上一级', canUp, onUp),
          gap,
          btn(LucideIcons.rotateCw, '刷新', canRefresh, onRefresh),
          gap,
          btn(null, '新建文件夹', canMkdir, onMkdir),
        ],
      ),
    );
  }
}

const _computerLabel = '此电脑';

_QuickAccessItem get _computerItem => _QuickAccessItem(
  label: _computerLabel,
  path: '@roots',
  icon: _finderStyle ? LucideIcons.hardDrive : LucideIcons.monitor,
);

Widget _quickIcon(_QuickAccessItem item, Uint8List? thumbnail, Color color) {
  if (item.icon == LucideIcons.folder) {
    return _folderImage(item.path, size: 18, thumbnail: thumbnail);
  }
  const size = 18.0;
  final fallback = Icon(item.icon, size: size, color: color);
  if (thumbnail == null || thumbnail.isEmpty) return fallback;
  return Image.memory(
    thumbnail, width: size, height: size, fit: BoxFit.contain,
    filterQuality: FilterQuality.medium,
    gaplessPlayback: true, errorBuilder: (_, _, _) => fallback,
  );
}

class _QuickAccessRow extends StatefulWidget {
  const _QuickAccessRow({
    required this.item,
    required this.thumbnail,
    required this.active,
    required this.onTap,
  });

  final _QuickAccessItem item;
  final Uint8List? thumbnail;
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
          margin: const EdgeInsets.symmetric(horizontal: 4),
          padding: const EdgeInsets.symmetric(horizontal: 4),
          decoration: BoxDecoration(
            color: _hovered || widget.active ? tokens.sidebarSelectedBg : null,
            borderRadius: farlinkCompactButtonRadius,
          ),
          child: Row(
            children: [
              _quickIcon(widget.item, widget.thumbnail, tokens.brandBlue),
              const SizedBox(width: 8),
              Expanded(
                child: Text(
                  widget.item.label,
                  textAlign: TextAlign.start,
                  maxLines: 1,
                  overflow: TextOverflow.ellipsis,
                  style: TextStyle(fontSize: 12, color: tokens.textPrimary),
                ),
              ),
              if (widget.active) Icon(LucideIcons.check, size: 13, color: tokens.brandBlue),
            ],
          ),
        ),
      ),
    );
  }
}

// Only intercept wheel ticks. Pointer drags and trackpad momentum keep the
// platform physics. Accumulate against the destination during rapid bursts.
class _WheelController extends ScrollController {
  _WheelController() : super(keepScrollOffset: false);

  @override
  ScrollPosition createScrollPosition(
    ScrollPhysics physics, ScrollContext context, ScrollPosition? oldPosition,
  ) => _WheelPosition(physics: physics, context: context, oldPosition: oldPosition);
}

class _WheelPosition extends ScrollPositionWithSingleContext {
  _WheelPosition({required super.physics, required super.context, super.oldPosition})
      : super(keepScrollOffset: false);

  double? _target;
  int _revision = 0;

  @override
  void pointerScroll(double delta) {
    final rev = ++_revision;
    final targetContext = context.notificationContext;
    if (delta == 0 || delta.abs() < 5 || targetContext == null ||
        MediaQuery.maybeOf(targetContext)?.disableAnimations == true) {
      _target = null;
      super.pointerScroll(delta);
      return;
    }
    final previous = _target;
    final sameDirection = previous != null && (previous - pixels) * delta > 0;
    final target = ((sameDirection ? previous : pixels) + delta)
        .clamp(minScrollExtent, maxScrollExtent).toDouble();
    _target = target;
    unawaited(animateTo(target, duration: const Duration(milliseconds: 145),
        curve: Curves.easeOutCubic).whenComplete(() {
      if (rev == _revision) _target = null;
    }));
  }
}

class _DirectoryPane {
  _DirectoryPane({required this.isLocal});

  final bool isLocal;
  final pathInput = TextEditingController();
  String submittedPath = "";
  String get inputPath {
    final text = pathInput.text.trim();
    return path == '@roots' && text == _computerLabel ? '@roots' : text;
  }

  final pathFocusNode = FocusNode();
  final quickAccessCtrl = ShadPopoverController();
  final quickJumpScrollCtrl = _WheelController();
  final listScroll = _WheelController();
  final menuScroll = _WheelController();
  final selectionFocus = FocusNode();
  String path = '';
  String parent = '';
  String homePath = '';
  int requestId = 0;
  int rootsRequestId = 0;
  int quickAccessRequestId = 0;
  final thumbRequests = <int>{};
  final recent = <String, List<_FileEntry>>{};

  void rememberDirectory(String directory, List<_FileEntry> items) {
    recent.remove(directory);
    if (items.isEmpty || items.length > 4096) return;
    while (recent.length >= 10 ||
        recent.values.fold<int>(items.length, (n, list) => n + list.length) > 8192) {
      recent.remove(recent.keys.first);
    }
    recent[directory] = items;
  }
  final quickRevision = ValueNotifier(0);
  int selectableCount = 0;
  String? selectionAnchor;
  bool thumbRequestScheduled = false;
  final Set<String> thumbRequested = <String>{};
  List<_FileEntry> thumbEntries = const [];
  int thumbIndex = 0;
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
    final items = <_QuickAccessItem>[_computerItem];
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

  void toggleSelection(_FileEntry entry) {
    selectionAnchor = entry.path;
    if (selected.remove(entry.path) == null) selected[entry.path] = entry;
  }

  void clearListing() {
    rawEntries = entries = const [];
    selectableCount = 0;
    selectionAnchor = null;
    selected.clear();
  }

  void sortEntries() {
    final list = List<_FileEntry>.from(rawEntries);
    list.sort((a, b) {
      if (a.directory != b.directory) return a.directory ? -1 : 1;
      final cmp = switch (sortColumn) {
        _SortColumn.name =>
          a.sortName.compareTo(b.sortName),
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
  _FileEntry({
    required this.name,
    required this.path,
    required this.directory,
    required this.size,
    required this.link,
    this.modified = '',
    this.modifiedMs = 0,
  });

  static final _windowsDrive = RegExp(r'^[A-Za-z]:[\\/]');

  factory _FileEntry.fromJson(String root, Map<String, dynamic> json) {
    final name = json['name'] as String;
    final windows =
        _windowsDrive.hasMatch(root) || root.startsWith(r'\\');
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
  late final String sortName = name.toLowerCase();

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
    'session_pending' => '文件传输连接尚未就绪，请稍后重试。',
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
    'already_finished' => '任务已结束。',
    'pause_unavailable' => '当前任务暂不支持暂停或继续。',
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
