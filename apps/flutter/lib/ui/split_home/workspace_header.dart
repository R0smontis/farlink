import 'dart:async';
import 'dart:io';
import 'dart:ui' show ImageFilter;

import 'package:flutter/foundation.dart'
    show TargetPlatform, defaultTargetPlatform;
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';
import 'package:window_manager/window_manager.dart';

import '../../core/app_access_lock.dart';
import '../../core/farlink_controller.dart';
import '../../core/farlink_models.dart';
import '../../core/native_bridge.dart';
import '../../theme/farlink_theme.dart';
import '../widgets/home_icon.dart';
import 'home_devices_provider.dart';
import 'status_detail_popover.dart';

bool get _useMacHeader => defaultTargetPlatform == TargetPlatform.macOS;

/// The title, device actions and window controls share one desktop title bar.
class WorkspaceHeader extends ConsumerStatefulWidget {
  const WorkspaceHeader({
    super.key,
    required this.onOpenAccount,
    required this.onRenameDevice,
    required this.onDeleteDevice,
    this.onEditPreferences,
  });

  final VoidCallback onOpenAccount;
  final void Function(DeviceEntry device) onRenameDevice;
  final void Function(DeviceEntry device) onDeleteDevice;
  final void Function(DeviceEntry device)? onEditPreferences;

  @override
  ConsumerState<WorkspaceHeader> createState() => _WorkspaceHeaderState();
}

class _WorkspaceHeaderState extends ConsumerState<WorkspaceHeader> {
  final _statusPopoverCtrl = ShadPopoverController();
  final _deviceMoreCtrl = ShadPopoverController();

  @override
  void dispose() {
    _statusPopoverCtrl.dispose();
    _deviceMoreCtrl.dispose();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) {
    final state = ref.watch(
      farlinkControllerProvider.select(
        (value) => (
          section: value.section,
          signalConnected: value.snapshot.local.signalConnected,
          signalTlsError: value.snapshot.local.signalTlsError,
          requiresGuide: value.snapshot.permissions.requiresGuide,
          accountSignedIn: value.snapshot.account.signedIn,
          appLockEnabled: value.appLock?.enabled == true,
        ),
      ),
    );
    final ctrl = ref.read(farlinkControllerProvider.notifier);
    final tokens = FarlinkTokens.of(context);
    final isWindowsDesktop = Platform.isWindows;
    final isMac = _useMacHeader;
    final brightness = ShadTheme.of(context).brightness;
    final device = state.section == HomeSection.deviceDetail
        ? ref.watch(homeSelectedDeviceProvider)
        : null;
    final isFavorite =
        device != null &&
        ref.watch(
          farlinkControllerProvider.select(
            (value) => value.favoriteDeviceIds.contains(device.id),
          ),
        );

    final isDark = brightness == Brightness.dark;
    final actionButtons = <Widget>[
      ShadPopover(
        controller: _statusPopoverCtrl,
        anchor: const ShadAnchorAuto(offset: Offset(0, 8)),
        popover: (_) => StatusDetailPopover(onClose: _statusPopoverCtrl.hide),
        child: _CapsuleIconButton(
          key: const ValueKey('home-status-button'),
          icon: HomeGlyph.server,
          dotColor: state.signalConnected
              ? (state.requiresGuide ? tokens.warning : null)
              : (state.signalTlsError ? tokens.warning : tokens.danger),
          onTap: _statusPopoverCtrl.toggle,
        ),
      ),
      _CapsuleIconButton(
        icon: HomeGlyph.account,
        dotColor: state.accountSignedIn ? tokens.onlineGreen : null,
        onTap: widget.onOpenAccount,
      ),
      if (state.appLockEnabled)
        Semantics(
          label: '立即锁定',
          button: true,
          child: _CapsuleIconButton(
            icon: HomeGlyph.lock,
            onTap: () => ctrl.changeAppLock(AppLockAction.lock),
          ),
        ),
    ];

    final headerForeground = Padding(
      padding: isMac
          ? const EdgeInsets.only(left: 36, right: 8)
          : EdgeInsets.only(left: 28, right: isWindowsDesktop ? 0 : 24),
      child: Row(
        children: [
          Expanded(
            child: _buildLeftContext(
              state.section,
              device,
              isFavorite,
              tokens,
              ctrl,
            ),
          ),
          if (isWindowsDesktop) ...[
            Row(mainAxisSize: MainAxisSize.min, children: actionButtons),
            const SizedBox(width: 8),
          ] else if (isMac)
            Container(
              height: 38,
              padding: const EdgeInsets.symmetric(horizontal: 1.5),
              decoration: BoxDecoration(
                color: isDark ? tokens.softButtonBg : const Color(0xFFECECEC),
                borderRadius: BorderRadius.circular(20),
                border: Border.all(
                  color: isDark ? tokens.border : const Color(0xFFD1D1D1),
                  width: 0.5,
                ),
              ),
              child: Row(
                mainAxisSize: MainAxisSize.min,
                spacing: 8,
                children: actionButtons,
              ),
            )
          else
            Container(
              height: 34,
              padding: const EdgeInsets.symmetric(horizontal: 5),
              decoration: BoxDecoration(
                color: tokens.pillBg,
                borderRadius: farlinkFieldRadius,
                border: Border.all(color: tokens.border),
                boxShadow: isDark
                    ? null
                    : const [
                        BoxShadow(
                          color: Color(0x0A000000),
                          blurRadius: 8,
                          offset: Offset(0, 2),
                        ),
                      ],
              ),
              child: Row(
                mainAxisSize: MainAxisSize.min,
                children: actionButtons,
              ),
            ),
        ],
      ),
    );
    // Pan from anywhere in the title bar, including the spaces around icons.
    // Only the backdrop recognizes double taps, so a button tap is immediate.
    return Container(
      height: isMac ? 52 : 54,
      decoration: BoxDecoration(
        color: isMac ? tokens.workspaceBg : tokens.sidebarBg,
        border: isWindowsDesktop
            ? Border(bottom: BorderSide(color: tokens.separator))
            : null,
      ),
      foregroundDecoration: isMac
          ? BoxDecoration(
              border: Border(
                bottom: BorderSide(color: tokens.separator, width: 0.5),
              ),
            )
          : null,
      child: Row(
        children: [
          Expanded(
            child: GestureDetector(
              behavior: HitTestBehavior.opaque,
              onPanStart: (_) => unawaited(
                Platform.isMacOS
                    ? FarlinkNativeBridge.startMainWindowDrag()
                    : windowManager.startDragging(),
              ),
              child: Stack(
                fit: StackFit.expand,
                children: [
                  GestureDetector(
                    behavior: HitTestBehavior.opaque,
                    onDoubleTap: _toggleMaximized,
                  ),
                  headerForeground,
                ],
              ),
            ),
          ),
          if (isWindowsDesktop)
            _HomeWindowsCaptionControls(brightness: brightness),
        ],
      ),
    );
  }

  Future<void> _toggleMaximized() async {
    if (Platform.isMacOS) {
      await FarlinkNativeBridge.zoomMainWindow();
    } else if (await windowManager.isMaximized()) {
      await windowManager.unmaximize();
    } else {
      await windowManager.maximize();
    }
  }

  Widget _buildLeftContext(
    HomeSection section,
    DeviceEntry? device,
    bool isFav,
    FarlinkTokens tokens,
    FarlinkController ctrl,
  ) {
    final isMac = _useMacHeader;
    if (section == HomeSection.deviceDetail && device != null) {
      final isOnline =
          device.online ||
          device.connected ||
          (device.lan && !device.presenceKnown);
      return Row(
        children: [
          IgnorePointer(
            child: Container(
              height: isMac ? null : 22,
              constraints: isMac ? const BoxConstraints(minHeight: 20) : null,
              padding: isMac
                  ? const EdgeInsets.only(left: 6, right: 10)
                  : const EdgeInsets.symmetric(horizontal: 8),
              decoration: BoxDecoration(
                color: isOnline ? tokens.badgeDarkBg : tokens.softButtonBg,
                borderRadius: BorderRadius.circular(isMac ? 10 : 11),
              ),
              child: Row(
                mainAxisSize: MainAxisSize.min,
                children: [
                  if (!isMac || isOnline)
                    Container(
                      width: isMac ? 8 : 6.5,
                      height: isMac ? 8 : 6.5,
                      decoration: BoxDecoration(
                        shape: BoxShape.circle,
                        color: isOnline ? tokens.onlineGreen : tokens.tileGray,
                      ),
                    ),
                  SizedBox(width: isMac ? (isOnline ? 3 : 4) : 5),
                  Text(
                    isOnline ? '在线' : '离线',
                    style: TextStyle(
                      fontSize: 11.5,
                      fontWeight: isMac ? FontWeight.w600 : FontWeight.w500,
                      color: isOnline
                          ? const Color(0xFFFFFFFF)
                          : tokens.textSecondary,
                    ),
                  ),
                ],
              ),
            ),
          ),
          SizedBox(width: isMac ? 11 : 10),
          Flexible(
            child: IgnorePointer(
              child: Text(
                device.displayName.isNotEmpty ? device.displayName : device.id,
                maxLines: isMac ? 1 : null,
                overflow: TextOverflow.ellipsis,
                style: TextStyle(
                  fontSize: isMac ? 15 : 16,
                  fontWeight: FontWeight.w600,
                  color: isMac && !isOnline
                      ? tokens.textSecondary
                      : tokens.textPrimary,
                ),
              ),
            ),
          ),
          const SizedBox(width: 4),
          ShadPopover(
            controller: _deviceMoreCtrl,
            anchor: isMac
                ? const ShadAnchorAuto(offset: Offset.zero)
                : const ShadAnchorAuto(offset: Offset(0, 6)),
            popover: (_) => _DeviceMorePopover(
              isFavorite: isFav,
              hasWakeMac: device.wakeMac.isNotEmpty,
              onToggleFavorite: () {
                _deviceMoreCtrl.hide();
                ctrl.toggleFavorite(device.id);
              },
              onWake: () {
                _deviceMoreCtrl.hide();
                ctrl.wakeDevice(device.wakeMac);
              },
              onRename: () {
                _deviceMoreCtrl.hide();
                widget.onRenameDevice(device);
              },
              onEditPreferences: widget.onEditPreferences == null
                  ? null
                  : () {
                      _deviceMoreCtrl.hide();
                      widget.onEditPreferences!(device);
                    },
              onDelete: () {
                _deviceMoreCtrl.hide();
                widget.onDeleteDevice(device);
              },
            ),
            child: _IconTapTarget(
              icon: HomeGlyph.titleMore,
              color: isMac ? tokens.textMuted : tokens.textPrimary,
              onTap: _deviceMoreCtrl.toggle,
            ),
          ),
        ],
      );
    }

    if (section == HomeSection.settings) {
      return const SizedBox.shrink();
    }

    final title = switch (section) {
      HomeSection.allDevices => '全部设备',
      HomeSection.remoteAssist => '远程协助',
      HomeSection.favorites => '收藏设备',
      HomeSection.deviceDetail => '我的设备',
      HomeSection.settings => '设置',
    };
    return IgnorePointer(
      child: Text(
        title,
        maxLines: isMac ? 1 : null,
        overflow: isMac ? TextOverflow.ellipsis : null,
        style: TextStyle(
          fontSize: isMac ? 15 : 16,
          fontWeight: FontWeight.w600,
          color: tokens.textPrimary,
        ),
      ),
    );
  }
}

class _CapsuleIconButton extends StatefulWidget {
  const _CapsuleIconButton({
    super.key,
    required this.icon,
    required this.onTap,
    this.dotColor,
  });

  final HomeGlyph icon;
  final VoidCallback onTap;
  final Color? dotColor;

  @override
  State<_CapsuleIconButton> createState() => _CapsuleIconButtonState();
}

class _CapsuleIconButtonState extends State<_CapsuleIconButton> {
  bool _hovered = false;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    final isMac = _useMacHeader;
    final hoverBg = isMac ? tokens.softButtonHoverBg : tokens.sidebarHoverBg;
    return MouseRegion(
      cursor: SystemMouseCursors.click,
      onEnter: (_) => setState(() => _hovered = true),
      onExit: (_) => setState(() => _hovered = false),
      child: GestureDetector(
        behavior: isMac ? HitTestBehavior.opaque : null,
        onTap: widget.onTap,
        child: Container(
          width: 36,
          height: isMac ? 36 : 28,
          decoration: BoxDecoration(
            color: _hovered ? hoverBg : hoverBg.withValues(alpha: 0),
            borderRadius: isMac
                ? BorderRadius.circular(18)
                : farlinkButtonRadius,
          ),
          child: Stack(
            alignment: Alignment.center,
            children: [
              HomeIcon(
                widget.icon,
                size: widget.icon == HomeGlyph.account ? 22 : 20,
                width: widget.icon == HomeGlyph.account ? 34 : null,
                color: _hovered
                    ? tokens.textPrimary
                    : widget.icon == HomeGlyph.server
                    ? tokens.textMuted
                    : tokens.textSecondary,
                semanticLabel: switch (widget.icon) {
                  HomeGlyph.server => '服务状态',
                  HomeGlyph.account => '账号与同步',
                  _ => null,
                },
              ),
              if (widget.dotColor != null)
                Positioned(
                  right: 7,
                  top: isMac ? 8 : 4,
                  child: Container(
                    width: 6,
                    height: 6,
                    decoration: BoxDecoration(
                      shape: BoxShape.circle,
                      color: widget.dotColor,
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

class _IconTapTarget extends StatefulWidget {
  const _IconTapTarget({
    required this.icon,
    required this.color,
    required this.onTap,
  });

  final HomeGlyph icon;
  final Color color;
  final VoidCallback onTap;

  @override
  State<_IconTapTarget> createState() => _IconTapTargetState();
}

class _IconTapTargetState extends State<_IconTapTarget> {
  bool _hovered = false;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    final isMac = _useMacHeader;
    return MouseRegion(
      cursor: SystemMouseCursors.click,
      onEnter: (_) => setState(() => _hovered = true),
      onExit: (_) => setState(() => _hovered = false),
      child: GestureDetector(
        behavior: isMac ? HitTestBehavior.opaque : null,
        onTap: widget.onTap,
        child: Container(
          width: isMac ? 30 : 26,
          height: isMac ? 30 : 26,
          decoration: BoxDecoration(
            color: _hovered
                ? tokens.sidebarHoverBg
                : tokens.sidebarHoverBg.withValues(alpha: 0),
            borderRadius: isMac
                ? BorderRadius.circular(15)
                : farlinkCompactButtonRadius,
          ),
          alignment: Alignment.center,
          child: HomeIcon(
            widget.icon,
            size: 20,
            color: isMac && _hovered ? tokens.textPrimary : widget.color,
            semanticLabel: '更多设备操作',
          ),
        ),
      ),
    );
  }
}

class _HomeWindowsCaptionControls extends StatefulWidget {
  const _HomeWindowsCaptionControls({required this.brightness});

  final Brightness brightness;

  @override
  State<_HomeWindowsCaptionControls> createState() =>
      _HomeWindowsCaptionControlsState();
}

class _HomeWindowsCaptionControlsState
    extends State<_HomeWindowsCaptionControls> with WindowListener {
  bool _maximized = false;

  @override
  void initState() {
    super.initState();
    try {
      windowManager.addListener(this);
      windowManager
          .isMaximized()
          .then((value) {
            if (mounted) setState(() => _maximized = value);
          })
          .catchError((Object _) {});
    } catch (_) {}
  }

  @override
  void dispose() {
    try {
      windowManager.removeListener(this);
    } catch (_) {}
    super.dispose();
  }

  @override
  void onWindowMaximize() {
    if (mounted) setState(() => _maximized = true);
  }

  @override
  void onWindowUnmaximize() {
    if (mounted) setState(() => _maximized = false);
  }

  @override
  Widget build(BuildContext context) => Row(
    mainAxisSize: MainAxisSize.min,
    children: [
      Semantics(
        label: '最小化',
        child: WindowCaptionButton.minimize(
          brightness: widget.brightness,
          onPressed: () {
            windowManager.minimize().catchError((Object _) {});
          },
        ),
      ),
      Semantics(
        label: _maximized ? '还原窗口' : '最大化',
        child: _maximized
            ? WindowCaptionButton.unmaximize(
                brightness: widget.brightness,
                onPressed: () {
                  windowManager.unmaximize().catchError((Object _) {});
                },
              )
            : WindowCaptionButton.maximize(
                brightness: widget.brightness,
                onPressed: () {
                  windowManager.maximize().catchError((Object _) {});
                },
              ),
      ),
      Semantics(
        label: '关闭窗口',
        child: WindowCaptionButton.close(
          brightness: widget.brightness,
          onPressed: () {
            windowManager.close().catchError((Object _) {});
          },
        ),
      ),
    ],
  );
}

class _DeviceMorePopover extends StatelessWidget {
  const _DeviceMorePopover({
    required this.isFavorite,
    required this.hasWakeMac,
    required this.onToggleFavorite,
    required this.onWake,
    required this.onRename,
    this.onEditPreferences,
    required this.onDelete,
  });

  final bool isFavorite;
  final bool hasWakeMac;
  final VoidCallback onToggleFavorite;
  final VoidCallback onWake;
  final VoidCallback onRename;
  final VoidCallback? onEditPreferences;
  final VoidCallback onDelete;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    final isDark = ShadTheme.of(context).brightness == Brightness.dark;
    final isMac = _useMacHeader;
    final radius = isMac ? BorderRadius.circular(12) : farlinkPanelRadius;
    const shadow = [
      BoxShadow(color: Color(0x1A000000), blurRadius: 16, offset: Offset(0, 6)),
    ];
    final panel = Container(
      width: isMac ? 144 : 164,
      padding: const EdgeInsets.symmetric(vertical: 5),
      decoration: BoxDecoration(
        color: isMac
            ? tokens.pillBg.withValues(alpha: isDark ? .90 : .82)
            : (isDark ? tokens.pillBg : const Color(0xFFFFFFFF)),
        borderRadius: radius,
        border: Border.all(color: tokens.border, width: isMac ? 0.5 : 1),
        boxShadow: isMac ? null : shadow,
      ),
      child: Column(
        mainAxisSize: MainAxisSize.min,
        children: [
          _PopoverMenuItem(
            icon: HomeGlyph.bookmark,
            label: isFavorite ? '取消收藏' : '添加到收藏',
            onTap: onToggleFavorite,
          ),
          if (hasWakeMac)
            _PopoverMenuItem(
              icon: HomeGlyph.wakeMenu,
              label: '远程开机',
              onTap: onWake,
            ),
          _PopoverMenuItem(
            icon: HomeGlyph.rename,
            label: '修改备注',
            onTap: onRename,
          ),
          if (onEditPreferences != null)
            _PopoverMenuItem(
              icon: HomeGlyph.preferences,
              label: '设备偏好设置',
              onTap: onEditPreferences!,
            ),
          Container(
            height: isMac ? 0.5 : 1,
            margin: const EdgeInsets.symmetric(horizontal: 10, vertical: 4),
            color: tokens.separator,
          ),
          _PopoverMenuItem(
            icon: HomeGlyph.delete,
            label: '删除设备',
            destructive: true,
            onTap: onDelete,
          ),
        ],
      ),
    );
    if (!isMac) return panel;
    return DecoratedBox(
      decoration: BoxDecoration(borderRadius: radius, boxShadow: shadow),
      child: ClipRRect(
        borderRadius: radius,
        child: BackdropFilter(
          filter: ImageFilter.blur(sigmaX: 16, sigmaY: 16),
          child: panel,
        ),
      ),
    );
  }
}

class _PopoverMenuItem extends StatefulWidget {
  const _PopoverMenuItem({
    required this.icon,
    required this.label,
    required this.onTap,
    this.destructive = false,
  });

  final HomeGlyph icon;
  final String label;
  final VoidCallback onTap;
  final bool destructive;

  @override
  State<_PopoverMenuItem> createState() => _PopoverMenuItemState();
}

class _PopoverMenuItemState extends State<_PopoverMenuItem> {
  bool _hovered = false;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    final isMac = _useMacHeader;
    final accentHover = isMac && _hovered;
    final hoverBg = accentHover
        ? (widget.destructive ? tokens.danger : tokens.brandBlue)
        : (_hovered
              ? tokens.sidebarHoverBg
              : tokens.sidebarHoverBg.withValues(alpha: 0));
    final fg = accentHover
        ? (widget.destructive ? const Color(0xFFFFFFFF) : tokens.onBrand)
        : (widget.destructive ? tokens.danger : tokens.textPrimary);
    return MouseRegion(
      cursor: SystemMouseCursors.click,
      onEnter: (_) => setState(() => _hovered = true),
      onExit: (_) => setState(() => _hovered = false),
      child: GestureDetector(
        behavior: isMac ? HitTestBehavior.opaque : null,
        onTap: widget.onTap,
        child: Container(
          height: isMac ? null : 30,
          constraints: isMac ? const BoxConstraints(minHeight: 24) : null,
          margin: const EdgeInsets.symmetric(horizontal: 5),
          padding: EdgeInsets.symmetric(horizontal: isMac ? 7 : 9),
          decoration: BoxDecoration(
            color: hoverBg,
            borderRadius: isMac
                ? BorderRadius.circular(5)
                : farlinkCompactButtonRadius,
          ),
          child: Row(
            children: [
              HomeIcon(widget.icon, size: isMac ? 16 : 18, color: fg),
              SizedBox(width: isMac ? 6 : 8),
              if (isMac)
                Flexible(
                  child: Text(
                    widget.label,
                    style: TextStyle(fontSize: 13, color: fg),
                  ),
                )
              else
                Text(widget.label, style: TextStyle(fontSize: 12.5, color: fg)),
            ],
          ),
        ),
      ),
    );
  }
}
