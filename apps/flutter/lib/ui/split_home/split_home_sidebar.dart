import 'dart:async';
import 'dart:io';

import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';
import 'package:window_manager/window_manager.dart';

import '../../core/farlink_controller.dart';
import '../../core/farlink_models.dart';
import '../../core/native_bridge.dart';
import '../../theme/farlink_theme.dart';
import '../session/floating_ball.dart';
import 'home_devices_provider.dart';
import 'incoming_sessions_button.dart';

/// Left collapsible navigation tree faithfully matching `01-home.png` &
/// `06-all-devices.png`:
/// - Flat `#F6F6F6` sidebar, top clearance for macOS traffic lights
/// - Collapsible `我的设备` tree with live status dots + blue/gray rounded
///   platform tiles + `全部设备`
/// - Collapsible `远程协助` tree with `开始协助` + `收藏设备`
class SplitHomeSidebar extends ConsumerWidget {
  const SplitHomeSidebar({
    super.key,
    required this.onOpenSettings,
  });

  final VoidCallback onOpenSettings;

  @override
  Widget build(BuildContext context, WidgetRef ref) {
    final state = ref.watch(
      farlinkControllerProvider.select(
        (value) => (
          section: value.section,
          myDevicesExpanded: value.myDevicesExpanded,
          remoteAssistExpanded: value.remoteAssistExpanded,
          mobileViewer: value.mobileViewer,
        ),
      ),
    );
    final ctrl = ref.read(farlinkControllerProvider.notifier);
    final tokens = FarlinkTokens.of(context);
    final devices = state.myDevicesExpanded
        ? ref.watch(homeDeviceListProvider)
        : const <DeviceEntry>[];
    final selectedDevId =
        state.myDevicesExpanded && state.section == HomeSection.deviceDetail
        ? ref.watch(homeSelectedDeviceProvider)?.id
        : null;

    final leading = <Widget>[
      _SectionTreeHeader(
        key: const ValueKey('my-devices'),
        icon: LucideIcons.monitorSmartphone,
        label: '我的设备',
        expanded: state.myDevicesExpanded,
        onTap: ctrl.toggleMyDevicesExpanded,
      ),
      if (state.myDevicesExpanded) const SizedBox(height: 2),
    ];
    final trailing = <Widget>[
      if (state.myDevicesExpanded)
        _SidebarNavRow(
          key: const ValueKey('all-devices'),
          leading: _FourDotAllDevicesIcon(
            primary: tokens.tileBlue,
            secondary: tokens.tileBlue.withValues(alpha: 0.45),
          ),
          label: '全部设备',
          selected: state.section == HomeSection.allDevices,
          onTap: () => ctrl.selectSection(HomeSection.allDevices),
        ),
      const SizedBox(height: 14),
      _SectionTreeHeader(
        key: const ValueKey('remote-assist'),
        icon: LucideIcons.scan,
        label: '远程协助',
        expanded: state.remoteAssistExpanded,
        onTap: ctrl.toggleRemoteAssistExpanded,
      ),
      if (state.remoteAssistExpanded) ...[
        const SizedBox(height: 2),
        _SidebarNavRow(
          key: const ValueKey('start-assist'),
          leading: _SmallTileIcon(
            color: tokens.tileBlue,
            icon: LucideIcons.radio,
          ),
          label: '开始协助',
          selected: state.section == HomeSection.remoteAssist,
          onTap: () => ctrl.selectSection(HomeSection.remoteAssist),
        ),
        _SidebarNavRow(
          key: const ValueKey('favorites'),
          leading: _SmallTileIcon(
            color: tokens.tileBlue,
            icon: LucideIcons.bookmark,
          ),
          label: '收藏设备',
          selected: state.section == HomeSection.favorites,
          onTap: () => ctrl.selectSection(HomeSection.favorites),
        ),
      ],
    ];
    final trailingStart = leading.length + devices.length;
    Map<String, int>? indices;

    return Container(
      width: 224,
      decoration: BoxDecoration(
        color: tokens.sidebarBg,
        border: Border(right: BorderSide(color: tokens.separator)),
      ),
      child: Column(
        children: [
          // Top drag region + room for macOS traffic lights or Windows/Linux brand
          Platform.isMacOS
              ? GestureDetector(
                  behavior: HitTestBehavior.translucent,
                  onPanStart: (_) =>
                      unawaited(FarlinkNativeBridge.startMainWindowDrag()),
                  onDoubleTap: () =>
                      unawaited(FarlinkNativeBridge.zoomMainWindow()),
                  child: const SizedBox(height: 52, width: double.infinity),
                )
              : DragToMoveArea(
                  child: Container(
                    height: 54,
                    width: double.infinity,
                    padding: const EdgeInsets.symmetric(horizontal: 16),
                    alignment: Alignment.centerLeft,
                    child: Row(
                      children: [
                        Container(
                          width: 26,
                          height: 26,
                          decoration: BoxDecoration(
                            color: tokens.brandBlue,
                            borderRadius: BorderRadius.circular(7),
                          ),
                          child: Center(
                            child: FarlinkLogoMark(
                              size: 16,
                              color: tokens.onBrand,
                            ),
                          ),
                        ),
                        const SizedBox(width: 9),
                        Text(
                          'Farlink',
                          style: TextStyle(
                            fontSize: 15,
                            fontWeight: FontWeight.w700,
                            letterSpacing: 0.2,
                            color: tokens.textPrimary,
                          ),
                        ),
                      ],
                    ),
                  ),
                ),
          if (!state.mobileViewer) const IncomingSessionsButton(),
          Expanded(
            child: ListView.builder(
              padding: const EdgeInsets.symmetric(horizontal: 10),
              itemCount: trailingStart + trailing.length,
              findChildIndexCallback: (key) {
                if (key is _SidebarDeviceKey) {
                  final oldIndex = key.index;
                  // Presence and selection changes normally leave order intact.
                  if (oldIndex < devices.length &&
                      devices[oldIndex].id == key.value) {
                    return leading.length + oldIndex;
                  }
                  final index = (indices ??= {
                    for (var i = 0; i < devices.length; i++) devices[i].id: i,
                  })[key.value];
                  return index == null ? null : leading.length + index;
                }
                final before = leading.indexWhere(
                  (widget) => widget.key == key,
                );
                if (before != -1) return before;
                final after = trailing.indexWhere(
                  (widget) => widget.key == key,
                );
                return after == -1 ? null : trailingStart + after;
              },
              itemBuilder: (context, index) {
                if (index < leading.length) return leading[index];
                if (index >= trailingStart) {
                  return trailing[index - trailingStart];
                }
                final deviceIndex = index - leading.length;
                final d = devices[deviceIndex];
                return _SidebarDeviceRow(
                  key: _SidebarDeviceKey(d.id, deviceIndex),
                  device: d,
                  selected: selectedDevId == d.id,
                  onTap: () => ctrl.selectDevice(d.id),
                );
              },
            ),
          ),
          // Unified Windows-style sidebar-bottom Settings entry across desktop platforms (`13-win-settings-general.png`).
          if (!state.mobileViewer)
            Padding(
              padding: const EdgeInsets.fromLTRB(10, 4, 10, 12),
              child: _SidebarSettingsRow(
                selected: state.section == HomeSection.settings,
                onTap: onOpenSettings,
              ),
            ),
        ],
      ),
    );
  }
}

// Only the inherited value (device ID) is part of equality; the old index
// lets same-order updates locate a mounted row without scanning the list.
class _SidebarDeviceKey extends ValueKey<String> {
  const _SidebarDeviceKey(super.value, this.index);
  final int index;
}

class _SectionTreeHeader extends StatefulWidget {
  const _SectionTreeHeader({
    super.key,
    required this.icon,
    required this.label,
    required this.expanded,
    required this.onTap,
  });

  final IconData icon;
  final String label;
  final bool expanded;
  final VoidCallback onTap;

  @override
  State<_SectionTreeHeader> createState() => _SectionTreeHeaderState();
}

class _SectionTreeHeaderState extends State<_SectionTreeHeader> {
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
          height: 34,
          padding: const EdgeInsets.symmetric(horizontal: 8),
          decoration: BoxDecoration(
            color: _hovered
                ? tokens.sidebarHoverBg
                : tokens.sidebarHoverBg.withValues(alpha: 0),
            borderRadius: BorderRadius.circular(7),
          ),
          child: Row(
            children: [
              Icon(widget.icon, size: 16, color: tokens.textPrimary),
              const SizedBox(width: 9),
              Expanded(
                child: Text(
                  widget.label,
                  style: TextStyle(
                    fontSize: 13.5,
                    fontWeight: FontWeight.w500,
                    color: tokens.textPrimary,
                  ),
                ),
              ),
              AnimatedRotation(
                turns: widget.expanded ? 0.5 : 0.0,
                duration: const Duration(milliseconds: 160),
                curve: Curves.easeOutCubic,
                child: Icon(
                  LucideIcons.chevronDown,
                  size: 13,
                  color: tokens.textMuted,
                ),
              ),
            ],
          ),
        ),
      ),
    );
  }
}

class _SidebarDeviceRow extends StatefulWidget {
  const _SidebarDeviceRow({
    super.key,
    required this.device,
    required this.selected,
    required this.onTap,
  });

  final DeviceEntry device;
  final bool selected;
  final VoidCallback onTap;

  @override
  State<_SidebarDeviceRow> createState() => _SidebarDeviceRowState();
}

class _SidebarDeviceRowState extends State<_SidebarDeviceRow> {
  bool _hovered = false;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    final d = widget.device;
    final activeOnline =
        d.online || d.connected || (d.lan && !d.presenceKnown);

    return Padding(
      padding: const EdgeInsets.only(bottom: 2),
      child: MouseRegion(
        cursor: SystemMouseCursors.click,
        onEnter: (_) => setState(() => _hovered = true),
        onExit: (_) => setState(() => _hovered = false),
        child: GestureDetector(
          onTap: widget.onTap,
          child: AnimatedContainer(
            duration: const Duration(milliseconds: 90),
            height: 36,
            padding: EdgeInsets.only(
              left: Platform.isWindows ? 4 : 10,
              right: 10,
            ),
            decoration: BoxDecoration(
              color: widget.selected
                  ? tokens.sidebarSelectedBg
                  : _hovered
                      ? tokens.sidebarHoverBg
                      : tokens.sidebarHoverBg.withValues(alpha: 0),
              borderRadius: BorderRadius.circular(7),
            ),
            child: Row(
              children: [
                if (Platform.isWindows) ...[
                  Container(
                    width: 3,
                    height: widget.selected ? 16 : 0,
                    decoration: BoxDecoration(
                      color: widget.selected
                          ? tokens.brandBlue
                          : tokens.brandBlue.withValues(alpha: 0),
                      borderRadius: BorderRadius.circular(2),
                    ),
                  ),
                  const SizedBox(width: 7),
                ],
                SizedBox(
                  width: 12,
                  child: activeOnline
                      ? Center(
                          child: Container(
                            width: 6,
                            height: 6,
                            decoration: BoxDecoration(
                              shape: BoxShape.circle,
                              color: tokens.onlineGreen,
                            ),
                          ),
                        )
                      : null,
                ),
                const SizedBox(width: 4),
                PlatformRoundedTile(
                  platform: d.platform,
                  size: 21,
                  active: activeOnline,
                ),
                const SizedBox(width: 9),
                Expanded(
                  child: Text(
                    d.displayName.isNotEmpty ? d.displayName : d.id,
                    overflow: TextOverflow.ellipsis,
                    style: TextStyle(
                      fontSize: 13,
                      fontWeight:
                          widget.selected ? FontWeight.w500 : FontWeight.w400,
                      color: activeOnline || widget.selected
                          ? tokens.textPrimary
                          : tokens.textSecondary,
                    ),
                  ),
                ),
              ],
            ),
          ),
        ),
      ),
    );
  }
}

class _SidebarNavRow extends StatefulWidget {
  const _SidebarNavRow({
    super.key,
    required this.leading,
    required this.label,
    required this.selected,
    required this.onTap,
  });

  final Widget leading;
  final String label;
  final bool selected;
  final VoidCallback onTap;

  @override
  State<_SidebarNavRow> createState() => _SidebarNavRowState();
}

class _SidebarNavRowState extends State<_SidebarNavRow> {
  bool _hovered = false;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    return Padding(
      padding: const EdgeInsets.only(bottom: 2),
      child: MouseRegion(
        cursor: SystemMouseCursors.click,
        onEnter: (_) => setState(() => _hovered = true),
        onExit: (_) => setState(() => _hovered = false),
        child: GestureDetector(
          onTap: widget.onTap,
          child: AnimatedContainer(
            duration: const Duration(milliseconds: 90),
            height: 36,
            padding: EdgeInsets.only(
              left: Platform.isWindows ? 4 : 10,
              right: 10,
            ),
            decoration: BoxDecoration(
              color: widget.selected
                  ? tokens.sidebarSelectedBg
                  : _hovered
                      ? tokens.sidebarHoverBg
                      : tokens.sidebarHoverBg.withValues(alpha: 0),
              borderRadius: BorderRadius.circular(7),
            ),
            child: Row(
              children: [
                if (Platform.isWindows) ...[
                  Container(
                    width: 3,
                    height: widget.selected ? 16 : 0,
                    decoration: BoxDecoration(
                      color: widget.selected
                          ? tokens.brandBlue
                          : tokens.brandBlue.withValues(alpha: 0),
                      borderRadius: BorderRadius.circular(2),
                    ),
                  ),
                  const SizedBox(width: 23),
                ] else
                  const SizedBox(width: 16),
                SizedBox(width: 21, height: 21, child: Center(child: widget.leading)),
                const SizedBox(width: 9),
                Expanded(
                  child: Text(
                    widget.label,
                    overflow: TextOverflow.ellipsis,
                    style: TextStyle(
                      fontSize: 13,
                      fontWeight:
                          widget.selected ? FontWeight.w500 : FontWeight.w400,
                      color: tokens.textPrimary,
                    ),
                  ),
                ),
              ],
            ),
          ),
        ),
      ),
    );
  }
}

class _SidebarSettingsRow extends StatefulWidget {
  const _SidebarSettingsRow({
    required this.selected,
    required this.onTap,
  });

  final bool selected;
  final VoidCallback onTap;

  @override
  State<_SidebarSettingsRow> createState() => _SidebarSettingsRowState();
}

class _SidebarSettingsRowState extends State<_SidebarSettingsRow> {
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
        child: AnimatedContainer(
          duration: const Duration(milliseconds: 90),
          height: 36,
          padding: EdgeInsets.only(
            left: Platform.isWindows ? 4 : 10,
            right: 10,
          ),
          decoration: BoxDecoration(
            color: widget.selected
                ? tokens.sidebarSelectedBg
                : _hovered
                ? tokens.sidebarHoverBg
                : tokens.sidebarHoverBg.withValues(alpha: 0),
            borderRadius: BorderRadius.circular(7),
          ),
          child: Row(
            children: [
              if (Platform.isWindows) ...[
                Container(
                  width: 3,
                  height: 16,
                  decoration: BoxDecoration(
                    color: widget.selected
                        ? tokens.brandBlue
                        : tokens.brandBlue.withValues(alpha: 0),
                    borderRadius: BorderRadius.circular(2),
                  ),
                ),
                const SizedBox(width: 9),
              ],
              Icon(
                LucideIcons.settings,
                size: 16,
                color: widget.selected
                    ? tokens.textPrimary
                    : tokens.textSecondary,
              ),
              const SizedBox(width: 9),
              Expanded(
                child: Text(
                  '设置',
                  overflow: TextOverflow.ellipsis,
                  style: TextStyle(
                    fontSize: 13,
                    fontWeight:
                        widget.selected ? FontWeight.w500 : FontWeight.w400,
                    color: tokens.textPrimary,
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

class PlatformRoundedTile extends StatelessWidget {
  const PlatformRoundedTile({
    super.key,
    required this.platform,
    required this.size,
    required this.active,
  });

  final String platform;
  final double size;
  final bool active;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    final iconData = switch (platform) {
      'macos' => LucideIcons.laptop,
      'windows' => LucideIcons.layoutGrid,
      'linux' => LucideIcons.terminal,
      'android' || 'ios' => LucideIcons.smartphone,
      _ => LucideIcons.monitor,
    };
    return Container(
      width: size,
      height: size,
      decoration: BoxDecoration(
        color: active ? tokens.tileBlue : tokens.tileGray,
        borderRadius: BorderRadius.circular(size * 0.22),
      ),
      child: Icon(
        iconData,
        size: size * 0.56,
        color: const Color(0xFFFFFFFF),
      ),
    );
  }
}

class _SmallTileIcon extends StatelessWidget {
  const _SmallTileIcon({required this.color, required this.icon});

  final Color color;
  final IconData icon;

  @override
  Widget build(BuildContext context) {
    return Container(
      width: 21,
      height: 21,
      decoration: BoxDecoration(
        color: color,
        borderRadius: BorderRadius.circular(5),
      ),
      child: Icon(icon, size: 12, color: const Color(0xFFFFFFFF)),
    );
  }
}

class _FourDotAllDevicesIcon extends StatelessWidget {
  const _FourDotAllDevicesIcon({
    required this.primary,
    required this.secondary,
  });

  final Color primary;
  final Color secondary;

  @override
  Widget build(BuildContext context) {
    return SizedBox(
      width: 16,
      height: 16,
      child: Column(
        mainAxisAlignment: MainAxisAlignment.spaceBetween,
        children: [
          Row(
            mainAxisAlignment: MainAxisAlignment.spaceBetween,
            children: [
              _dot(primary),
              _dot(secondary),
            ],
          ),
          Row(
            mainAxisAlignment: MainAxisAlignment.spaceBetween,
            children: [
              _dot(secondary),
              _dot(primary),
            ],
          ),
        ],
      ),
    );
  }

  Widget _dot(Color c) => Container(
        width: 6.5,
        height: 6.5,
        decoration: BoxDecoration(shape: BoxShape.circle, color: c),
      );
}
