import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';
import 'package:window_manager/window_manager.dart';

import '../../core/farlink_controller.dart';
import '../../core/farlink_models.dart';
import '../../theme/farlink_theme.dart';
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
    this.onOpenMobileDrawer,
  });

  final VoidCallback onOpenLanConnect;
  final VoidCallback onOpenAccount;
  final VoidCallback onOpenSettings;
  final VoidCallback onOpenTrusted;
  final void Function(DeviceEntry device) onRenameDevice;
  final void Function(DeviceEntry device) onDeleteDevice;
  final VoidCallback? onOpenMobileDrawer;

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
          requiresGuide: value.snapshot.permissions.requiresGuide,
          accountSignedIn: value.snapshot.account.signedIn,
        ),
      ),
    );
    final ctrl = ref.read(farlinkControllerProvider.notifier);
    final tokens = FarlinkTokens.of(context);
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

    return DragToMoveArea(
      child: Container(
        height: 54,
        padding: const EdgeInsets.symmetric(horizontal: 28),
        decoration: BoxDecoration(
          color: tokens.workspaceBg,
          border: Border(bottom: BorderSide(color: tokens.separator)),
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
            // Right capsule toolbar (exact 4-icon white rounded pill from 01-home.png)
            Container(
              height: 36,
              padding: const EdgeInsets.symmetric(horizontal: 6),
              decoration: BoxDecoration(
                color: tokens.pillBg,
                borderRadius: BorderRadius.circular(18),
                border: Border.all(color: tokens.border),
              ),
              child: Row(
                mainAxisSize: MainAxisSize.min,
                children: [
                  ShadPopover(
                    controller: _statusPopoverCtrl,
                    anchor: const ShadAnchorAuto(offset: Offset(0, 8)),
                    popover: (_) => StatusDetailPopover(
                      onOpenTrusted: widget.onOpenTrusted,
                      onClose: _statusPopoverCtrl.hide,
                    ),
                    child: _CapsuleIconButton(
                      icon: LucideIcons.layers,
                      dotColor: state.signalConnected
                          ? (state.requiresGuide ? tokens.warning : null)
                          : tokens.danger,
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
                      isDark: ShadTheme.of(context).brightness == Brightness.dark,
                      onOpenSettings: () {
                        _menuPopoverCtrl.hide();
                        widget.onOpenSettings();
                      },
                      onOpenTrusted: () {
                        _menuPopoverCtrl.hide();
                        widget.onOpenTrusted();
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
                ],
              ),
            ),
          ],
        ),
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
      final isOnline = device.online || device.lan || device.connected;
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
                  width: 7,
                  height: 7,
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
            color: _hovered ? tokens.sidebarHoverBg : const Color(0x00000000),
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
            color: _hovered ? tokens.sidebarHoverBg : const Color(0x00000000),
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
    required this.onOpenSettings,
    required this.onOpenTrusted,
    required this.onToggleTheme,
  });

  final bool isDark;
  final VoidCallback onOpenSettings;
  final VoidCallback onOpenTrusted;
  final VoidCallback onToggleTheme;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    return Container(
      width: 176,
      padding: const EdgeInsets.symmetric(vertical: 6),
      decoration: BoxDecoration(
        color: tokens.workspaceBg,
        borderRadius: BorderRadius.circular(10),
        border: Border.all(color: tokens.border),
        boxShadow: const [
          BoxShadow(
            color: Color(0x1E000000),
            blurRadius: 18,
            offset: Offset(0, 8),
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
        ],
      ),
    );
  }
}

class _DeviceMorePopover extends StatelessWidget {
  const _DeviceMorePopover({
    required this.isFavorite,
    required this.hasWakeMac,
    required this.onToggleFavorite,
    required this.onWake,
    required this.onRename,
    required this.onDelete,
  });

  final bool isFavorite;
  final bool hasWakeMac;
  final VoidCallback onToggleFavorite;
  final VoidCallback onWake;
  final VoidCallback onRename;
  final VoidCallback onDelete;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    return Container(
      width: 164,
      padding: const EdgeInsets.symmetric(vertical: 6),
      decoration: BoxDecoration(
        color: tokens.workspaceBg,
        borderRadius: BorderRadius.circular(10),
        border: Border.all(color: tokens.border),
        boxShadow: const [
          BoxShadow(
            color: Color(0x1E000000),
            blurRadius: 18,
            offset: Offset(0, 8),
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
    final fg = widget.destructive ? tokens.danger : tokens.textPrimary;
    return MouseRegion(
      cursor: SystemMouseCursors.click,
      onEnter: (_) => setState(() => _hovered = true),
      onExit: (_) => setState(() => _hovered = false),
      child: GestureDetector(
        onTap: widget.onTap,
        child: Container(
          height: 32,
          margin: const EdgeInsets.symmetric(horizontal: 6),
          padding: const EdgeInsets.symmetric(horizontal: 8),
          decoration: BoxDecoration(
            color: _hovered ? tokens.sidebarHoverBg : const Color(0x00000000),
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
