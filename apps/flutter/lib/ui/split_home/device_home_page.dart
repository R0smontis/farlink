import 'dart:convert';
import 'dart:io';
import 'dart:math' as math;
import 'dart:typed_data';

import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/farlink_controller.dart';
import '../../core/farlink_models.dart';
import '../../theme/farlink_theme.dart';

/// Device Home page:
/// 1. Large rounded dark desktop preview card (`进入桌面 →` or offline Wake button)
/// 2. Flush integrated horizontal toolbar adapting to Online vs Offline state:
///    - Online: `关机 | 重启 | 观看模式 | 文件传输 | ⊞`
///    - Offline: `远程开机 | 文件传输(禁用) | 观看模式(禁用) | 端口映射(禁用) | ⊞`
/// 3. `快速启动` section with dashed rounded `+ 添加` tile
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
    final isOnline =
        device.online ||
        device.connected ||
        (device.lan && !device.presenceKnown);
    final quickItems =
        ref.watch(
          farlinkControllerProvider.select(
            (value) => value.quickLaunchByDevice[device.id],
          ),
        ) ??
        const [];

    return SingleChildScrollView(
      padding: const EdgeInsets.fromLTRB(38, 28, 38, 36),
      child: Center(
        child: ConstrainedBox(
          constraints: const BoxConstraints(maxWidth: 760),
          child: Column(
            crossAxisAlignment: CrossAxisAlignment.stretch,
            children: [
              // 1 + 2. Unified Preview Card + Seamless Bottom Toolbar
              DecoratedBox(
                decoration: BoxDecoration(
                  borderRadius: BorderRadius.circular(12),
                  border: Border.all(color: tokens.border),
                  boxShadow: isDark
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
                  borderRadius: BorderRadius.circular(11.5),
                  child: Column(
                    children: [
                      // Dark desktop preview canvas
                      _DesktopPreviewArea(
                        device: device,
                        isOnline: isOnline,
                        onEnterDesktop: onEnterDesktop,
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
                        height: 48,
                        decoration: BoxDecoration(
                          color: isDark
                              ? tokens.cardBg
                              : const Color(0xFFFFFFFF),
                          border: Border(
                            top: BorderSide(color: tokens.separator),
                          ),
                        ),
                        child: Row(
                          children: isOnline
                              ? [
                                  Expanded(
                                    child: _ToolbarSegmentButton(
                                      icon: LucideIcons.powerOff,
                                      label: '关机',
                                      enabled: onShutdown != null,
                                      onTap: onShutdown ?? () {},
                                    ),
                                  ),
                                  _VerticalHairline(color: tokens.separator),
                                  Expanded(
                                    child: _ToolbarSegmentButton(
                                      icon: LucideIcons.rotateCw,
                                      label: '重启',
                                      enabled: onReboot != null,
                                      onTap: onReboot ?? () {},
                                    ),
                                  ),
                                  _VerticalHairline(color: tokens.separator),
                                  Expanded(
                                    child: _ToolbarSegmentButton(
                                      icon: LucideIcons.monitorPlay,
                                      label: '观看模式',
                                      onTap: onWatchMode,
                                    ),
                                  ),
                                  _VerticalHairline(color: tokens.separator),
                                  Expanded(
                                    child: _ToolbarSegmentButton(
                                      icon: LucideIcons.folderSync,
                                      label: '文件传输',
                                      onTap: onFileTransfer,
                                    ),
                                  ),
                                  _VerticalHairline(color: tokens.separator),
                                  SizedBox(
                                    width: 52,
                                    child: _ToolbarSegmentButton(
                                      icon: LucideIcons.layoutGrid,
                                      onTap: onOpenMoreTools,
                                    ),
                                  ),
                                ]
                              : [
                                  Expanded(
                                    child: _ToolbarSegmentButton(
                                      icon: LucideIcons.power,
                                      label: '远程开机',
                                      enabled: ctrl.canWakeDevice(device),
                                      onTap: () => ctrl.wakeDevice(
                                        device.wakeMac,
                                        deviceId: device.id,
                                      ),
                                    ),
                                  ),
                                  _VerticalHairline(color: tokens.separator),
                                  Expanded(
                                    child: _ToolbarSegmentButton(
                                      icon: LucideIcons.folderSync,
                                      label: '文件传输',
                                      enabled: false,
                                      onTap: onFileTransfer,
                                    ),
                                  ),
                                  _VerticalHairline(color: tokens.separator),
                                  Expanded(
                                    child: _ToolbarSegmentButton(
                                      icon: LucideIcons.monitorPlay,
                                      label: '观看模式',
                                      enabled: false,
                                      onTap: onWatchMode,
                                    ),
                                  ),
                                  _VerticalHairline(color: tokens.separator),
                                  Expanded(
                                    child: _ToolbarSegmentButton(
                                      icon: LucideIcons.cable,
                                      label: '端口映射',
                                      enabled: false,
                                      onTap: onPortForward,
                                    ),
                                  ),
                                  _VerticalHairline(color: tokens.separator),
                                  SizedBox(
                                    width: 52,
                                    child: _ToolbarSegmentButton(
                                      icon: LucideIcons.layoutGrid,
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

              // 3. 快速启动 section (`01-home.png`)
              Text(
                '快速启动',
                style: TextStyle(
                  fontSize: 15,
                  fontWeight: FontWeight.w600,
                  color: tokens.textPrimary,
                ),
              ),
              const SizedBox(height: 14),
              if (quickItems.isEmpty)
                _DashedAddTile(height: 162, onTap: onAddQuickLaunch)
              else
                Wrap(
                  spacing: 12,
                  runSpacing: 12,
                  children: [
                    for (final item in quickItems)
                      _QuickLaunchTile(
                        item: item,
                        onLaunch: onLaunchQuickItem != null
                            ? () => onLaunchQuickItem!(item)
                            : onEnterDesktop,
                        onRemove: () =>
                            ctrl.removeQuickLaunch(device.id, item.id),
                      ),
                    SizedBox(
                      width: 148,
                      child: _DashedAddTile(
                        height: 92,
                        compact: true,
                        onTap: onAddQuickLaunch,
                      ),
                    ),
                  ],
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
    required this.device,
    required this.isOnline,
    required this.onEnterDesktop,
    required this.onWake,
  });

  final DeviceEntry device;
  final bool isOnline;
  final VoidCallback onEnterDesktop;
  final VoidCallback? onWake;

  @override
  State<_DesktopPreviewArea> createState() => _DesktopPreviewAreaState();
}

class _DesktopPreviewAreaState extends State<_DesktopPreviewArea> {
  bool _hovered = false;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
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
          height: 268,
          width: double.infinity,
          color: const Color(0xFF14161A),
          child: Stack(
            fit: StackFit.expand,
            children: [
              if (hasThumb)
                AnimatedScale(
                  scale: _hovered ? 1.015 : 1.0,
                  duration: const Duration(milliseconds: 160),
                  curve: Curves.easeOutCubic,
                  child: Opacity(
                    opacity: widget.isOnline
                        ? (_hovered ? 0.92 : 0.98)
                        : 0.45,
                    child: Image.file(
                      thumbFile,
                      fit: BoxFit.cover,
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
                  color: widget.isOnline ? null : const Color(0x44000000),
                ),
              ),
              if (endpointText.isNotEmpty)
                Positioned(
                  left: 14,
                  top: 12,
                  child: AnimatedOpacity(
                    duration: const Duration(milliseconds: 110),
                    opacity: _hovered ? 1.0 : 0.0,
                    child: Container(
                      padding: const EdgeInsets.symmetric(
                        horizontal: 8,
                        vertical: 3,
                      ),
                      decoration: BoxDecoration(
                        color: const Color(0x66000000),
                        borderRadius: BorderRadius.circular(6),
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
              if (widget.isOnline)
                Align(
                  alignment: const Alignment(0, 0.68),
                  child: AnimatedOpacity(
                    duration: const Duration(milliseconds: 110),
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
                        Icon(
                          LucideIcons.arrowRight,
                          size: 16,
                          color: Color(0xFFFFFFFF),
                        ),
                      ],
                    ),
                  ),
                )
              else
                Center(
                  child: Column(
                    mainAxisSize: MainAxisSize.min,
                    children: [
                      AnimatedContainer(
                        duration: const Duration(milliseconds: 130),
                        curve: Curves.easeOutCubic,
                        width: 54,
                        height: 54,
                        decoration: BoxDecoration(
                          shape: BoxShape.circle,
                          color: _hovered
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
                        child: Icon(
                          LucideIcons.power,
                          size: 22,
                          color: tokens.brandBlue,
                        ),
                      ),
                      if (widget.onWake != null) ...[
                        const SizedBox(height: 10),
                        const Text(
                          '远程开机',
                          style: TextStyle(
                            fontSize: 13,
                            fontWeight: FontWeight.w500,
                            color: Color(0xEEFFFFFF),
                          ),
                        ),
                      ],
                    ],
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

  final IconData icon;
  final String? label;
  final VoidCallback onTap;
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
    return MouseRegion(
      cursor: widget.enabled ? SystemMouseCursors.click : MouseCursor.defer,
      onEnter: (_) => setState(() => _hovered = true),
      onExit: (_) => setState(() => _hovered = false),
      child: GestureDetector(
        onTap: widget.enabled ? widget.onTap : null,
        child: AnimatedContainer(
          duration: const Duration(milliseconds: 110),
          height: double.infinity,
          color: _hovered && widget.enabled
              ? tokens.sidebarHoverBg.withValues(alpha: 0.65)
              : tokens.sidebarHoverBg.withValues(alpha: 0),
          child: Row(
            mainAxisAlignment: MainAxisAlignment.center,
            children: [
              Icon(widget.icon, size: 16, color: fg),
              if (widget.label != null) ...[
                const SizedBox(width: 7),
                Text(
                  widget.label!,
                  style: TextStyle(
                    fontSize: 13.5,
                    fontWeight: FontWeight.w400,
                    color: fg,
                  ),
                ),
              ],
            ],
          ),
        ),
      ),
    );
  }
}

class _VerticalHairline extends StatelessWidget {
  const _VerticalHairline({required this.color});
  final Color color;

  @override
  Widget build(BuildContext context) {
    return Container(width: 1, height: 16, color: color);
  }
}

class _DashedAddTile extends StatefulWidget {
  const _DashedAddTile({
    required this.height,
    required this.onTap,
    this.compact = false,
  });

  final double height;
  final VoidCallback onTap;
  final bool compact;

  @override
  State<_DashedAddTile> createState() => _DashedAddTileState();
}

class _DashedAddTileState extends State<_DashedAddTile> {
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
        child: CustomPaint(
          painter: _DashedRRectPainter(
            color: _hovered
                ? tokens.brandBlue.withValues(alpha: 0.5)
                : tokens.dashedBorder,
            radius: 12,
          ),
          child: SizedBox(
            height: widget.height,
            width: double.infinity,
            child: Center(
              child: Column(
                mainAxisSize: MainAxisSize.min,
                children: [
                  Container(
                    width: widget.compact ? 32 : 40,
                    height: widget.compact ? 32 : 40,
                    decoration: BoxDecoration(
                      shape: BoxShape.circle,
                      color: _hovered
                          ? tokens.softButtonHoverBg
                          : tokens.softButtonBg,
                    ),
                    child: Icon(
                      LucideIcons.plus,
                      size: widget.compact ? 16 : 18,
                      color: tokens.textSecondary,
                    ),
                  ),
                  SizedBox(height: widget.compact ? 6 : 10),
                  Text(
                    '添加',
                    style: TextStyle(
                      fontSize: widget.compact ? 12 : 13,
                      color: tokens.textPrimary,
                    ),
                  ),
                ],
              ),
            ),
          ),
        ),
      ),
    );
  }
}

class _QuickLaunchTile extends StatelessWidget {
  const _QuickLaunchTile({
    required this.item,
    required this.onLaunch,
    required this.onRemove,
  });

  final QuickLaunchItem item;
  final VoidCallback onLaunch;
  final VoidCallback onRemove;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    return GestureDetector(
      onTap: onLaunch,
      child: MouseRegion(
        cursor: SystemMouseCursors.click,
        child: Container(
          width: 148,
          height: 92,
          padding: const EdgeInsets.all(10),
          decoration: BoxDecoration(
            color: tokens.cardBg,
            borderRadius: BorderRadius.circular(10),
            border: Border.all(color: tokens.border),
          ),
          child: Column(
            crossAxisAlignment: CrossAxisAlignment.start,
            children: [
              Row(
                children: [
                  _QuickLaunchIcon(
                    iconBase64: item.iconBase64,
                    fallbackColor: tokens.tileBlue,
                  ),
                  const Spacer(),
                  GestureDetector(
                    onTap: onRemove,
                    child: Icon(
                      LucideIcons.x,
                      size: 13,
                      color: tokens.textMuted,
                    ),
                  ),
                ],
              ),
              const Spacer(),
              Text(
                item.title,
                overflow: TextOverflow.ellipsis,
                style: TextStyle(
                  fontSize: 13,
                  fontWeight: FontWeight.w500,
                  color: tokens.textPrimary,
                ),
              ),
              Text(
                item.command,
                overflow: TextOverflow.ellipsis,
                style: TextStyle(fontSize: 11, color: tokens.textMuted),
              ),
            ],
          ),
        ),
      ),
    );
  }
}

class _QuickLaunchIcon extends StatelessWidget {
  const _QuickLaunchIcon({
    required this.iconBase64,
    required this.fallbackColor,
  });

  final String iconBase64;
  final Color fallbackColor;

  @override
  Widget build(BuildContext context) {
    if (iconBase64.isNotEmpty) {
      try {
        final Uint8List bytes = base64Decode(iconBase64);
        return ClipRRect(
          borderRadius: BorderRadius.circular(5),
          child: Image.memory(
            bytes,
            width: 22,
            height: 22,
            fit: BoxFit.cover,
            errorBuilder: (_, _, _) =>
                Icon(LucideIcons.appWindow, size: 18, color: fallbackColor),
          ),
        );
      } catch (_) {}
    }
    return Icon(LucideIcons.appWindow, size: 18, color: fallbackColor);
  }
}

class _DashedRRectPainter extends CustomPainter {
  const _DashedRRectPainter({required this.color, required this.radius});

  final Color color;
  final double radius;

  @override
  void paint(Canvas canvas, Size size) {
    final paint = Paint()
      ..color = color
      ..strokeWidth = 1.2
      ..style = PaintingStyle.stroke;

    final rrect = RRect.fromRectAndRadius(
      Offset.zero & size,
      Radius.circular(radius),
    );
    final path = Path()..addRRect(rrect);
    const dashLen = 6.0;
    const gapLen = 4.5;

    for (final metric in path.computeMetrics()) {
      double dist = 0;
      while (dist < metric.length) {
        final next = math.min(dist + dashLen, metric.length);
        canvas.drawPath(metric.extractPath(dist, next), paint);
        dist += dashLen + gapLen;
      }
    }
  }

  @override
  bool shouldRepaint(_DashedRRectPainter oldDelegate) =>
      oldDelegate.color != color || oldDelegate.radius != radius;
}
