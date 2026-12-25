import 'dart:async';
import 'dart:convert';
import 'dart:typed_data';

import 'package:flutter/foundation.dart' show TargetPlatform, defaultTargetPlatform;
import 'package:flutter/widgets.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/farlink_controller.dart';
import '../../core/farlink_models.dart';
import '../../theme/farlink_theme.dart';
import '../widgets/home_icon.dart';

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
  static const _title = '选择要添加的快速启动应用';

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

  Widget _macHeader(FarlinkTokens tokens) {
    const searchStyle = TextStyle(fontSize: 13, height: 1.3);
    const hitPadding = EdgeInsets.symmetric(vertical: 7);
    // Leave room for HomeDialogClose and the search focus ring.
    return Container(
      constraints: const BoxConstraints(minHeight: 62),
      padding: const EdgeInsets.fromLTRB(18, 12, 40, 12),
      child: LayoutBuilder(
        builder: (context, bounds) => Wrap(
          alignment: WrapAlignment.spaceBetween,
          runAlignment: WrapAlignment.center,
          crossAxisAlignment: WrapCrossAlignment.center,
          spacing: 10,
          runSpacing: 4,
          children: [
            Text(
              _title,
              style: TextStyle(
                fontSize: 16,
                letterSpacing: .7,
                fontWeight: FontWeight.w600,
                color: tokens.textPrimary,
              ),
            ),
            if (!_manualMode)
              SizedBox(
                width: (bounds.maxWidth - 216).clamp(112.0, 172.0).toDouble(),
                child: ShadInput(
                  controller: _searchCtrl,
                  autofocus: true,
                  placeholder: const Text('搜索'),
                  style: searchStyle.copyWith(color: tokens.textPrimary),
                  placeholderStyle: searchStyle.copyWith(
                    color: tokens.textMuted,
                  ),
                  padding: const EdgeInsets.symmetric(
                    horizontal: 10,
                    vertical: 2,
                  ),
                  gap: 6,
                  leading: HomeIcon(
                    HomeGlyph.search,
                    size: 14,
                    color: tokens.textMuted,
                  ),
                  decoration: ShadDecoration(
                    color: tokens.cardBg,
                    border: ShadBorder.all(
                      color: tokens.border,
                      width: 1,
                      radius: BorderRadius.circular(7),
                    ),
                    secondaryBorder: const ShadBorder(padding: hitPadding),
                    secondaryFocusedBorder: ShadBorder.all(
                      padding: hitPadding,
                      color: tokens.brandBlue.withValues(alpha: .5),
                      width: 3,
                      radius: BorderRadius.circular(9),
                      offset: 2,
                    ),
                  ),
                ),
              ),
          ],
        ),
      ),
    );
  }

  Widget _macFooter(
    FarlinkTokens tokens,
    bool isDark,
    String addLabel,
    bool canSubmit,
  ) {
    Widget button(String label, VoidCallback? onPressed, {bool primary = false}) {
      final enabled = onPressed != null;
      final filled = primary && enabled;
      final neutral = isDark
          ? tokens.softButtonHoverBg
          : const Color(0xFFECECEC);
      final labelColor = enabled || isDark
          ? tokens.textPrimary
          : tokens.textSecondary;
      return ShadButton.ghost(
        enabled: enabled,
        onPressed: onPressed,
        // The 24 pt face sits inside the original 36 pt hit target.
        height: 0,
        padding: const EdgeInsets.symmetric(vertical: 6),
        hoverBackgroundColor: tokens.textPrimary.withValues(alpha: .05),
        pressedBackgroundColor: tokens.textPrimary.withValues(alpha: .10),
        child: Container(
          constraints: const BoxConstraints(minWidth: 72, minHeight: 24),
          padding: const EdgeInsets.symmetric(horizontal: 12),
          decoration: BoxDecoration(
            color: filled ? tokens.brandBlue : neutral,
            borderRadius: BorderRadius.circular(6),
          ),
          child: Center(
            widthFactor: 1,
            heightFactor: 1,
            child: Text(
              label,
              style: TextStyle(
                fontSize: 13,
                height: 1.3,
                fontWeight: FontWeight.w500,
                color: filled ? tokens.onBrand : labelColor,
              ),
            ),
          ),
        ),
      );
    }

    return Container(
      padding: const EdgeInsets.symmetric(horizontal: 20, vertical: 11.5),
      decoration: BoxDecoration(
        border: Border(top: BorderSide(color: tokens.separator)),
      ),
      child: Wrap(
        alignment: WrapAlignment.end,
        spacing: 8,
        children: [
          button('取消', () => Navigator.of(context).pop()),
          button(addLabel, canSubmit ? _submit : null, primary: true),
        ],
      ),
    );
  }

  @override
  Widget build(BuildContext context) {
    final mac =
        !widget.embedded && defaultTargetPlatform == TargetPlatform.macOS;
    final tokens = FarlinkTokens.of(context);
    final isDark = ShadTheme.of(context).brightness == Brightness.dark;
    final filtered = _filteredIndices;
    final canSubmit = _manualMode
        ? _manualTitleCtrl.text.trim().isNotEmpty
        : _selectedIndices.isNotEmpty;
    final addLabel = !_manualMode && _selectedIndices.isNotEmpty
        ? '添加 (${_selectedIndices.length})'
        : '添加';

    Widget contentPanel(Widget child) {
      if (!mac) return child;
      // The app list already scrolls lazily. Only wrap the other states.
      if (_manualMode || _loading || filtered.isEmpty) {
        child = SingleChildScrollView(
          primary: false,
          padding: _manualMode ? const EdgeInsets.fromLTRB(4, 0, 4, 6) : null,
          child: child,
        );
        if (!_manualMode) child = Center(child: child);
      }
      return Padding(
        padding: EdgeInsets.symmetric(horizontal: _manualMode ? 14 : 18),
        child: child,
      );
    }

    final body = Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: [
          if (mac)
            _macHeader(tokens)
          else ...[
            Row(
              children: [
                if (!widget.embedded)
                  Expanded(
                    child: Text(
                      _title,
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
                              child: HomeIcon(
                                HomeGlyph.search,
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
                              child: HomeIcon(
                                HomeGlyph.search,
                                size: 14,
                                color: tokens.textMuted,
                              ),
                            ),
                          ),
                        ),
              ],
            ),
            const SizedBox(height: 12),
          ],

            // Subheader row: App count + Manual toggle + Refresh
            Row(
              children: [
                if (mac) const SizedBox(width: 18),
                Expanded(
                  child: Text(
                    _manualMode
                        ? '手动输入应用名称与路径或命令'
                        : _loading
                        ? '正在获取被控端已安装应用…'
                        : '共有 ${filtered.length} 个应用可添加',
                    maxLines: mac ? 2 : null,
                    overflow: mac ? TextOverflow.ellipsis : null,
                    style: TextStyle(
                      fontSize: mac ? 14 : 13.5,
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
                        HomeIcon(
                          HomeGlyph.refresh,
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
                if (mac) const SizedBox(width: 6),
              ],
            ),
            if (mac)
              Container(
                height: 1,
                margin: const EdgeInsets.only(top: 6),
                color: tokens.separator,
              )
            else
              const SizedBox(height: 10),

            // Main body
            Expanded(
              child: contentPanel(
                _manualMode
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
                          placeholder: Text(
                            '例如：原神、Steam、Visual Studio Code',
                            maxLines: mac ? 1 : null,
                            overflow: mac ? TextOverflow.ellipsis : null,
                          ),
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
                          placeholder: Text(
                            '例如：C:\\Program Files\\App\\app.exe 或 /Applications/App.app',
                            maxLines: mac ? 1 : null,
                            overflow: mac ? TextOverflow.ellipsis : null,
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
                          HomeIcon(
                            HomeGlyph.loading,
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
                            const HomeIcon(HomeGlyph.defaultApp, size: 30),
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
                      separatorBuilder: (_, _) => mac
                          ? Container(height: 1, color: tokens.separator)
                          : const SizedBox(height: 8),
                      itemBuilder: (ctx, pos) {
                        final idx = filtered[pos];
                        final app = _apps[idx];
                        final alreadyAdded = widget.existingCommands.contains(
                          app.path.toLowerCase(),
                        );
                        final selected =
                            alreadyAdded || _selectedIndices.contains(idx);
                        final bytes = _iconBytes(app);
                        const fallbackIcon = HomeIcon(
                          HomeGlyph.defaultApp,
                          size: 36,
                        );
                        final checkColor = alreadyAdded
                            ? (mac ? tokens.softButtonHoverBg : tokens.textMuted)
                            : tokens.brandBlue;
                        final row = GestureDetector(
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
                            padding: EdgeInsets.symmetric(
                              horizontal: mac ? 8 : 14,
                              vertical: mac ? 11 : 10,
                            ),
                            decoration: BoxDecoration(
                              color: selected && !alreadyAdded
                                  ? tokens.brandBlue.withValues(
                                      alpha: mac ? (isDark ? .20 : .09) : .06,
                                    )
                                  : (isDark
                                        ? tokens.cardBg
                                        : const Color(0xFFFFFFFF)),
                              borderRadius: mac
                                  ? BorderRadius.circular(7)
                                  : farlinkButtonRadius,
                              border: mac
                                  ? null
                                  : Border.all(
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
                                        ? checkColor
                                        : const Color(0x00000000),
                                    borderRadius: BorderRadius.circular(4),
                                    border: Border.all(
                                      color: selected
                                          ? checkColor
                                          : (mac ? tokens.textMuted : tokens.border),
                                      width: 1.4,
                                    ),
                                  ),
                                  child: selected
                                      ? HomeIcon(
                                          HomeGlyph.check,
                                          size: 12,
                                          color: mac
                                              ? (alreadyAdded
                                                    ? tokens.textSecondary
                                                    : tokens.onBrand)
                                              : const Color(0xFFFFFFFF),
                                        )
                                      : null,
                                ),
                                const SizedBox(width: 12),
                                ClipRRect(
                                  borderRadius: farlinkFieldRadius,
                                  child: bytes != null
                                      ? Image.memory(
                                          bytes,
                                          width: 36,
                                          height: 36,
                                          fit: BoxFit.contain,
                                          filterQuality: FilterQuality.medium,
                                          gaplessPlayback: true,
                                          errorBuilder: (_, _, _) =>
                                              fallbackIcon,
                                        )
                                      : fallbackIcon,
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
                                            color: mac && !alreadyAdded
                                                ? tokens.textSecondary
                                                : tokens.textMuted,
                                          ),
                                        ),
                                    ],
                                  ),
                                ),
                                if (mac && alreadyAdded)
                                  const SizedBox(width: 8),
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
                        if (!mac) return row;
                        return Semantics(
                          checked: selected,
                          enabled: !alreadyAdded,
                          child: MouseRegion(
                            cursor: alreadyAdded
                                ? SystemMouseCursors.basic
                                : SystemMouseCursors.click,
                            child: row,
                          ),
                        );
                      },
                    ),
              ),
            ),

          if (mac)
            _macFooter(tokens, isDark, addLabel, canSubmit)
          else ...[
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
                  child: Text(addLabel),
                ),
              ],
            ),
          ],
        ],
      );
    if (widget.embedded) return body;
    if (mac) {
      return Padding(
        padding: const EdgeInsets.all(12),
        child: ShadDialog(
          closeIcon: const HomeDialogClose(),
          closeIconPosition: const ShadPosition(top: 21, right: 10),
          padding: EdgeInsets.zero,
          radius: BorderRadius.circular(16),
          removeBorderRadiusWhenTiny: false,
          backgroundColor: isDark ? tokens.cardBg : tokens.workspaceBg,
          border: Border.all(color: tokens.border, width: .5),
          constraints: const BoxConstraints(maxWidth: 496, maxHeight: 600),
          scrollable: false,
          child: LayoutBuilder(
            builder: (context, bounds) {
              // Allow the entire panel to scroll in very short windows.
              final minHeight = 120 + 10 * MediaQuery.textScalerOf(context).scale(14);
              if (bounds.maxHeight >= minHeight) return body;
              return SingleChildScrollView(
                primary: false,
                child: SizedBox(height: minHeight, child: body),
              );
            },
          ),
        ),
      );
    }
    return ShadDialog(
      closeIcon: const HomeDialogClose(),
      padding: const EdgeInsets.fromLTRB(22, 18, 22, 16),
      child: SizedBox(width: 520, height: 540, child: body),
    );
  }
}
