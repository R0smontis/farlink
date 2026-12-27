import 'dart:convert';
import 'dart:io';
import 'dart:typed_data';
import 'dart:ui' as ui show ImageFilter, TileMode;

import 'package:flutter/foundation.dart' show TargetPlatform, defaultTargetPlatform;
import 'package:flutter/gestures.dart' show kPrimaryButton;
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/farlink_controller.dart';
import '../../core/farlink_models.dart';
import '../../theme/farlink_theme.dart';
import '../widgets/home_icon.dart';
import 'device_sessions.dart';
import 'device_tools.dart';
import 'macos_quick_launch.dart';
import 'windows_home_layout.dart';

bool get _macPreview => defaultTargetPlatform == TargetPlatform.macOS;
bool get _compactPreview => _macPreview || WindowsHome.enabled;

/// Device Home page:
/// 1. Large rounded dark desktop preview card (`进入桌面 →` or offline Wake button)
/// 2. The desktop toolbar has independent orders for online and offline devices:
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
    this.onlineTools,
    this.offlineTools,
    this.onCopyEndpoint,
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
  final List<DeviceTool>? onlineTools;
  final List<DeviceTool>? offlineTools;
  final VoidCallback? onCopyEndpoint;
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
    final powerSupported = ref.watch(farlinkControllerProvider.select(
        (state) => DeviceTool.canPower(state.windowForDevice(device))));
    final isOnline =
        connected || device.online ||
        device.connected ||
        (device.lan && !device.presenceKnown);
    final preferred = isOnline ? onlineTools : offlineTools;
    final order = preferred ?? DeviceTool.defaults(isOnline);
    final actions = DeviceTool.actions(
      device: device, online: isOnline, powerSupported: powerSupported,
      canWake: ctrl.canWakeDevice(device),
      onShutdown: onShutdown, onReboot: onReboot, onWatch: onWatchMode,
      onFiles: onFileTransfer, onPorts: onPortForward,
      onWake: () => ctrl.wakeDevice(device.wakeMac, deviceId: device.id),
      onCopy: onCopyEndpoint,
    );
    final quickItems =
        ref.watch(
          farlinkControllerProvider.select(
            (value) => value.quickLaunchByDevice[device.id],
          ),
        ) ??
        const [];

    final radius = WindowsHome.enabled
        ? WindowsHome.cardRadius
        : _macPreview
        ? BorderRadius.circular(5)
        : farlinkPanelRadius;
    final line = _compactPreview && !isDark
        ? const Color(0xFFE4E4E4)
        : tokens.separator;
    final width = MediaQuery.sizeOf(context).width;
    final inset = WindowsHome.enabled
        ? WindowsHome.gutter(width - WindowsHome.sidebar)
        : width < 880
        ? 20.0
        : 40.0;
    return SingleChildScrollView(
      padding: WindowsHome.enabled
          ? EdgeInsets.fromLTRB(inset, 0, inset, 32)
          : _macPreview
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
                position: _compactPreview
                    ? DecorationPosition.foreground
                    : DecorationPosition.background,
                decoration: BoxDecoration(
                  borderRadius: radius,
                  border: Border.all(
                    color: _compactPreview ? line : tokens.border,
                  ),
                  boxShadow: isDark || _compactPreview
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
                        height: _compactPreview ? 52 : 48,
                        decoration: BoxDecoration(
                          color: isDark
                              ? tokens.cardBg
                              : const Color(0xFFFFFFFF),
                          gradient: _compactPreview && !isDark
                              ? const LinearGradient(
                                  begin: Alignment.topCenter,
                                  end: Alignment.bottomCenter,
                                  stops: [0, .52, .84, 1],
                                  colors: [
                                    Color(0xFFF7F7F7), Color(0xFFFCFCFC),
                                    Color(0xFFFEFEFE), Color(0xFFFFFFFF),
                                  ],
                                )
                              : null,
                          border: _compactPreview
                              ? null
                              : Border(top: BorderSide(color: line)),
                        ),
                        child: Row(
                          children: [
                            for (final tool in order.take(DeviceTool.visible)) ...[
                              Expanded(
                                child: _ToolbarSegmentButton(
                                  icon: tool.icon,
                                  label: tool.label,
                                  enabled: actions[tool] != null,
                                  onTap: actions[tool],
                                ),
                              ),
                              _VerticalHairline(color: line),
                            ],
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

              SizedBox(height: WindowsHome.enabled ? 16 : 30),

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
    final feedback = _compactPreview ? Duration.zero : farlinkButtonFeedback;
    final launchPreview =
        _compactPreview && widget.isOnline && !widget.connected;
    final image = hasThumb
        ? Image.file(
            thumbFile,
            key: ValueKey(
              '${widget.device.thumbnailPath}|${widget.device.thumbnailVersion}',
            ),
            fit: BoxFit.cover,
            gaplessPlayback: true,
            errorBuilder: (_, __, ___) => const SizedBox.shrink(),
          )
        : null;
    final endpointText = widget.device.lan
        ? widget.device.endpoint
        : widget.device.id;

    Widget layers(BuildContext _, double progress, Widget? wallpaper) => Stack(
      fit: StackFit.expand,
      children: [
        if (wallpaper != null)
          if (launchPreview)
            ClipRect(
              child: Transform.scale(
                scale: 1 + .045 * progress,
                child: ImageFiltered(
                  enabled: progress > 0,
                  imageFilter: ui.ImageFilter.blur(
                    sigmaX: 4.5 * progress,
                    sigmaY: 4.5 * progress,
                    tileMode: ui.TileMode.clamp,
                  ),
                  child: Opacity(opacity: .98, child: wallpaper),
                ),
              ),
            )
          else
            AnimatedScale(
              scale: !_compactPreview && _hovered ? 1.015 : 1.0,
              duration: feedback,
              curve: Curves.easeOutCubic,
              child: Opacity(
                opacity: widget.isOnline
                    ? (_hovered ? 0.92 : 0.98)
                    : (_compactPreview ? 0.92 : 0.45),
                child: wallpaper,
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
                      !launchPreview && _hovered
                          ? const Color(0x78000000)
                          : const Color(0x5E000000),
                    ],
                  )
                : null,
            color: widget.isOnline || (_compactPreview && hasThumb)
                ? null
                : const Color(0x44000000),
          ),
        ),
        if (!_compactPreview && endpointText.isNotEmpty)
          Positioned(
            left: 14,
            top: 12,
            child: AnimatedOpacity(
              duration: feedback,
              opacity: _hovered ? 1.0 : 0.0,
              child: Container(
                padding: const EdgeInsets.symmetric(horizontal: 8, vertical: 3),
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
            child: Column(
              mainAxisAlignment: MainAxisAlignment.center,
              children: [
                const HomeIcon(
                  HomeGlyph.controlled,
                  color: Color(0xFFFFFFFF),
                  size: 36,
                ),
                const SizedBox(height: 12),
                const Text(
                  '已建立远程连接',
                  style: TextStyle(
                    fontSize: 16,
                    fontWeight: FontWeight.w500,
                    color: Color(0xFFFFFFFF),
                  ),
                ),
                const SizedBox(height: 18),
                ShadButton(
                  onPressed: widget.onEnterDesktop,
                  child: const Text('显示远控窗口'),
                ),
              ],
            ),
          )
        else if (widget.isOnline)
          Align(
            alignment: Alignment(0, _compactPreview ? 0.77 : 0.68),
            child: AnimatedOpacity(
              duration: feedback,
              opacity: _compactPreview || _hovered ? 1.0 : 0.94,
              child: Transform.translate(
                offset: Offset(0, -10 * progress),
                child: Row(
                  mainAxisSize: MainAxisSize.min,
                  children: [
                    const Text(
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
                    // Keep the pair centered: 10 pt of extra space moves
                    // the label left and the arrow right by 5 pt each.
                    SizedBox(
                      width: _compactPreview ? 12 + 10 * progress : 8,
                    ),
                    HomeIcon(
                      HomeGlyph.enterDesktop,
                      width: _compactPreview ? 20 : 26,
                      size: _compactPreview ? 15 : 19.5,
                      color: const Color(0xFFFFFFFF),
                    ),
                  ],
                ),
              ),
            ),
          )
        else if (!_compactPreview || widget.onWake != null)
          Center(
            child: AnimatedContainer(
              duration: feedback,
              curve: Curves.easeOutCubic,
              width: WindowsHome.enabled ? 88 : 54,
              height: WindowsHome.enabled ? 88 : 54,
              alignment: Alignment.center,
              decoration: BoxDecoration(
                shape: BoxShape.circle,
                border: WindowsHome.enabled
                    ? Border.all(color: const Color(0x290C2870), width: 4)
                    : null,
                color: _hovered && widget.onWake != null
                    ? const Color(0xFFFFFFFF)
                    : WindowsHome.enabled
                    ? const Color(0xFFF5F6FF)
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
    );

    return MouseRegion(
      cursor: _compactPreview ? SystemMouseCursors.basic : SystemMouseCursors.click,
      onEnter: (_) => setState(() => _hovered = true),
      onExit: (_) => setState(() => _hovered = false),
      child: GestureDetector(
        onTap: widget.isOnline
            ? widget.onEnterDesktop
            : (widget.onWake ?? widget.onEnterDesktop),
        child: Container(
          key: WindowsHome.enabled
              ? const ValueKey('windows-desktop-preview')
              : null,
          height: _compactPreview ? 240 : 268,
          width: double.infinity,
          decoration: BoxDecoration(
            color: const Color(0xFF14161A),
            gradient: _compactPreview && !hasThumb
                ? const LinearGradient(
                    begin: Alignment.topLeft,
                    end: Alignment.bottomRight,
                    colors: [Color(0xFF6585AD), Color(0xFF233E62)],
                  )
                : null,
          ),
          child: launchPreview
              ? TweenAnimationBuilder<double>(
                  tween: Tween(begin: 0.0, end: _hovered ? 1.0 : 0.0),
                  duration: !MediaQuery.disableAnimationsOf(context)
                      ? const Duration(milliseconds: 200)
                      : Duration.zero,
                  curve: Curves.easeOutCubic,
                  builder: layers,
                  child: image,
                )
              : layers(context, 0, image),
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
  int? _pressedPointer;

  @override
  void didUpdateWidget(_ToolbarSegmentButton oldWidget) {
    super.didUpdateWidget(oldWidget);
    if (!widget.enabled || widget.icon != oldWidget.icon) _pressedPointer = null;
  }

  void _release(PointerEvent event) {
    if (_pressedPointer == event.pointer) setState(() => _pressedPointer = null);
  }

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    final mac = _macPreview;
    final dark = ShadTheme.of(context).brightness == Brightness.dark;
    final pressed = widget.enabled && _pressedPointer != null;
    final hover = widget.enabled && _hovered;
    final fg = _compactPreview && !dark
        ? !widget.enabled
              ? const Color(0xFFA6A6A6)
              : pressed
              ? const Color(0xFF181818)
              : const Color(0xFF262626)
        : widget.enabled
        ? tokens.textPrimary
        : tokens.textMuted;
    final label = Text(
      widget.label ?? '',
      maxLines: _compactPreview ? 1 : null,
      overflow: _compactPreview ? TextOverflow.ellipsis : null,
      style: TextStyle(
        fontSize: WindowsHome.enabled
            ? 14
            : mac
            ? 15
            : 13.5,
        height: _compactPreview ? 1.2 : null,
        fontWeight: FontWeight.w400,
        color: fg,
      ),
    );
    final contents = Row(
      mainAxisAlignment: MainAxisAlignment.center,
      children: [
        HomeIcon(
          widget.icon,
          size: 20,
          color: !widget.enabled
              ? fg
              : dark
              ? const Color(0xFFFFFFFF)
              : const Color(0xFF000000),
          semanticLabel: widget.label == null ? '更多工具' : null,
        ),
        if (widget.label != null) ...[
          SizedBox(width: _compactPreview ? 8 : 7),
          if (_compactPreview) Flexible(child: label) else label,
        ],
      ],
    );

    // Track the primary press immediately. Tap recognition can wait for a
    // scroll gesture to lose the arena, which is too late to paint a fast click.
    final activeFace = pressed
        ? const [Color(0xFFE1E0E0), Color(0xFFEAEAEA), Color(0xFFEFEFEF), Color(0xFFEFEFEF)]
        : const [Color(0xFFE9E8E8), Color(0xFFF2F2F2), Color(0xFFF7F7F7), Color(0xFFF7F7F7)];
    final button = MouseRegion(
      cursor: _compactPreview ? SystemMouseCursors.basic
          : widget.enabled ? SystemMouseCursors.click : MouseCursor.defer,
      onEnter: (_) => setState(() => _hovered = true),
      onExit: (_) => setState(() {
        _hovered = false;
        _pressedPointer = null;
      }),
      child: GestureDetector(
        behavior: HitTestBehavior.opaque,
        onTap: widget.enabled ? widget.onTap : null,
        onTapCancel: _compactPreview && widget.enabled ? () {
          if (_pressedPointer != null) setState(() => _pressedPointer = null);
        } : null,
        child: _compactPreview
            ? Listener(
                behavior: HitTestBehavior.opaque,
                onPointerDown: (event) {
                  if (widget.enabled && event.buttons == kPrimaryButton) {
                    setState(() => _pressedPointer = event.pointer);
                  }
                },
                onPointerUp: _release,
                onPointerCancel: _release,
                child: Container(
                  key: ValueKey('${mac ? 'mac' : 'windows'}-tool-${widget.icon.name}'),
                  height: double.infinity,
                  decoration: BoxDecoration(
                    color: dark && (pressed || hover)
                        ? Color(pressed ? 0x26FFFFFF : 0x14FFFFFF)
                        : null,
                    gradient: !dark && (pressed || hover)
                        ? LinearGradient(
                            begin: Alignment.topCenter,
                            end: Alignment.bottomCenter,
                            stops: const [0, .52, .84, 1],
                            colors: activeFace,
                          )
                        : null,
                  ),
                  child: contents,
                ),
              )
            : AnimatedContainer(
                duration: farlinkButtonFeedback,
                height: double.infinity,
                color: tokens.sidebarHoverBg.withValues(alpha: hover ? .65 : 0),
                child: contents,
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
    return Container(width: 1, height: _compactPreview ? 20 : 16, color: color);
  }
}

double get _quickLaunchTileWidth => WindowsHome.enabled
    ? WindowsQuickLaunchGrid.tileWidth
    : MacQuickLaunchGrid.enabled
    ? MacQuickLaunchGrid.tileWidth
    : 104;
const _quickLaunchIconSize = 64.0;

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
      if (!managing) _QuickLaunchTile(onTap: widget.onAdd),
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
                  fontSize: _compactPreview ? 14 : 15,
                  fontWeight: WindowsHome.enabled
                      ? FontWeight.w400
                      : FontWeight.w600,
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
        SizedBox(
          height: WindowsHome.enabled
              ? (widget.items.isEmpty ? 8 : 16)
              : mac && widget.items.isNotEmpty
              ? 22
              : 20,
        ),
        if (WindowsHome.enabled)
          WindowsQuickLaunchGrid(empty: widget.items.isEmpty, children: tiles)
        else if (mac)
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
    this.item,
    this.managing = false,
    required this.onTap,
  });

  final QuickLaunchItem? item;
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
    final item = widget.item;
    final hover = _hovered && !widget.managing;
    final face = Column(
      mainAxisSize: MainAxisSize.min,
      children: [
        if (item == null)
          SizedBox.square(
            dimension: _quickLaunchIconSize,
            child: Center(
              child: HomeIcon(
                HomeGlyph.addApp,
                size: 48,
                color: !_compactPreview && hover ? tokens.brandBlue : tokens.textPrimary,
              ),
            ),
          )
        else if (_compactPreview)
          _QuickLaunchIcon(iconBase64: item.iconBase64)
        else
          AnimatedScale(
            scale: hover ? 1.06 : 1,
            duration: farlinkButtonFeedback,
            child: _QuickLaunchIcon(iconBase64: item.iconBase64),
          ),
        SizedBox(height: _compactPreview ? 8 : 10),
        Text(
          item?.title ?? '添加',
          maxLines: 2,
          overflow: TextOverflow.ellipsis,
          textAlign: TextAlign.center,
          style: TextStyle(
            fontSize: 13,
            height: _compactPreview || item != null ? 1.25 : null,
            color: tokens.textPrimary,
          ),
        ),
      ],
    );
    return MouseRegion(
      cursor: _compactPreview ? SystemMouseCursors.basic : SystemMouseCursors.click,
      onEnter: (_) => setState(() => _hovered = true),
      onExit: (_) => setState(() => _hovered = false),
      child: GestureDetector(
        behavior: HitTestBehavior.opaque,
        onTap: widget.onTap,
        child: SizedBox(
          width: _quickLaunchTileWidth,
          child: Stack(
            alignment: Alignment.topCenter,
            clipBehavior: Clip.none,
            children: [
              if (_compactPreview)
                _QuickLaunchHover(hovered: hover, child: face)
              else
                face,
              if (widget.managing)
                Positioned(
                  top: -6,
                  right: (_quickLaunchTileWidth - _quickLaunchIconSize) / 2 - 6,
                  child: const HomeIcon(HomeGlyph.removeApp, size: 20),
                ),
            ],
          ),
        ),
      ),
    );
  }
}

/// Keep hit testing and grid spacing stable while the art and caption zoom
/// around the gap between them. The add tile shares the same pivot and curve.
class _QuickLaunchHover extends StatelessWidget {
  const _QuickLaunchHover({
    required this.hovered,
    required this.child,
  });

  final bool hovered;
  final Widget child;

  @override
  Widget build(BuildContext context) {
    final reduceMotion = MediaQuery.disableAnimationsOf(context);
    return AnimatedScale(
      scale: hovered && !reduceMotion ? 1.08 : 1,
      alignment: const Alignment(0, .25),
      duration: reduceMotion
          ? Duration.zero
          : const Duration(milliseconds: 160),
      curve: Curves.easeOutCubic,
      child: child,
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
