import 'dart:convert';
import 'dart:io';
import 'dart:typed_data';

import 'package:flutter/foundation.dart' show TargetPlatform, defaultTargetPlatform;
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/farlink_controller.dart';
import '../../core/farlink_models.dart';
import '../../theme/farlink_theme.dart';
import '../widgets/home_icon.dart';
import 'device_sessions.dart';
import 'macos_quick_launch.dart';

bool get _macPreview => defaultTargetPlatform == TargetPlatform.macOS;

/// Device Home page:
/// 1. Large rounded dark desktop preview card (`进入桌面 →` or offline Wake button)
/// 2. Flush integrated horizontal toolbar adapting to Online vs Offline state:
///    - Online: `关机 | 重启 | 观看模式 | 文件传输 | ⊞`
///    - Offline: `远程开机 | 文件传输(禁用) | 观看模式(禁用) | 端口映射(禁用) | ⊞`
/// 3. `快速启动` section: a grid of application icons ending in the `添加` tile
class DeviceHomePage extends ConsumerWidget {
  const DeviceHomePage({
    super.key,
    required this.device,
    required this.onEnterDesktop,
    required this.onWatchMode,
    required this.onFileTransfer,
    required this.onPortForward,
    required this.onOpenMoreTools,
    required this.onAddQuickLaunch,
    this.onShutdown,
    this.onReboot,
    this.onLaunchQuickItem,
  });

  final DeviceEntry device;
  final VoidCallback onEnterDesktop;
  final VoidCallback onWatchMode;
  final VoidCallback onFileTransfer;
  final VoidCallback onPortForward;
  final VoidCallback onOpenMoreTools;
  final VoidCallback onAddQuickLaunch;
  final VoidCallback? onShutdown;
  final VoidCallback? onReboot;
  final void Function(QuickLaunchItem item)? onLaunchQuickItem;

  @override
  Widget build(BuildContext context, WidgetRef ref) {
    final ctrl = ref.read(farlinkControllerProvider.notifier);
    final tokens = FarlinkTokens.of(context);
    final isDark = ShadTheme.of(context).brightness == Brightness.dark;
    final connected = ref.watch(farlinkControllerProvider.select(
        (s) => s.windowForDevice(device)?.isConnected == true));
    final powerSupported = ref.watch(farlinkControllerProvider.select((state) {
      final session = state.windowForDevice(device);
      return session == null || (session.isConnected && session.supportsPowerActions &&
          !session.watchOnly && !session.viewOnlyLocked);
    }));
    final isOnline =
        connected || device.online ||
        device.connected ||
        (device.lan && !device.presenceKnown);
    final quickItems =
        ref.watch(
          farlinkControllerProvider.select(
            (value) => value.quickLaunchByDevice[device.id],
          ),
        ) ??
        const [];

    final radius = _macPreview ? BorderRadius.circular(5) : farlinkPanelRadius;
    final line = _macPreview && !isDark ? const Color(0xFFE4E4E4) : tokens.separator;
    final inset = MediaQuery.sizeOf(context).width < 880 ? 20.0 : 40.0;
    return SingleChildScrollView(
      padding: _macPreview
          ? EdgeInsets.fromLTRB(inset, 30, inset, 34)
          : const EdgeInsets.fromLTRB(38, 28, 38, 36),
      child: Center(
        child: ConstrainedBox(
          constraints: const BoxConstraints(maxWidth: 760),
          child: Column(
            crossAxisAlignment: CrossAxisAlignment.stretch,
            children: [
              if (connected) DeviceSessions(device: device, key: ValueKey(device.id)),
              // 1 + 2. Unified Preview Card + Seamless Bottom Toolbar
              DecoratedBox(
                position: _macPreview ? DecorationPosition.foreground : DecorationPosition.background,
                decoration: BoxDecoration(
                  borderRadius: radius,
                  border: Border.all(color: _macPreview ? line : tokens.border),
                  boxShadow: isDark || _macPreview
                      ? null
                      : const [
                          BoxShadow(
                            color: Color(0x0D000000),
                            blurRadius: 16,
                            offset: Offset(0, 4),
                          ),
                        ],
                ),
                child: ClipRRect(
                  borderRadius: radius,
                  child: Column(
                    children: [
                      // Dark desktop preview canvas
                      _DesktopPreviewArea(
                        connected: connected,
                        device: device,
                        isOnline: isOnline,
                        onEnterDesktop: connected ? () => ctrl.showSessionWindow(device) : onEnterDesktop,
                        onWake:
                            device.presenceKnown &&
                                !isOnline &&
                                ctrl.canWakeDevice(device)
                            ? () => ctrl.wakeDevice(
                                  device.wakeMac,
                                  deviceId: device.id,
                                )
                            : null,
                      ),
                      // Seamless integrated horizontal toolbar
                      Container(
                        height: _macPreview ? 52 : 48,
                        decoration: BoxDecoration(
                          color: isDark
                              ? tokens.cardBg
                              : const Color(0xFFFFFFFF),
                          border: Border(
                            top: BorderSide(color: line),
                          ),
                        ),
                        child: Row(
                          children: isOnline
                              ? [
                                  Expanded(
                                    child: _ToolbarSegmentButton(
                                      icon: HomeGlyph.shutdown,
                                      label: '关机',
                                      enabled: powerSupported && onShutdown != null,
                                      onTap: onShutdown,
                                    ),
                                  ),
                                  _VerticalHairline(color: line),
                                  Expanded(
                                    child: _ToolbarSegmentButton(
                                      icon: HomeGlyph.reboot,
                                      label: '重启',
                                      enabled: powerSupported && onReboot != null,
                                      onTap: onReboot,
                                    ),
                                  ),
                                  _VerticalHairline(color: line),
                                  Expanded(
                                    child: _ToolbarSegmentButton(
                                      icon: HomeGlyph.viewMode,
                                      label: '观看模式',
                                      onTap: onWatchMode,
                                    ),
                                  ),
                                  _VerticalHairline(color: line),
                                  Expanded(
                                    child: _ToolbarSegmentButton(
                                      icon: HomeGlyph.fileTransfer,
                                      label: '文件传输',
                                      onTap: onFileTransfer,
                                    ),
                                  ),
                                  _VerticalHairline(color: line),
                                  SizedBox(
                                    width: 52,
                                    child: _ToolbarSegmentButton(
                                      icon: HomeGlyph.tools,
                                      onTap: onOpenMoreTools,
                                    ),
                                  ),
                                ]
                              : [
                                  Expanded(
                                    child: _ToolbarSegmentButton(
                                      icon: HomeGlyph.wake,
                                      label: '远程开机',
                                      enabled: ctrl.canWakeDevice(device),
                                      onTap: () => ctrl.wakeDevice(
                                        device.wakeMac,
                                        deviceId: device.id,
                                      ),
                                    ),
                                  ),
                                  _VerticalHairline(color: line),
                                  Expanded(
                                    child: _ToolbarSegmentButton(
                                      icon: HomeGlyph.fileTransfer,
                                      label: '文件传输',
                                      enabled: false,
                                      onTap: onFileTransfer,
                                    ),
                                  ),
                                  _VerticalHairline(color: line),
                                  Expanded(
                                    child: _ToolbarSegmentButton(
                                      icon: HomeGlyph.viewMode,
                                      label: '观看模式',
                                      enabled: false,
                                      onTap: onWatchMode,
                                    ),
                                  ),
                                  _VerticalHairline(color: line),
                                  Expanded(
                                    child: _ToolbarSegmentButton(
                                      icon: HomeGlyph.portMapping,
                                      label: '端口映射',
                                      enabled: false,
                                      onTap: onPortForward,
                                    ),
                                  ),
                                  _VerticalHairline(color: line),
                                  SizedBox(
                                    width: 52,
                                    child: _ToolbarSegmentButton(
                                      icon: HomeGlyph.tools,
                                      onTap: onOpenMoreTools,
                                    ),
                                  ),
                                ],
                        ),
                      ),
                    ],
                  ),
                ),
              ),

              const SizedBox(height: 30),

              // 3. 快速启动 section
              _QuickLaunchSection(
                items: quickItems,
                onLaunch: (item) => onLaunchQuickItem != null
                    ? onLaunchQuickItem!(item)
                    : onEnterDesktop(),
                onRemove: (item) => ctrl.removeQuickLaunch(device.id, item.id),
                onAdd: onAddQuickLaunch,
              ),
            ],
          ),
        ),
      ),
    );
  }
}

class _DesktopPreviewArea extends StatefulWidget {
  const _DesktopPreviewArea({
    required this.connected,
    required this.device,
    required this.isOnline,
    required this.onEnterDesktop,
    required this.onWake,
  });

  final DeviceEntry device;
  final bool isOnline;
  final bool connected;
  final VoidCallback onEnterDesktop;
  final VoidCallback? onWake;

  @override
  State<_DesktopPreviewArea> createState() => _DesktopPreviewAreaState();
}

class _DesktopPreviewAreaState extends State<_DesktopPreviewArea> {
  bool _hovered = false;
  String _lastEvictedThumbKey = '';

  void _evictIfThumbnailUpdated() {
    final path = widget.device.thumbnailPath;
    final ver = widget.device.thumbnailVersion;
    if (path.isEmpty) return;
    final key = '$path|$ver';
    if (_lastEvictedThumbKey.isNotEmpty && _lastEvictedThumbKey != key) {
      FileImage(File(path)).evict();
    }
    _lastEvictedThumbKey = key;
  }

  @override
  Widget build(BuildContext context) {
    _evictIfThumbnailUpdated();
    final thumbFile = widget.device.thumbnailPath.isNotEmpty
        ? File(widget.device.thumbnailPath)
        : null;
    final hasThumb = thumbFile != null && thumbFile.existsSync();
    final endpointText = widget.device.lan
        ? widget.device.endpoint
        : widget.device.id;

    return MouseRegion(
      cursor: SystemMouseCursors.click,
      onEnter: (_) => setState(() => _hovered = true),
      onExit: (_) => setState(() => _hovered = false),
      child: GestureDetector(
        onTap: widget.isOnline
            ? widget.onEnterDesktop
            : (widget.onWake ?? widget.onEnterDesktop),
        child: Container(
          height: _macPreview ? 240 : 268,
          width: double.infinity,
          decoration: BoxDecoration(
            color: const Color(0xFF14161A),
            gradient: _macPreview && !hasThumb
                ? const LinearGradient(
                    begin: Alignment.topLeft,
                    end: Alignment.bottomRight,
                    colors: [Color(0xFF6585AD), Color(0xFF233E62)],
                  )
                : null,
          ),
          child: Stack(
            fit: StackFit.expand,
            children: [
              if (hasThumb)
                AnimatedScale(
                  scale: _hovered ? 1.015 : 1.0,
                  duration: farlinkButtonFeedback,
                  curve: Curves.easeOutCubic,
                  child: Opacity(
                    opacity: widget.isOnline
                        ? (_hovered ? 0.92 : 0.98)
                        : (_macPreview ? 0.92 : 0.45),
                    child: Image.file(
                      thumbFile,
                      key: ValueKey(
                        '${widget.device.thumbnailPath}|${widget.device.thumbnailVersion}',
                      ),
                      fit: BoxFit.cover,
                      gaplessPlayback: true,
                      errorBuilder: (_, __, ___) => const SizedBox.shrink(),
                    ),
                  ),
                ),
              DecoratedBox(
                decoration: BoxDecoration(
                  gradient: widget.isOnline
                      ? LinearGradient(
                          begin: Alignment.topCenter,
                          end: Alignment.bottomCenter,
                          stops: const [0.0, 0.45, 1.0],
                          colors: [
                            const Color(0x00000000),
                            const Color(0x14000000),
                            _hovered
                                ? const Color(0x78000000)
                                : const Color(0x5E000000),
                          ],
                        )
                      : null,
                  color: widget.isOnline || (_macPreview && hasThumb)
                      ? null
                      : const Color(0x44000000),
                ),
              ),
              if (endpointText.isNotEmpty)
                Positioned(
                  left: 14,
                  top: 12,
                  child: AnimatedOpacity(
                    duration: farlinkButtonFeedback,
                    opacity: _hovered ? 1.0 : 0.0,
                    child: Container(
                      padding: const EdgeInsets.symmetric(
                        horizontal: 8,
                        vertical: 3,
                      ),
                      decoration: BoxDecoration(
                        color: const Color(0x66000000),
                        borderRadius: farlinkCompactButtonRadius,
                      ),
                      child: Text(
                        endpointText,
                        style: const TextStyle(
                          fontSize: 11,
                          color: Color(0xEEFFFFFF),
                          fontFeatures: [FontFeature.tabularFigures()],
                        ),
                      ),
                    ),
                  ),
                ),
              if (widget.connected)
                ColoredBox(
                  color: const Color(0x77000000),
                  child: Column(mainAxisAlignment: MainAxisAlignment.center, children: [
                    const HomeIcon(HomeGlyph.controlled, color: Color(0xFFFFFFFF), size: 36),
                    const SizedBox(height: 12),
                    const Text('已建立远程连接', style: TextStyle(
                        fontSize: 16, fontWeight: FontWeight.w500, color: Color(0xFFFFFFFF))),
                    const SizedBox(height: 18),
                    ShadButton(
                      onPressed: widget.onEnterDesktop,
                      child: const Text('显示远控窗口'),
                    ),
                  ]),
                )
              else if (widget.isOnline)
                Align(
                  alignment: Alignment(0, _macPreview ? 0.77 : 0.68),
                  child: AnimatedOpacity(
                    duration: farlinkButtonFeedback,
                    opacity: _hovered ? 1.0 : 0.94,
                    child: const Row(
                      mainAxisSize: MainAxisSize.min,
                      children: [
                        Text(
                          '进入桌面',
                          style: TextStyle(
                            fontSize: 16,
                            fontWeight: FontWeight.w500,
                            color: Color(0xFFFFFFFF),
                            letterSpacing: 0.4,
                            shadows: [
                              Shadow(
                                color: Color(0x66000000),
                                blurRadius: 8,
                                offset: Offset(0, 1),
                              ),
                            ],
                          ),
                        ),
                        SizedBox(width: 8),
                        HomeIcon(
                          HomeGlyph.enterDesktop,
                          width: 26,
                          size: 19.5,
                          color: Color(0xFFFFFFFF),
                        ),
                      ],
                    ),
                  ),
                )
              else if (!_macPreview || widget.onWake != null)
                Center(
                  child: AnimatedContainer(
                    duration: farlinkButtonFeedback,
                    curve: Curves.easeOutCubic,
                    width: 54,
                    height: 54,
                    alignment: Alignment.center,
                    decoration: BoxDecoration(
                      shape: BoxShape.circle,
                      color: _hovered && widget.onWake != null
                          ? const Color(0xFFFFFFFF)
                          : const Color(0xF2FFFFFF),
                      boxShadow: const [
                        BoxShadow(
                          color: Color(0x28000000),
                          blurRadius: 12,
                          offset: Offset(0, 3),
                        ),
                      ],
                    ),
                    child: const HomeIcon(
                      HomeGlyph.restartPreview,
                      size: 28,
                      width: 27,
                      semanticLabel: '远程开机',
                    ),
                  ),
                ),
            ],
          ),
        ),
      ),
    );
  }
}

class _ToolbarSegmentButton extends StatefulWidget {
  const _ToolbarSegmentButton({
    required this.icon,
    required this.onTap,
    this.label,
    this.enabled = true,
  });

  final HomeGlyph icon;
  final String? label;
  final VoidCallback? onTap;
  final bool enabled;

  @override
  State<_ToolbarSegmentButton> createState() => _ToolbarSegmentButtonState();
}

class _ToolbarSegmentButtonState extends State<_ToolbarSegmentButton> {
  bool _hovered = false;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    final fg = widget.enabled ? tokens.textPrimary : tokens.textMuted;
    final label = Text(
      widget.label ?? '',
      maxLines: _macPreview ? 1 : null,
      overflow: _macPreview ? TextOverflow.ellipsis : null,
      style: TextStyle(
        fontSize: _macPreview ? 14 : 13.5,
        fontWeight: FontWeight.w400,
        color: fg,
      ),
    );
    final button = MouseRegion(
      cursor: widget.enabled ? SystemMouseCursors.click : MouseCursor.defer,
      onEnter: (_) => setState(() => _hovered = true),
      onExit: (_) => setState(() => _hovered = false),
      child: GestureDetector(
        onTap: widget.enabled ? widget.onTap : null,
        child: AnimatedContainer(
          duration: farlinkButtonFeedback,
          height: double.infinity,
          color: _hovered && widget.enabled
              ? tokens.sidebarHoverBg.withValues(alpha: 0.65)
              : tokens.sidebarHoverBg.withValues(alpha: 0),
          child: Row(
            mainAxisAlignment: MainAxisAlignment.center,
            children: [
              HomeIcon(
                widget.icon,
                size: 20,
                color: widget.enabled
                    ? (ShadTheme.of(context).brightness == Brightness.dark
                          ? const Color(0xFFFFFFFF)
                          : const Color(0xFF000000))
                    : fg,
                semanticLabel: widget.label == null ? '更多工具' : null,
              ),
              if (widget.label != null) ...[
                SizedBox(width: _macPreview ? 9 : 7),
                if (_macPreview) Flexible(child: label) else label,
              ],
            ],
          ),
        ),
      ),
    );
    if (widget.enabled) return button;
    return ShadTooltip(
      builder: (_) => Text('当前设备或会话不支持${widget.label ?? '该操作'}'),
      child: button,
    );
  }
}

class _VerticalHairline extends StatelessWidget {
  const _VerticalHairline({required this.color});
  final Color color;

  @override
  Widget build(BuildContext context) {
    return Container(width: 1, height: _macPreview ? 20 : 16, color: color);
  }
}

double get _quickLaunchTileWidth =>
    MacQuickLaunchGrid.enabled ? MacQuickLaunchGrid.tileWidth : 104;
double get _quickLaunchIconSize =>
    MacQuickLaunchGrid.enabled ? MacQuickLaunchGrid.iconSize : 64;

/// The applications added for this device as a grid of icons. The last tile
/// adds one, and 应用管理 turns each icon into a remove button.
class _QuickLaunchSection extends StatefulWidget {
  const _QuickLaunchSection({
    required this.items,
    required this.onLaunch,
    required this.onRemove,
    required this.onAdd,
  });

  final List<QuickLaunchItem> items;
  final ValueChanged<QuickLaunchItem> onLaunch;
  final ValueChanged<QuickLaunchItem> onRemove;
  final VoidCallback onAdd;

  @override
  State<_QuickLaunchSection> createState() => _QuickLaunchSectionState();
}

class _QuickLaunchSectionState extends State<_QuickLaunchSection> {
  bool _managing = false;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    final managing = _managing && widget.items.isNotEmpty;
    final mac = MacQuickLaunchGrid.enabled;
    final tiles = <Widget>[
      for (final item in widget.items)
        _QuickLaunchTile(
          key: ValueKey(item.id),
          item: item,
          managing: managing,
          onTap: () => managing ? widget.onRemove(item) : widget.onLaunch(item),
        ),
      if (!managing) _QuickLaunchAddTile(onTap: widget.onAdd),
    ];
    return Column(
      crossAxisAlignment: CrossAxisAlignment.start,
      children: [
        Row(
          children: [
            Expanded(
              child: Text(
                '快速启动',
                style: TextStyle(
                  fontSize: mac ? 14 : 15,
                  fontWeight: FontWeight.w600,
                  color: tokens.textPrimary,
                ),
              ),
            ),
            if (widget.items.isNotEmpty)
              GestureDetector(
                behavior: HitTestBehavior.opaque,
                onTap: () => setState(() => _managing = !managing),
                child: MouseRegion(
                  cursor: SystemMouseCursors.click,
                  child: Row(
                    mainAxisSize: MainAxisSize.min,
                    children: [
                      HomeIcon(
                        managing ? HomeGlyph.check : HomeGlyph.manageApps,
                        size: 16,
                        color: tokens.brandBlue,
                      ),
                      SizedBox(width: mac ? 2 : 5),
                      Text(
                        managing ? '完成' : '应用管理',
                        style: TextStyle(
                          fontSize: mac ? 12 : 13,
                          color: tokens.brandBlue,
                        ),
                      ),
                    ],
                  ),
                ),
              ),
          ],
        ),
        SizedBox(height: mac && widget.items.isNotEmpty ? 22 : 20),
        if (mac)
          MacQuickLaunchGrid(
            empty: widget.items.isEmpty,
            borderColor: tokens.border,
            children: tiles,
          )
        else
          Wrap(spacing: 22, runSpacing: 22, children: tiles),
      ],
    );
  }
}

class _QuickLaunchTile extends StatefulWidget {
  const _QuickLaunchTile({
    super.key,
    required this.item,
    required this.managing,
    required this.onTap,
  });

  final QuickLaunchItem item;
  final bool managing;
  final VoidCallback onTap;

  @override
  State<_QuickLaunchTile> createState() => _QuickLaunchTileState();
}

class _QuickLaunchTileState extends State<_QuickLaunchTile> {
  bool _hovered = false;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    return MouseRegion(
      cursor: SystemMouseCursors.click,
      onEnter: (_) => setState(() => _hovered = true),
      onExit: (_) => setState(() => _hovered = false),
      child: GestureDetector(
        behavior: HitTestBehavior.opaque,
        onTap: widget.onTap,
        child: SizedBox(
          width: _quickLaunchTileWidth,
          child: Column(
            mainAxisSize: MainAxisSize.min,
            children: [
              Stack(
                clipBehavior: Clip.none,
                children: [
                  AnimatedScale(
                    scale: _hovered && !widget.managing ? 1.06 : 1,
                    duration: farlinkButtonFeedback,
                    child: _QuickLaunchIcon(iconBase64: widget.item.iconBase64),
                  ),
                  if (widget.managing)
                    const Positioned(
                      top: -6,
                      right: -6,
                      child: HomeIcon(HomeGlyph.removeApp, size: 20),
                    ),
                ],
              ),
              SizedBox(height: MacQuickLaunchGrid.enabled ? 8 : 10),
              Text(
                widget.item.title,
                maxLines: 2,
                overflow: TextOverflow.ellipsis,
                textAlign: TextAlign.center,
                style: TextStyle(
                  fontSize: 13,
                  height: 1.25,
                  color: tokens.textPrimary,
                ),
              ),
            ],
          ),
        ),
      ),
    );
  }
}

class _QuickLaunchIcon extends StatefulWidget {
  const _QuickLaunchIcon({required this.iconBase64});

  final String iconBase64;

  @override
  State<_QuickLaunchIcon> createState() => _QuickLaunchIconState();
}

class _QuickLaunchIconState extends State<_QuickLaunchIcon> {
  Uint8List? _bytes;

  @override
  void initState() {
    super.initState();
    _decode();
  }

  @override
  void didUpdateWidget(_QuickLaunchIcon oldWidget) {
    super.didUpdateWidget(oldWidget);
    if (oldWidget.iconBase64 != widget.iconBase64) _decode();
  }

  void _decode() {
    _bytes = null;
    if (widget.iconBase64.isEmpty) return;
    try {
      _bytes = base64Decode(widget.iconBase64);
    } on FormatException {
      // A damaged saved icon falls back to the generic one.
    }
  }

  @override
  Widget build(BuildContext context) {
    final fallback = HomeIcon(HomeGlyph.defaultApp, size: _quickLaunchIconSize);
    final bytes = _bytes;
    if (bytes == null) return fallback;
    return Image.memory(
      bytes,
      width: _quickLaunchIconSize,
      height: _quickLaunchIconSize,
      fit: BoxFit.contain,
      filterQuality: FilterQuality.medium,
      gaplessPlayback: true,
      errorBuilder: (_, _, _) => fallback,
    );
  }
}

class _QuickLaunchAddTile extends StatefulWidget {
  const _QuickLaunchAddTile({required this.onTap});

  final VoidCallback onTap;

  @override
  State<_QuickLaunchAddTile> createState() => _QuickLaunchAddTileState();
}

class _QuickLaunchAddTileState extends State<_QuickLaunchAddTile> {
  bool _hovered = false;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    return MouseRegion(
      cursor: SystemMouseCursors.click,
      onEnter: (_) => setState(() => _hovered = true),
      onExit: (_) => setState(() => _hovered = false),
      child: GestureDetector(
        behavior: HitTestBehavior.opaque,
        onTap: widget.onTap,
        child: SizedBox(
          width: _quickLaunchTileWidth,
          child: Column(
            mainAxisSize: MainAxisSize.min,
            children: [
              // The artwork includes its own circle. Keep the full tile tappable.
              SizedBox.square(
                dimension: _quickLaunchIconSize,
                child: Center(
                  child: HomeIcon(
                    HomeGlyph.addApp,
                    size: 48,
                    color: _hovered ? tokens.brandBlue : tokens.textPrimary,
                  ),
                ),
              ),
              SizedBox(height: MacQuickLaunchGrid.enabled ? 8 : 10),
              Text(
                '添加',
                style: TextStyle(fontSize: 13, color: tokens.textPrimary),
              ),
            ],
          ),
        ),
      ),
    );
  }
}
