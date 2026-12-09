import 'dart:ui';

import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/farlink_controller.dart';
import '../../core/session_safety_capabilities.dart';
import '../../theme/farlink_theme.dart';

/// ⑩ 安全状态浮层 (`Control.StateDetailView` / `24-cc-safety-status.png` in 05-界面结构.md).
class SessionSafetyPopover extends ConsumerStatefulWidget {
  const SessionSafetyPopover({
    super.key,
    required this.anchor,
    required this.onClose,
  });

  final Rect anchor;
  final VoidCallback onClose;

  @override
  ConsumerState<SessionSafetyPopover> createState() =>
      _SessionSafetyPopoverState();
}

class _SessionSafetyPopoverState extends ConsumerState<SessionSafetyPopover> {
  final _focusNode = FocusNode();
  final _privacyPopoverCtrl = ShadPopoverController();

  @override
  void initState() {
    super.initState();
    WidgetsBinding.instance.addPostFrameCallback((_) {
      if (mounted) _focusNode.requestFocus();
    });
  }

  @override
  void dispose() {
    _privacyPopoverCtrl.dispose();
    _focusNode.dispose();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) {
    final state = ref.watch(farlinkControllerProvider);
    final session = state.activeSession;
    if (session == null) return const SizedBox.shrink();
    final ctrl = ref.read(farlinkControllerProvider.notifier);
    final tokens = FarlinkTokens.of(context);
    final isDark = ShadTheme.of(context).brightness == Brightness.dark;
    final coreLoaded = state.snapshot.coreLoaded;
    final desktopCoreLoaded = coreLoaded && !state.mobileViewer;
    final canPrivacy = session.canRequestPrivacy(coreLoaded: coreLoaded);
    final canHostMute = session.canRequestHostMute(
      desktopCoreLoaded: desktopCoreLoaded,
    );
    final hasHostMuteChannel = session.hasHostMuteRequestChannel(
      desktopCoreLoaded: desktopCoreLoaded,
    );
    final hasPrivacyReport = session.hasPrivacyReport(coreLoaded: coreLoaded);
    final privacyReportedActive = session.reportsPrivacyActive(
      coreLoaded: coreLoaded,
    );

    final badgeBg = privacyReportedActive
        ? (isDark ? const Color(0xFF133322) : const Color(0xFFECFDF5))
        : (isDark ? const Color(0xFF3A2812) : const Color(0xFFFFF4E6));
    final badgeBorder = privacyReportedActive
        ? (isDark ? const Color(0xFF235C3E) : const Color(0xFFA7F3D0))
        : (isDark ? const Color(0xFF6B471C) : const Color(0xFFF5D0A9));
    final badgeFg = privacyReportedActive
        ? (isDark ? const Color(0xFF4ADE80) : const Color(0xFF15803D))
        : (isDark ? const Color(0xFFFBBF24) : const Color(0xFFD97706));

    return LayoutBuilder(
      builder: (context, constraints) {
        const cardWidth = 312.0;
        const margin = 8.0;
        final left = (widget.anchor.center.dx - cardWidth / 2).clamp(
          margin,
          (constraints.maxWidth - cardWidth - margin).clamp(
            margin,
            double.infinity,
          ),
        );
        final top = (widget.anchor.bottom + 6).clamp(
          margin,
          (constraints.maxHeight - 240).clamp(margin, double.infinity),
        );

        return Focus(
          focusNode: _focusNode,
          onKeyEvent: (_, event) {
            if (event is KeyDownEvent &&
                event.logicalKey == LogicalKeyboardKey.escape) {
              widget.onClose();
              return KeyEventResult.handled;
            }
            return KeyEventResult.ignored;
          },
          child: Stack(
            children: [
              Positioned.fill(
                child: GestureDetector(
                  behavior: HitTestBehavior.opaque,
                  onTap: widget.onClose,
                  excludeFromSemantics: true,
                ),
              ),
              Positioned(
                left: left,
                top: top,
                width: cardWidth,
                child: ClipRRect(
                  borderRadius: BorderRadius.circular(12),
                  child: BackdropFilter(
                    filter: ImageFilter.blur(sigmaX: 20, sigmaY: 20),
                    child: Container(
                      decoration: BoxDecoration(
                        color: isDark
                            ? const Color(0xEC20232A)
                            : const Color(0xF6FFFFFF),
                        borderRadius: BorderRadius.circular(12),
                        border: Border.all(
                          color: isDark
                              ? const Color(0x28FFFFFF)
                              : tokens.border,
                        ),
                        boxShadow: const [
                          BoxShadow(
                            color: Color(0x2E000000),
                            blurRadius: 24,
                            offset: Offset(0, 10),
                          ),
                        ],
                      ),
                      child: Column(
                        mainAxisSize: MainAxisSize.min,
                        crossAxisAlignment: CrossAxisAlignment.stretch,
                        children: [
                          Padding(
                            padding: const EdgeInsets.fromLTRB(16, 14, 14, 12),
                            child: Row(
                              children: [
                                Text(
                                  '安全状态',
                                  style: TextStyle(
                                    fontSize: 15,
                                    fontWeight: FontWeight.w600,
                                    color: tokens.textPrimary,
                                  ),
                                ),
                                const Spacer(),
                                Container(
                                  padding: const EdgeInsets.symmetric(
                                    horizontal: 9,
                                    vertical: 4,
                                  ),
                                  decoration: BoxDecoration(
                                    color: badgeBg,
                                    borderRadius: BorderRadius.circular(14),
                                    border: Border.all(color: badgeBorder),
                                  ),
                                  child: Row(
                                    mainAxisSize: MainAxisSize.min,
                                    children: [
                                      Icon(
                                        privacyReportedActive
                                            ? LucideIcons.shieldCheck
                                            : LucideIcons.shieldAlert,
                                        size: 13,
                                        color: badgeFg,
                                      ),
                                      const SizedBox(width: 4),
                                      Text(
                                        privacyReportedActive
                                            ? '已报告防窥'
                                            : '防窥未确认',
                                        style: TextStyle(
                                          fontSize: 11.5,
                                          fontWeight: FontWeight.w500,
                                          color: badgeFg,
                                        ),
                                      ),
                                    ],
                                  ),
                                ),
                              ],
                            ),
                          ),
                          Container(height: 1, color: tokens.separator),
                          _SafetyRow(
                            icon: LucideIcons.eyeOff,
                            title: '防窥模式',
                            subtitle: privacyReportedActive
                                ? '被控端报告防窥已开启'
                                : hasPrivacyReport
                                ? '被控端未报告防窥开启'
                                : '未收到可用的防窥状态',
                            trailing: ShadPopover(
                              controller: _privacyPopoverCtrl,
                              anchor: const ShadAnchorAuto(
                                offset: Offset(0, 4),
                              ),
                              popover: (_) => Container(
                                width: 120,
                                padding: const EdgeInsets.symmetric(
                                  vertical: 4,
                                ),
                                decoration: BoxDecoration(
                                  color: tokens.workspaceBg,
                                  borderRadius: BorderRadius.circular(8),
                                  border: Border.all(color: tokens.border),
                                  boxShadow: const [
                                    BoxShadow(
                                      color: Color(0x22000000),
                                      blurRadius: 12,
                                      offset: Offset(0, 4),
                                    ),
                                  ],
                                ),
                                child: Column(
                                  mainAxisSize: MainAxisSize.min,
                                  children: [
                                    _DropdownItem(
                                      label: '不启用',
                                      selected:
                                          hasPrivacyReport &&
                                          !privacyReportedActive,
                                      onTap: () {
                                        _privacyPopoverCtrl.hide();
                                        if (canPrivacy) {
                                          ctrl.setPrivacyScreen(false);
                                        } else {
                                          ctrl.emitToast(
                                            '当前会话不支持切换防窥模式',
                                            isError: true,
                                          );
                                        }
                                      },
                                    ),
                                    _DropdownItem(
                                      label: '已开启',
                                      selected: privacyReportedActive,
                                      onTap: () {
                                        _privacyPopoverCtrl.hide();
                                        if (canPrivacy) {
                                          ctrl.setPrivacyScreen(true);
                                        } else {
                                          ctrl.emitToast(
                                            '当前会话不支持切换防窥模式',
                                            isError: true,
                                          );
                                        }
                                      },
                                    ),
                                  ],
                                ),
                              ),
                              child: GestureDetector(
                                onTap: canPrivacy
                                    ? _privacyPopoverCtrl.toggle
                                    : null,
                                child: MouseRegion(
                                  cursor: canPrivacy
                                      ? SystemMouseCursors.click
                                      : SystemMouseCursors.basic,
                                  child: Padding(
                                    padding: const EdgeInsets.symmetric(
                                      horizontal: 4,
                                      vertical: 4,
                                    ),
                                    child: Row(
                                      mainAxisSize: MainAxisSize.min,
                                      children: [
                                        Text(
                                          privacyReportedActive
                                              ? '已报告开启'
                                              : hasPrivacyReport
                                              ? '未开启'
                                              : '不可用',
                                          style: TextStyle(
                                            fontSize: 13,
                                            color: canPrivacy
                                                ? tokens.textPrimary
                                                : tokens.textMuted,
                                          ),
                                        ),
                                        if (canPrivacy) ...[
                                          const SizedBox(width: 4),
                                          Icon(
                                            LucideIcons.chevronsUpDown,
                                            size: 13,
                                            color: tokens.textMuted,
                                          ),
                                        ],
                                      ],
                                    ),
                                  ),
                                ),
                              ),
                            ),
                          ),
                          Container(
                            height: 1,
                            margin: const EdgeInsets.symmetric(horizontal: 14),
                            color: tokens.separator,
                          ),
                          _SafetyRow(
                            icon: LucideIcons.volumeX,
                            title: '被控静音',
                            subtitle: hasHostMuteChannel
                                ? (session.hostMute ? '已请求静音，实际状态未确认' : '未请求静音')
                                : '当前会话不支持此请求',
                            trailing: ShadSwitch(
                              value: hasHostMuteChannel && session.hostMute,
                              enabled: canHostMute,
                              onChanged: ctrl.setHostMute,
                            ),
                          ),
                          Container(
                            height: 1,
                            margin: const EdgeInsets.symmetric(horizontal: 14),
                            color: tokens.separator,
                          ),
                          _SafetyRow(
                            icon: LucideIcons.lock,
                            title: '自动锁屏',
                            subtitle: session.autoLockScreen
                                ? '远控结束后自动锁屏'
                                : '未开启',
                            trailing: ShadSwitch(
                              value: session.autoLockScreen,
                              onChanged: ctrl.setAutoLockScreen,
                            ),
                          ),
                        ],
                      ),
                    ),
                  ),
                ),
              ),
            ],
          ),
        );
      },
    );
  }
}

class _SafetyRow extends StatelessWidget {
  const _SafetyRow({
    required this.icon,
    required this.title,
    required this.subtitle,
    required this.trailing,
  });

  final IconData icon;
  final String title;
  final String subtitle;
  final Widget trailing;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    return Padding(
      padding: const EdgeInsets.symmetric(horizontal: 14, vertical: 12),
      child: Row(
        crossAxisAlignment: CrossAxisAlignment.center,
        children: [
          Icon(icon, size: 17, color: tokens.textPrimary),
          const SizedBox(width: 10),
          Expanded(
            child: Column(
              crossAxisAlignment: CrossAxisAlignment.start,
              children: [
                Text(
                  title,
                  style: TextStyle(
                    fontSize: 13.5,
                    fontWeight: FontWeight.w500,
                    color: tokens.textPrimary,
                  ),
                ),
                const SizedBox(height: 2),
                Text(
                  subtitle,
                  style: TextStyle(
                    fontSize: 12,
                    height: 1.35,
                    color: tokens.textMuted,
                  ),
                ),
              ],
            ),
          ),
          const SizedBox(width: 10),
          trailing,
        ],
      ),
    );
  }
}

class _DropdownItem extends StatefulWidget {
  const _DropdownItem({
    required this.label,
    required this.selected,
    required this.onTap,
  });

  final String label;
  final bool selected;
  final VoidCallback onTap;

  @override
  State<_DropdownItem> createState() => _DropdownItemState();
}

class _DropdownItemState extends State<_DropdownItem> {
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
          padding: const EdgeInsets.symmetric(horizontal: 8),
          decoration: BoxDecoration(
            color: _hovered ? tokens.sidebarHoverBg : const Color(0x00000000),
            borderRadius: BorderRadius.circular(5),
          ),
          child: Row(
            children: [
              SizedBox(
                width: 16,
                child: widget.selected
                    ? Icon(LucideIcons.check, size: 13, color: tokens.brandBlue)
                    : null,
              ),
              const SizedBox(width: 4),
              Text(
                widget.label,
                style: TextStyle(
                  fontSize: 12.5,
                  fontWeight:
                      widget.selected ? FontWeight.w600 : FontWeight.w400,
                  color:
                      widget.selected ? tokens.brandBlue : tokens.textPrimary,
                ),
              ),
            ],
          ),
        ),
      ),
    );
  }
}
