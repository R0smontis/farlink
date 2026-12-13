import 'dart:async';
import 'dart:io';

import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';
import 'package:window_manager/window_manager.dart';

import '../../core/app_access_lock.dart';
import '../../core/farlink_controller.dart';
import '../../core/farlink_models.dart';
import '../../core/native_bridge.dart';
import '../../theme/farlink_theme.dart';
import '../session/floating_ball.dart';
import 'home_devices_provider.dart';
import 'status_detail_popover.dart';

/// Workspace header (`52px` high, faint bottom divider) faithfully matching
/// `01-home.png`, `06-all-devices.png`, `07-remote-assist.png`, and `08-favorites-empty.png`:
/// - Left: contextual title OR `[● 在线] DeviceName ⋮`
/// - Right: outlined white rounded pill capsule containing 4 clean outline icons
///   (Status/Health · LAN Direct · Account · Menu/Settings)
class WorkspaceHeader extends ConsumerStatefulWidget {
  const WorkspaceHeader({
    super.key,
    required this.onOpenLanConnect,
    required this.onOpenAccount,
    required this.onOpenSettings,
    required this.onOpenTrusted,
    required this.onRenameDevice,
    required this.onDeleteDevice,
    this.onEditPreferences,
    this.onOpenMobileDrawer,
    this.onOpenNetworkSettings,
    this.onOpenAbout,
  });

  final VoidCallback onOpenLanConnect;
  final VoidCallback onOpenAccount;
  final VoidCallback onOpenSettings;
  final VoidCallback onOpenTrusted;
  final void Function(DeviceEntry device) onRenameDevice;
  final void Function(DeviceEntry device) onDeleteDevice;
  final void Function(DeviceEntry device)? onEditPreferences;
  final VoidCallback? onOpenMobileDrawer;
  final VoidCallback? onOpenNetworkSettings;
  final VoidCallback? onOpenAbout;

  @override
  ConsumerState<WorkspaceHeader> createState() => _WorkspaceHeaderState();
}

class _WorkspaceHeaderState extends ConsumerState<WorkspaceHeader> {
  final _statusPopoverCtrl = ShadPopoverController();
  final _menuPopoverCtrl = ShadPopoverController();
  final _deviceMoreCtrl = ShadPopoverController();

  @override
  void dispose() {
    _statusPopoverCtrl.dispose();
    _menuPopoverCtrl.dispose();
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
          canCheckUpdate: value.snapshot.local.preferences.updateCheckStatus != null,
        ),
      ),
    );
    final ctrl = ref.read(farlinkControllerProvider.notifier);
    final tokens = FarlinkTokens.of(context);
    final isWindowsDesktop = Platform.isWindows;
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
        popover: (_) => StatusDetailPopover(
          onOpenTrusted: widget.onOpenTrusted,
          onClose: _statusPopoverCtrl.hide,
          onOpenNetworkSettings: widget.onOpenNetworkSettings,
        ),
        child: _CapsuleIconButton(
          icon: LucideIcons.layers,
          dotColor: state.signalConnected
              ? (state.requiresGuide ? tokens.warning : null)
              : (state.signalTlsError ? tokens.warning : tokens.danger),
          onTap: _statusPopoverCtrl.toggle,
        ),
      ),
      _CapsuleIconButton(
        icon: LucideIcons.cable,
        onTap: widget.onOpenLanConnect,
      ),
      _CapsuleIconButton(
        icon: LucideIcons.circleUser,
        dotColor: state.accountSignedIn ? tokens.onlineGreen : null,
        onTap: widget.onOpenAccount,
      ),
      ShadPopover(
        controller: _menuPopoverCtrl,
        anchor: const ShadAnchorAuto(offset: Offset(0, 8)),
        popover: (_) => _HamburgerMenuPopover(
          isDark: isDark,
          appLockEnabled: state.appLockEnabled,
          onOpenSettings: () {
            _menuPopoverCtrl.hide();
            widget.onOpenSettings();
          },
          onOpenTrusted: () {
            _menuPopoverCtrl.hide();
            widget.onOpenTrusted();
          },
          onLockNow: state.appLockEnabled
              ? () {
                  _menuPopoverCtrl.hide();
                  ctrl.changeAppLock(AppLockAction.lock);
                }
              : null,
          onCheckUpdate: () {
            _menuPopoverCtrl.hide();
            if (state.canCheckUpdate) {
              ctrl.checkForUpdate();
            } else {
              widget.onOpenSettings();
            }
          },
          onOpenAbout: () {
            _menuPopoverCtrl.hide();
            if (widget.onOpenAbout != null) {
              widget.onOpenAbout!();
            } else {
              showFarlinkAboutDialog(context, ref);
            }
          },
          onToggleTheme: () {
            _menuPopoverCtrl.hide();
            ctrl.cycleThemeMode();
          },
        ),
        child: _CapsuleIconButton(
          icon: LucideIcons.menu,
          onTap: _menuPopoverCtrl.toggle,
        ),
      ),
    ];

    final headerSurface = Container(
      height: 52,
      padding: EdgeInsets.only(left: 28, right: isWindowsDesktop ? 0 : 24),
      decoration: BoxDecoration(
        color: tokens.workspaceBg,
        border: isWindowsDesktop
            ? Border(bottom: BorderSide(color: tokens.separator))
            : null,
      ),
      child: Row(
        children: [
            if (widget.onOpenMobileDrawer != null) ...[
              ShadButton.ghost(
                size: ShadButtonSize.sm,
                width: 32,
                height: 32,
                padding: EdgeInsets.zero,
                onPressed: widget.onOpenMobileDrawer,
                child: Icon(
                  LucideIcons.menu,
                  size: 16,
                  color: tokens.textPrimary,
                ),
              ),
              const SizedBox(width: 8),
            ],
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
              _HomeWindowsCaptionControls(brightness: brightness),
            ] else
              Container(
                height: 34,
                padding: const EdgeInsets.symmetric(horizontal: 5),
                decoration: BoxDecoration(
                  color: tokens.pillBg,
                  borderRadius: BorderRadius.circular(17),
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
    // Keep window drag/double-tap as a background sibling behind interactive
    // controls so child buttons never wait for kDoubleTapTimeout (300ms) in
    // Flutter's gesture arena before opening popovers or dialogs.
    final dragBackdrop = Platform.isMacOS
        ? GestureDetector(
            behavior: HitTestBehavior.opaque,
            onPanStart: (_) =>
                unawaited(FarlinkNativeBridge.startMainWindowDrag()),
            onDoubleTap: () => unawaited(FarlinkNativeBridge.zoomMainWindow()),
          )
        : const DragToMoveArea(child: SizedBox.expand());
    return SizedBox(
      height: 54,
      child: Stack(
        fit: StackFit.expand,
        children: [
          dragBackdrop,
          headerSurface,
        ],
      ),
    );
  }

  Widget _buildLeftContext(
    HomeSection section,
    DeviceEntry? device,
    bool isFav,
    FarlinkTokens tokens,
    FarlinkController ctrl,
  ) {
    if (section == HomeSection.deviceDetail && device != null) {
      final isOnline =
          device.online ||
          device.connected ||
          (device.lan && !device.presenceKnown);
      return Row(
        children: [
          Container(
            height: 22,
            padding: const EdgeInsets.symmetric(horizontal: 8),
            decoration: BoxDecoration(
              color: isOnline ? tokens.badgeDarkBg : tokens.softButtonBg,
              borderRadius: BorderRadius.circular(11),
            ),
            child: Row(
              mainAxisSize: MainAxisSize.min,
              children: [
                Container(
                  width: 6.5,
                  height: 6.5,
                  decoration: BoxDecoration(
                    shape: BoxShape.circle,
                    color: isOnline ? tokens.onlineGreen : tokens.tileGray,
                  ),
                ),
                const SizedBox(width: 5),
                Text(
                  isOnline ? '在线' : '离线',
                  style: TextStyle(
                    fontSize: 11.5,
                    fontWeight: FontWeight.w500,
                    color: isOnline
                        ? const Color(0xFFFFFFFF)
                        : tokens.textSecondary,
                  ),
                ),
              ],
            ),
          ),
          const SizedBox(width: 10),
          Flexible(
            child: Text(
              device.displayName.isNotEmpty ? device.displayName : device.id,
              overflow: TextOverflow.ellipsis,
              style: TextStyle(
                fontSize: 16,
                fontWeight: FontWeight.w600,
                color: tokens.textPrimary,
              ),
            ),
          ),
          const SizedBox(width: 4),
          ShadPopover(
            controller: _deviceMoreCtrl,
            anchor: const ShadAnchorAuto(offset: Offset(0, 6)),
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
              icon: LucideIcons.ellipsisVertical,
              color: tokens.textPrimary,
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
    return Text(
      title,
      style: TextStyle(
        fontSize: 16,
        fontWeight: FontWeight.w600,
        color: tokens.textPrimary,
      ),
    );
  }
}

class _CapsuleIconButton extends StatefulWidget {
  const _CapsuleIconButton({
    required this.icon,
    required this.onTap,
    this.dotColor,
  });

  final IconData icon;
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
    return MouseRegion(
      cursor: SystemMouseCursors.click,
      onEnter: (_) => setState(() => _hovered = true),
      onExit: (_) => setState(() => _hovered = false),
      child: GestureDetector(
        onTap: widget.onTap,
        child: Container(
          width: 36,
          height: 28,
          decoration: BoxDecoration(
            color: _hovered
                ? tokens.sidebarHoverBg
                : tokens.sidebarHoverBg.withValues(alpha: 0),
            borderRadius: BorderRadius.circular(14),
          ),
          child: Stack(
            alignment: Alignment.center,
            children: [
              Icon(widget.icon, size: 16, color: tokens.textSecondary),
              if (widget.dotColor != null)
                Positioned(
                  right: 7,
                  top: 4,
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

  final IconData icon;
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
    return MouseRegion(
      cursor: SystemMouseCursors.click,
      onEnter: (_) => setState(() => _hovered = true),
      onExit: (_) => setState(() => _hovered = false),
      child: GestureDetector(
        onTap: widget.onTap,
        child: Container(
          width: 26,
          height: 26,
          decoration: BoxDecoration(
            color: _hovered
                ? tokens.sidebarHoverBg
                : tokens.sidebarHoverBg.withValues(alpha: 0),
            borderRadius: BorderRadius.circular(6),
          ),
          child: Icon(widget.icon, size: 15, color: widget.color),
        ),
      ),
    );
  }
}

class _HamburgerMenuPopover extends StatelessWidget {
  const _HamburgerMenuPopover({
    required this.isDark,
    required this.appLockEnabled,
    required this.onOpenSettings,
    required this.onOpenTrusted,
    required this.onLockNow,
    required this.onCheckUpdate,
    required this.onOpenAbout,
    required this.onToggleTheme,
  });

  final bool isDark;
  final bool appLockEnabled;
  final VoidCallback onOpenSettings;
  final VoidCallback onOpenTrusted;
  final VoidCallback? onLockNow;
  final VoidCallback onCheckUpdate;
  final VoidCallback onOpenAbout;
  final VoidCallback onToggleTheme;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    return Container(
      width: 176,
      padding: const EdgeInsets.symmetric(vertical: 5),
      decoration: BoxDecoration(
        color: isDark ? tokens.pillBg : const Color(0xFFFFFFFF),
        borderRadius: BorderRadius.circular(10),
        border: Border.all(color: tokens.border),
        boxShadow: const [
          BoxShadow(
            color: Color(0x1A000000),
            blurRadius: 16,
            offset: Offset(0, 6),
          ),
        ],
      ),
      child: Column(
        mainAxisSize: MainAxisSize.min,
        children: [
          _PopoverMenuItem(
            icon: LucideIcons.settings,
            label: '设置',
            onTap: onOpenSettings,
          ),
          _PopoverMenuItem(
            icon: LucideIcons.shieldCheck,
            label: '受信任设备',
            onTap: onOpenTrusted,
          ),
          if (appLockEnabled && onLockNow != null)
            _PopoverMenuItem(
              icon: LucideIcons.lock,
              label: '安全锁定',
              onTap: onLockNow!,
            ),
          Container(
            height: 1,
            margin: const EdgeInsets.symmetric(horizontal: 10, vertical: 4),
            color: tokens.separator,
          ),
          _PopoverMenuItem(
            icon: isDark ? LucideIcons.sun : LucideIcons.moon,
            label: isDark ? '切换浅色外观' : '切换深色外观',
            onTap: onToggleTheme,
          ),
          _PopoverMenuItem(
            icon: LucideIcons.refreshCw,
            label: '检查更新',
            onTap: onCheckUpdate,
          ),
          _PopoverMenuItem(
            icon: LucideIcons.info,
            label: '关于 Farlink',
            onTap: onOpenAbout,
          ),
        ],
      ),
    );
  }
}

void showFarlinkAboutDialog(BuildContext context, WidgetRef ref) {
  final tokens = FarlinkTokens.of(context);
  final local = ref.read(farlinkControllerProvider).snapshot.local;
  showShadDialog<void>(
    context: context,
    builder: (ctx) => ShadDialog(
      title: const Text('关于 Farlink'),
      actions: [
        ShadButton(
          size: ShadButtonSize.sm,
          onPressed: () => Navigator.of(ctx).pop(),
          child: const Text('关闭'),
        ),
      ],
      child: Padding(
        padding: const EdgeInsets.symmetric(vertical: 10),
        child: Row(
          children: [
            Container(
              width: 48,
              height: 48,
              decoration: BoxDecoration(
                color: tokens.brandBlue,
                borderRadius: BorderRadius.circular(12),
              ),
              child: Center(
                child: FarlinkLogoMark(size: 28, color: tokens.onBrand),
              ),
            ),
            const SizedBox(width: 14),
            Expanded(
              child: Column(
                mainAxisSize: MainAxisSize.min,
                crossAxisAlignment: CrossAxisAlignment.start,
                children: [
                  Text(
                    'Farlink',
                    style: TextStyle(
                      fontSize: 16,
                      fontWeight: FontWeight.w700,
                      color: tokens.textPrimary,
                    ),
                  ),
                  const SizedBox(height: 4),
                  Text(
                    '版本 ${local.version} · ${local.platform}',
                    style: TextStyle(fontSize: 12.5, color: tokens.textSecondary),
                  ),
                  const SizedBox(height: 2),
                  Text(
                    local.signalConnected
                        ? (local.selfHosted ? '信令服务：已连接（自建）' : '信令服务：已连接')
                        : '信令服务：未连接',
                    style: TextStyle(fontSize: 12, color: tokens.textMuted),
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
    return Container(
      width: 164,
      padding: const EdgeInsets.symmetric(vertical: 5),
      decoration: BoxDecoration(
        color: isDark ? tokens.pillBg : const Color(0xFFFFFFFF),
        borderRadius: BorderRadius.circular(10),
        border: Border.all(color: tokens.border),
        boxShadow: const [
          BoxShadow(
            color: Color(0x1A000000),
            blurRadius: 16,
            offset: Offset(0, 6),
          ),
        ],
      ),
      child: Column(
        mainAxisSize: MainAxisSize.min,
        children: [
          _PopoverMenuItem(
            icon: LucideIcons.bookmark,
            label: isFavorite ? '取消收藏' : '添加到收藏',
            onTap: onToggleFavorite,
          ),
          if (hasWakeMac)
            _PopoverMenuItem(
              icon: LucideIcons.power,
              label: '远程开机',
              onTap: onWake,
            ),
          _PopoverMenuItem(
            icon: LucideIcons.pencil,
            label: '修改备注',
            onTap: onRename,
          ),
          if (onEditPreferences != null)
            _PopoverMenuItem(
              icon: LucideIcons.slidersHorizontal,
              label: '设备偏好设置',
              onTap: onEditPreferences!,
            ),
          Container(
            height: 1,
            margin: const EdgeInsets.symmetric(horizontal: 10, vertical: 4),
            color: tokens.separator,
          ),
          _PopoverMenuItem(
            icon: LucideIcons.trash2,
            label: '删除设备',
            destructive: true,
            onTap: onDelete,
          ),
        ],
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

  final IconData icon;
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
    final accentHover = Platform.isMacOS && _hovered;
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
        onTap: widget.onTap,
        child: Container(
          height: 30,
          margin: const EdgeInsets.symmetric(horizontal: 5),
          padding: const EdgeInsets.symmetric(horizontal: 9),
          decoration: BoxDecoration(
            color: hoverBg,
            borderRadius: BorderRadius.circular(6),
          ),
          child: Row(
            children: [
              Icon(widget.icon, size: 14, color: fg),
              const SizedBox(width: 8),
              Text(widget.label, style: TextStyle(fontSize: 12.5, color: fg)),
            ],
          ),
        ),
      ),
    );
  }
}
