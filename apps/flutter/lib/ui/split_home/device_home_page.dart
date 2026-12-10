import 'dart:io';
import 'dart:math' as math;

import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/farlink_controller.dart';
import '../../core/farlink_models.dart';
import '../../theme/farlink_theme.dart';

/// Device Home page faithfully matching `01-home.png` & `12-win-home.png`:
/// 1. Large rounded dark desktop preview card (`进入桌面 →` or offline Wake button)
/// 2. Flush integrated horizontal toolbar (`文件传输 | 观看模式 | 端口映射 | 远程开机 | ⊞`)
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
  });

  final DeviceEntry device;
  final VoidCallback onEnterDesktop;
  final VoidCallback onWatchMode;
  final VoidCallback onFileTransfer;
  final VoidCallback onPortForward;
  final VoidCallback onOpenMoreTools;
  final VoidCallback onAddQuickLaunch;

  @override
  Widget build(BuildContext context, WidgetRef ref) {
    final ctrl = ref.read(farlinkControllerProvider.notifier);
    final tokens = FarlinkTokens.of(context);
    final isOnline = device.online || device.connected;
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
              ClipRRect(
                borderRadius: BorderRadius.circular(10),
                child: Container(
                  decoration: BoxDecoration(
                    borderRadius: BorderRadius.circular(10),
                    border: Border.all(color: tokens.border),
                  ),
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
                                device.wakeMac.isNotEmpty
                            ? () => ctrl.wakeDevice(device.wakeMac)
                            : null,
                      ),
                      // Seamless integrated horizontal toolbar
                      Container(
                        height: 52,
                        decoration: BoxDecoration(
                          gradient: LinearGradient(
                            begin: Alignment.topCenter,
                            end: Alignment.bottomCenter,
                            colors: [
                              tokens.toolbarTopBg,
                              tokens.toolbarBottomBg,
                            ],
                          ),
                          border: Border(top: BorderSide(color: tokens.border)),
                        ),
                        child: Row(
                          children: [
                            Expanded(
                              child: _ToolbarSegmentButton(
                                icon: LucideIcons.folderSync,
                                label: '文件传输',
                                onTap: onFileTransfer,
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
                                icon: LucideIcons.cable,
                                label: '端口映射',
                                onTap: onPortForward,
                              ),
                            ),
                            _VerticalHairline(color: tokens.separator),
                            Expanded(
                              child: _ToolbarSegmentButton(
                                icon: LucideIcons.power,
                                label: '远程开机',
                                enabled: device.wakeMac.isNotEmpty,
                                onTap: () => ctrl.wakeDevice(device.wakeMac),
                              ),
                            ),
                            _VerticalHairline(color: tokens.separator),
                            SizedBox(
                              width: 56,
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
                        onLaunch: onEnterDesktop,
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
    final thumbFile = widget.device.thumbnailPath.isNotEmpty
        ? File(widget.device.thumbnailPath)
        : null;
    final hasThumb = thumbFile != null && thumbFile.existsSync();

    return MouseRegion(
      cursor: SystemMouseCursors.click,
      onEnter: (_) => setState(() => _hovered = true),
      onExit: (_) => setState(() => _hovered = false),
      child: GestureDetector(
        onTap: widget.isOnline
            ? widget.onEnterDesktop
            : (widget.onWake ?? widget.onEnterDesktop),
        child: Container(
          height: 248,
          width: double.infinity,
          color: const Color(0xFF0A0B0D),
          child: Stack(
            fit: StackFit.expand,
            children: [
              if (hasThumb)
                AnimatedScale(
                  scale: _hovered ? 1.015 : 1.0,
                  duration: const Duration(milliseconds: 180),
                  curve: Curves.easeOutCubic,
                  child: Opacity(
                    opacity: _hovered ? 0.58 : 0.72,
                    child: Image.file(
                      thumbFile,
                      fit: BoxFit.contain,
                      errorBuilder: (_, __, ___) => const SizedBox.shrink(),
                    ),
                  ),
                ),
              // Subtle bottom gradient vignette for crisp white CTA legibility
              DecoratedBox(
                decoration: BoxDecoration(
                  gradient: LinearGradient(
                    begin: Alignment.topCenter,
                    end: Alignment.bottomCenter,
                    colors: [
                      const Color(0x18000000),
                      _hovered
                          ? const Color(0x70000000)
                          : const Color(0x55000000),
                    ],
                  ),
                ),
              ),
              // Subtle device endpoint watermark top-left
              Positioned(
                left: 16,
                top: 14,
                child: Text(
                  widget.device.lan ? widget.device.endpoint : widget.device.id,
                  style: const TextStyle(
                    fontSize: 11.5,
                    color: Color(0x77FFFFFF),
                    fontFeatures: [FontFeature.tabularFigures()],
                  ),
                ),
              ),
              // Primary CTA (`进入桌面 →` when online; centered power button when offline)
              if (widget.isOnline)
                Align(
                  alignment: const Alignment(0, 0.58),
                  child: AnimatedOpacity(
                    duration: const Duration(milliseconds: 120),
                    opacity: _hovered ? 1.0 : 0.92,
                    child: const Row(
                      mainAxisSize: MainAxisSize.min,
                      children: [
                        Text(
                          '进入桌面',
                          style: TextStyle(
                            fontSize: 17,
                            fontWeight: FontWeight.w500,
                            color: Color(0xFFFFFFFF),
                            letterSpacing: 0.4,
                          ),
                        ),
                        SizedBox(width: 8),
                        Icon(
                          LucideIcons.arrowRight,
                          size: 17,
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
                        duration: const Duration(milliseconds: 140),
                        curve: Curves.easeOutCubic,
                        width: 52,
                        height: 52,
                        decoration: BoxDecoration(
                          shape: BoxShape.circle,
                          color: _hovered
                              ? const Color(0x42FFFFFF)
                              : const Color(0x28FFFFFF),
                          border: Border.all(
                            color: _hovered
                                ? const Color(0x66FFFFFF)
                                : const Color(0x44FFFFFF),
                          ),
                        ),
                        child: const Icon(
                          LucideIcons.power,
                          size: 22,
                          color: Color(0xFFFFFFFF),
                        ),
                      ),
                      const SizedBox(height: 10),
                      Text(
                        widget.onWake != null ? '远程开机' : '尝试连接',
                        style: const TextStyle(
                          fontSize: 13.5,
                          fontWeight: FontWeight.w500,
                          color: Color(0xDDFFFFFF),
                        ),
                      ),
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
              : const Color(0x00000000),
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
    return Container(width: 1, height: 20, color: color);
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
            radius: 10,
          ),
          child: SizedBox(
            height: widget.height,
            width: double.infinity,
            child: Center(
              child: Column(
                mainAxisSize: MainAxisSize.min,
                children: [
                  Container(
                    width: widget.compact ? 32 : 46,
                    height: widget.compact ? 32 : 46,
                    decoration: BoxDecoration(
                      shape: BoxShape.circle,
                      color: _hovered
                          ? tokens.softButtonHoverBg
                          : tokens.softButtonBg,
                    ),
                    child: Icon(
                      LucideIcons.plus,
                      size: widget.compact ? 16 : 20,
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
                  Icon(LucideIcons.appWindow, size: 16, color: tokens.tileBlue),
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
