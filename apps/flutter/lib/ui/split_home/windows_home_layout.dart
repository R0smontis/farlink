import 'dart:math' as math;

import 'package:flutter/foundation.dart'
    show TargetPlatform, defaultTargetPlatform;
import 'package:flutter/gestures.dart' show kPrimaryButton;
import 'package:flutter/widgets.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../theme/farlink_theme.dart';
import '../widgets/home_icon.dart';
import '../widgets/windows_home_svg.dart';
import 'quick_launch_outline.dart';

/// Windows desktop dimensions are logical pixels. The window caption and
/// page heading are distinct strips, even when the workspace is scrolled.
abstract final class WindowsHome {
  static bool get enabled => defaultTargetPlatform == TargetPlatform.windows;

  static const sidebar = 240.0;
  static const caption = 48.0;
  static const heading = 76.0;
  static const maxContent = 760.0;
  static const rowGap = 4.0;
  static const cardRadius = BorderRadius.all(Radius.circular(4));

  static double gutter(double contentWidth) => math.max(
    contentWidth < 600 ? 22.0 : 40.0,
    (contentWidth - maxContent) / 2,
  );

  static Color chrome(FarlinkTokens tokens) =>
      tokens.sidebarBg == FarlinkTokens.light.sidebarBg
      ? const Color(0xFFF0F5F8)
      : tokens.sidebarBg;

  static Color workspace(FarlinkTokens tokens) =>
      tokens.workspaceBg == FarlinkTokens.light.workspaceBg
      ? const Color(0xFFF8FBFD)
      : tokens.workspaceBg;

  // The monochrome SVGs include their own opacity for each state.
  static Color ink(FarlinkTokens tokens) =>
      tokens.workspaceBg == FarlinkTokens.light.workspaceBg
      ? const Color(0xFF000000)
      : const Color(0xFFFFFFFF);

  static Color card(FarlinkTokens tokens) =>
      tokens.workspaceBg == FarlinkTokens.light.workspaceBg
      ? const Color(0xFFFFFFFF)
      : tokens.cardBg;
}

/// Observe the hit target without competing with its tap, double-click,
/// focus or scroll recognizers. Only primary presses change the artwork.
class WindowsHomeFeedback extends StatefulWidget {
  const WindowsHomeFeedback({super.key, required this.builder});

  final Widget Function(WidgetState? state) builder;

  @override
  State<WindowsHomeFeedback> createState() => _WindowsHomeFeedbackState();
}

class _WindowsHomeFeedbackState extends State<WindowsHomeFeedback> {
  bool _hovered = false;
  int? _pointer;

  void _release(PointerEvent event) {
    if (_pointer == event.pointer) setState(() => _pointer = null);
  }

  @override
  Widget build(BuildContext context) => MouseRegion(
    cursor: SystemMouseCursors.basic,
    onEnter: (_) => setState(() => _hovered = true),
    onExit: (_) => setState(() {
      _hovered = false;
      _pointer = null;
    }),
    child: Listener(
      behavior: HitTestBehavior.opaque,
      onPointerDown: (event) {
        if (event.buttons == kPrimaryButton) {
          setState(() => _pointer = event.pointer);
        }
      },
      onPointerUp: _release,
      onPointerCancel: _release,
      child: widget.builder(
        _pointer != null
            ? WidgetState.pressed
            : _hovered
            ? WidgetState.hovered
            : null,
      ),
    ),
  );
}

class WindowsQuickLaunchGrid extends StatelessWidget {
  const WindowsQuickLaunchGrid({
    super.key,
    required this.empty,
    required this.children,
  });

  static const tileWidth = 88.0;
  final bool empty;
  final List<Widget> children;

  @override
  Widget build(BuildContext context) {
    if (empty) {
      final tokens = FarlinkTokens.of(context);
      return CustomPaint(
        painter: QuickLaunchOutline(
          tokens.workspaceBg == FarlinkTokens.light.workspaceBg
              ? const Color(0xFFEBEEF0)
              : tokens.border,
          dash: 6,
          radius: 4,
        ),
        child: SizedBox(
          width: double.infinity,
          height: 170,
          child: Center(child: children.single),
        ),
      );
    }
    return LayoutBuilder(
      builder: (context, box) {
        final count = math.max(
          1,
          ((box.maxWidth + 28) / (tileWidth + 28)).floor(),
        );
        final spacing = count == 1
            ? 0.0
            : (box.maxWidth - tileWidth * count) / (count - 1);
        return Wrap(spacing: spacing, runSpacing: 22, children: children);
      },
    );
  }
}

/// The guide can be expanded or dismissed without navigating away from the
/// device list. It deliberately has no external links or account side effects.
class WindowsDeviceGuide extends StatefulWidget {
  const WindowsDeviceGuide({super.key, required this.onDismiss});
  final VoidCallback onDismiss;

  @override
  State<WindowsDeviceGuide> createState() => _WindowsDeviceGuideState();
}

class _WindowsDeviceGuideState extends State<WindowsDeviceGuide> {
  bool _expanded = false;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    return Container(
      constraints: const BoxConstraints(minHeight: 100),
      margin: const EdgeInsets.only(bottom: 12),
      padding: const EdgeInsets.fromLTRB(15, 11, 7, 9),
      decoration: BoxDecoration(
        color: WindowsHome.card(tokens),
        border: Border.all(color: tokens.border),
        borderRadius: WindowsHome.cardRadius,
      ),
      child: Row(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: [
          Padding(
            padding: const EdgeInsets.only(top: 3),
            child: WindowsHomeSvg(
              'add_device_tips',
              width: 16,
              height: 16,
              fallback: HomeIcon(
                HomeGlyph.detail,
                size: 16,
                color: tokens.brandBlue,
              ),
            ),
          ),
          const SizedBox(width: 8),
          Expanded(
            child: Column(
              crossAxisAlignment: CrossAxisAlignment.start,
              children: [
                Text(
                  '添加你的其他设备',
                  style: TextStyle(
                    fontSize: 14,
                    fontWeight: FontWeight.w600,
                    color: tokens.textPrimary,
                  ),
                ),
                const SizedBox(height: 3),
                Text(
                  _expanded
                      ? '在另一台设备安装 Farlink，确认两台设备使用相同的服务器，再登录同一账号。回到此页即可看到新设备。'
                      : '在另一台设备登录同一 Farlink 账号，即可在这里发起远控和文件传输。',
                  style: TextStyle(fontSize: 12, color: tokens.textSecondary),
                ),
                const SizedBox(height: 10),
                ShadButton.outline(
                  cursor: SystemMouseCursors.basic,
                  height: 26,
                  foregroundColor: tokens.textPrimary,
                  padding: const EdgeInsets.symmetric(horizontal: 12),
                  onPressed: () => setState(() => _expanded = !_expanded),
                  child: Text(
                    _expanded ? '收起说明' : '如何添加设备',
                    style: const TextStyle(fontSize: 13),
                  ),
                ),
              ],
            ),
          ),
          WindowsHomeFeedback(
            builder: (state) => ShadIconButton.ghost(
              cursor: SystemMouseCursors.basic,
              onPressed: widget.onDismiss,
              width: 32,
              height: 32,
              hoverBackgroundColor: const Color(0x00000000),
              pressedBackgroundColor: const Color(0x00000000),
              padding: EdgeInsets.zero,
              icon: HomeIcon(
                HomeGlyph.close,
                windowsAsset: 'add_dev_close_${WindowsHomeSvg.variant(state)}',
                size: 32,
                color: WindowsHome.ink(tokens),
                semanticLabel: '关闭添加设备提示',
              ),
            ),
          ),
        ],
      ),
    );
  }
}
