import 'dart:async';
import 'dart:convert';
import 'dart:typed_data';

import 'package:flutter/widgets.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/farlink_controller.dart';
import '../../core/farlink_models.dart';
import '../../theme/farlink_theme.dart';

/// UU-Remote-style installed application picker for Quick Launch:
/// - Displays discovered apps from the remote host (Start Menu + Desktop on
///   Windows, /Applications on macOS, .desktop on Linux) with icons & search
/// - Multi-select checkboxes with batch add
/// - Inline toggle to manually add a custom name + command/path
class QuickLaunchPickerDialog extends StatefulWidget {
  const QuickLaunchPickerDialog({
    super.key,
    required this.device,
    required this.loadApps,
    this.existingCommands = const {},
    this.embedded = false,
  });

  final DeviceEntry device;

  /// Every application by name first, then the same list again as icons arrive.
  final Stream<List<RemoteInstalledApp>> Function() loadApps;
  final Set<String> existingCommands;
  final bool embedded;

  @override
  State<QuickLaunchPickerDialog> createState() =>
      _QuickLaunchPickerDialogState();
}

class _QuickLaunchPickerDialogState extends State<QuickLaunchPickerDialog> {
  final _searchCtrl = TextEditingController();
  final _manualTitleCtrl = TextEditingController();
  final _manualCmdCtrl = TextEditingController();
  final Map<String, Uint8List?> _decodedIcons = {};
  final Set<int> _selectedIndices = <int>{};

  List<RemoteInstalledApp> _apps = const [];
  StreamSubscription<List<RemoteInstalledApp>>? _loader;
  bool _loading = true;
  bool _manualMode = false;
  String _query = '';
  String _loadError = '';

  @override
  void initState() {
    super.initState();
    _searchCtrl.addListener(() {
      final q = _searchCtrl.text.trim().toLowerCase();
      if (q != _query && mounted) {
        setState(() => _query = q);
      }
    });
    unawaited(_loadApps());
  }

  @override
  void dispose() {
    unawaited(_loader?.cancel());
    _searchCtrl.dispose();
    _manualTitleCtrl.dispose();
    _manualCmdCtrl.dispose();
    super.dispose();
  }

  Future<void> _loadApps() async {
    await _loader?.cancel();
    if (!mounted) return;
    setState(() {
      _apps = const [];
      _selectedIndices.clear();
      _decodedIcons.clear();
      _loading = true;
      _loadError = '';
    });
    _loader = widget.loadApps().listen(
      (apps) {
        if (!mounted) return;
        setState(() {
          _apps = apps;
          _loading = false;
        });
      },
      onDone: () {
        if (!mounted || !_loading) return;
        setState(() {
          _loading = false;
          _loadError = '未获取到被控端的应用列表，请确认设备在线后点击「刷新」，或点击右上角「手动添加」。';
        });
      },
    );
  }

  Uint8List? _iconBytes(RemoteInstalledApp app) {
    if (app.iconBase64.isEmpty) return null;
    return _decodedIcons.putIfAbsent(app.path, () {
      try {
        return base64Decode(app.iconBase64);
      } catch (_) {
        return null;
      }
    });
  }

  List<int> get _filteredIndices {
    final res = <int>[];
    for (var i = 0; i < _apps.length; i++) {
      final app = _apps[i];
      if (_query.isEmpty ||
          app.name.toLowerCase().contains(_query) ||
          app.path.toLowerCase().contains(_query)) {
        res.add(i);
      }
    }
    return res;
  }

  void _submit() {
    if (_manualMode) {
      final title = _manualTitleCtrl.text.trim();
      final cmd = _manualCmdCtrl.text.trim();
      if (title.isEmpty) return;
      Navigator.of(context).pop<
        List<({String title, String command, String iconBase64})>
      >([(title: title, command: cmd, iconBase64: '')]);
      return;
    }
    if (_selectedIndices.isEmpty) return;
    final chosen = <({String title, String command, String iconBase64})>[];
    for (final idx in _selectedIndices) {
      if (idx >= 0 && idx < _apps.length) {
        final app = _apps[idx];
        chosen.add((
          title: app.name,
          command: app.path,
          iconBase64: app.iconBase64,
        ));
      }
    }
    Navigator.of(context).pop(chosen);
  }

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    final isDark = ShadTheme.of(context).brightness == Brightness.dark;
    final filtered = _filteredIndices;
    final canSubmit = _manualMode
        ? _manualTitleCtrl.text.trim().isNotEmpty
        : _selectedIndices.isNotEmpty;

    final body = Column(
          crossAxisAlignment: CrossAxisAlignment.stretch,
          children: [
            // Header row: Title + Search box (matching UU Remote reference)
            Row(
              children: [
                if (!widget.embedded)
                  Expanded(
                    child: Text(
                      '选择要添加的快速启动应用',
                      style: TextStyle(
                        fontSize: 16,
                        fontWeight: FontWeight.w600,
                        color: tokens.textPrimary,
                      ),
                    ),
                  ),
                if (!_manualMode)
                  widget.embedded
                      ? Expanded(
                          child: ShadInput(
                            controller: _searchCtrl,
                            placeholder: const Text('搜索已安装应用'),
                            leading: Padding(
                              padding: const EdgeInsets.only(left: 4),
                              child: Icon(
                                LucideIcons.search,
                                size: 14,
                                color: tokens.textMuted,
                              ),
                            ),
                          ),
                        )
                      : SizedBox(
                          width: 196,
                          child: ShadInput(
                            controller: _searchCtrl,
                            placeholder: const Text('搜索'),
                            leading: Padding(
                              padding: const EdgeInsets.only(left: 4),
                              child: Icon(
                                LucideIcons.search,
                                size: 14,
                                color: tokens.textMuted,
                              ),
                            ),
                          ),
                        ),
              ],
            ),
            const SizedBox(height: 12),

            // Subheader row: App count + Manual toggle + Refresh
            Row(
              children: [
                Expanded(
                  child: Text(
                    _manualMode
                        ? '手动输入应用名称与路径或命令'
                        : _loading
                        ? '正在获取被控端已安装应用…'
                        : '共有 ${filtered.length} 个应用可添加',
                    style: TextStyle(
                      fontSize: 13.5,
                      fontWeight: FontWeight.w600,
                      color: tokens.textPrimary,
                    ),
                  ),
                ),
                if (!_manualMode && !_loading)
                  ShadButton.ghost(
                    size: ShadButtonSize.sm,
                    onPressed: _loadApps,
                    child: Row(
                      mainAxisSize: MainAxisSize.min,
                      children: [
                        Icon(
                          LucideIcons.refreshCw,
                          size: 13,
                          color: tokens.textSecondary,
                        ),
                        const SizedBox(width: 4),
                        const Text('刷新'),
                      ],
                    ),
                  ),
                ShadButton.ghost(
                  size: ShadButtonSize.sm,
                  onPressed: () => setState(() => _manualMode = !_manualMode),
                  child: Text(_manualMode ? '返回应用列表' : '手动添加'),
                ),
              ],
            ),
            const SizedBox(height: 10),

            // Main body
            Expanded(
              child: _manualMode
                  ? Column(
                      crossAxisAlignment: CrossAxisAlignment.stretch,
                      children: [
                        const SizedBox(height: 8),
                        Text(
                          '应用名称',
                          style: TextStyle(
                            fontSize: 12.5,
                            fontWeight: FontWeight.w500,
                            color: tokens.textSecondary,
                          ),
                        ),
                        const SizedBox(height: 6),
                        ShadInput(
                          controller: _manualTitleCtrl,
                          placeholder: const Text('例如：原神、Steam、Visual Studio Code'),
                          autofocus: true,
                          onChanged: (_) => setState(() {}),
                        ),
                        const SizedBox(height: 14),
                        Text(
                          '可执行路径或快捷方式',
                          style: TextStyle(
                            fontSize: 12.5,
                            fontWeight: FontWeight.w500,
                            color: tokens.textSecondary,
                          ),
                        ),
                        const SizedBox(height: 6),
                        ShadInput(
                          controller: _manualCmdCtrl,
                          placeholder: const Text(
                            '例如：C:\\Program Files\\App\\app.exe 或 /Applications/App.app',
                          ),
                          onSubmitted: (_) => _submit(),
                        ),
                      ],
                    )
                  : _loading
                  ? Center(
                      child: Column(
                        mainAxisSize: MainAxisSize.min,
                        children: [
                          Icon(
                            LucideIcons.loaderCircle,
                            size: 26,
                            color: tokens.brandBlue,
                          ),
                          const SizedBox(height: 10),
                          Text(
                            '正在扫描被控端已安装应用与图标…',
                            style: TextStyle(
                              fontSize: 13,
                              color: tokens.textSecondary,
                            ),
                          ),
                        ],
                      ),
                    )
                  : filtered.isEmpty
                  ? Center(
                      child: Padding(
                        padding: const EdgeInsets.symmetric(horizontal: 24),
                        child: Column(
                          mainAxisSize: MainAxisSize.min,
                          children: [
                            Icon(
                              LucideIcons.appWindow,
                              size: 30,
                              color: tokens.textMuted,
                            ),
                            const SizedBox(height: 10),
                            Text(
                              _loadError.isNotEmpty
                                  ? _loadError
                                  : '未找到匹配「$_query」的应用',
                              textAlign: TextAlign.center,
                              style: TextStyle(
                                fontSize: 13,
                                color: tokens.textSecondary,
                              ),
                            ),
                            const SizedBox(height: 12),
                            ShadButton.outline(
                              size: ShadButtonSize.sm,
                              onPressed: () =>
                                  setState(() => _manualMode = true),
                              child: const Text('手动添加应用'),
                            ),
                          ],
                        ),
                      ),
                    )
                  : ListView.separated(
                      itemCount: filtered.length,
                      separatorBuilder: (_, _) => const SizedBox(height: 8),
                      itemBuilder: (ctx, pos) {
                        final idx = filtered[pos];
                        final app = _apps[idx];
                        final alreadyAdded = widget.existingCommands.contains(
                          app.path.toLowerCase(),
                        );
                        final selected =
                            alreadyAdded || _selectedIndices.contains(idx);
                        final bytes = _iconBytes(app);
                        return GestureDetector(
                          behavior: HitTestBehavior.opaque,
                          onTap: alreadyAdded
                              ? null
                              : () {
                                  setState(() {
                                    if (!_selectedIndices.remove(idx)) {
                                      _selectedIndices.add(idx);
                                    }
                                  });
                                },
                          child: Container(
                            padding: const EdgeInsets.symmetric(
                              horizontal: 14,
                              vertical: 10,
                            ),
                            decoration: BoxDecoration(
                              color: selected && !alreadyAdded
                                  ? tokens.brandBlue.withValues(alpha: 0.06)
                                  : (isDark
                                        ? tokens.cardBg
                                        : const Color(0xFFFFFFFF)),
                              borderRadius: BorderRadius.circular(10),
                              border: Border.all(
                                color: selected && !alreadyAdded
                                    ? tokens.brandBlue.withValues(alpha: 0.45)
                                    : tokens.border,
                              ),
                            ),
                            child: Row(
                              children: [
                                Container(
                                  width: 17,
                                  height: 17,
                                  decoration: BoxDecoration(
                                    color: selected
                                        ? (alreadyAdded
                                              ? tokens.textMuted
                                              : tokens.brandBlue)
                                        : const Color(0x00000000),
                                    borderRadius: BorderRadius.circular(4),
                                    border: Border.all(
                                      color: selected
                                          ? (alreadyAdded
                                                ? tokens.textMuted
                                                : tokens.brandBlue)
                                          : tokens.border,
                                      width: 1.4,
                                    ),
                                  ),
                                  child: selected
                                      ? const Icon(
                                          LucideIcons.check,
                                          size: 12,
                                          color: Color(0xFFFFFFFF),
                                        )
                                      : null,
                                ),
                                const SizedBox(width: 12),
                                ClipRRect(
                                  borderRadius: BorderRadius.circular(7),
                                  child: bytes != null
                                      ? Image.memory(
                                          bytes,
                                          width: 36,
                                          height: 36,
                                          fit: BoxFit.contain,
                                          filterQuality: FilterQuality.medium,
                                          gaplessPlayback: true,
                                          errorBuilder: (_, _, _) =>
                                              _FallbackAppIcon(tokens: tokens),
                                        )
                                      : _FallbackAppIcon(tokens: tokens),
                                ),
                                const SizedBox(width: 12),
                                Expanded(
                                  child: Column(
                                    crossAxisAlignment:
                                        CrossAxisAlignment.start,
                                    children: [
                                      Text(
                                        app.name,
                                        maxLines: 1,
                                        overflow: TextOverflow.ellipsis,
                                        style: TextStyle(
                                          fontSize: 13.5,
                                          fontWeight: FontWeight.w500,
                                          color: alreadyAdded
                                              ? tokens.textMuted
                                              : tokens.textPrimary,
                                        ),
                                      ),
                                      if (app.path.isNotEmpty)
                                        Text(
                                          app.path,
                                          maxLines: 1,
                                          overflow: TextOverflow.ellipsis,
                                          style: TextStyle(
                                            fontSize: 11,
                                            color: tokens.textMuted,
                                          ),
                                        ),
                                    ],
                                  ),
                                ),
                                if (alreadyAdded)
                                  Text(
                                    '已添加',
                                    style: TextStyle(
                                      fontSize: 11.5,
                                      color: tokens.textMuted,
                                    ),
                                  ),
                              ],
                            ),
                          ),
                        );
                      },
                    ),
            ),

            const SizedBox(height: 14),
            Row(
              mainAxisAlignment: MainAxisAlignment.end,
              children: [
                ShadButton.outline(
                  size: ShadButtonSize.sm,
                  onPressed: () => Navigator.of(context).pop(),
                  child: const Text('取消'),
                ),
                const SizedBox(width: 8),
                ShadButton(
                  size: ShadButtonSize.sm,
                  onPressed: canSubmit ? _submit : null,
                  child: Text(
                    !_manualMode && _selectedIndices.isNotEmpty
                        ? '添加 (${_selectedIndices.length})'
                        : '添加',
                  ),
                ),
              ],
            ),
          ],
        );
    if (widget.embedded) return body;
    return ShadDialog(
      padding: const EdgeInsets.fromLTRB(22, 18, 22, 16),
      child: SizedBox(width: 520, height: 540, child: body),
    );
  }
}

class _FallbackAppIcon extends StatelessWidget {
  const _FallbackAppIcon({required this.tokens});

  final FarlinkTokens tokens;

  @override
  Widget build(BuildContext context) {
    return Container(
      width: 36,
      height: 36,
      decoration: BoxDecoration(
        color: tokens.softButtonBg,
        borderRadius: BorderRadius.circular(7),
      ),
      child: Icon(
        LucideIcons.appWindow,
        size: 18,
        color: tokens.brandBlue,
      ),
    );
  }
}
