import 'dart:async';

import 'package:flutter/foundation.dart'
    show TargetPlatform, defaultTargetPlatform;
import 'package:flutter/gestures.dart'
    show SerialTapGestureRecognizer, kPrimaryButton;
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:window_manager/window_manager.dart';

import '../../core/farlink_controller.dart';
import '../../core/farlink_models.dart';
import '../../core/native_bridge.dart';
import '../../theme/farlink_theme.dart';
import 'device_sessions.dart';
import '../session/floating_ball.dart';
import '../widgets/device_platform_icon.dart';
import '../widgets/home_icon.dart';
import '../widgets/windows_home_svg.dart';
import 'home_devices_provider.dart';
import 'incoming_sessions_button.dart';
import 'windows_home_layout.dart';

bool get _windows => WindowsHome.enabled;
bool get _isMacOS => defaultTargetPlatform == TargetPlatform.macOS;

// Keep the full 36 pt hit target around the 34 pt macOS highlight.
EdgeInsets? get _rowMargin => _windows
    ? const EdgeInsets.symmetric(vertical: 2)
    : _isMacOS
    ? const EdgeInsets.symmetric(vertical: 1)
    : null;

EdgeInsets _rowPadding({bool settings = false}) {
  if (_isMacOS) return EdgeInsets.only(left: settings ? 8 : 18, right: 10);
  if (_windows) return const EdgeInsets.only(right: 12);
  return const EdgeInsets.symmetric(horizontal: 10);
}

extension _SidebarStyle on FarlinkTokens {
  bool get _windowsLight =>
      _windows && sidebarBg == FarlinkTokens.light.sidebarBg;
  Color get _selectionBar =>
      _windowsLight && brandBlue == FarlinkTokens.light.brandBlue
      ? const Color(0xFF3A7BFC)
      : brandBlue;
  bool get _macLight => _isMacOS && sidebarBg == FarlinkTokens.light.sidebarBg;

  TextStyle _labelStyle({
    bool header = false,
    bool selected = false,
    bool online = true,
  }) {
    final color = online || (selected && !_windows)
        ? textPrimary
        : _windowsLight
        ? const Color(0xFF626364)
        : textSecondary;
    if (_isMacOS || _windows) {
      return TextStyle(
        fontSize: 14,
        height: 20 / 14,
        fontWeight: FontWeight.w400,
        color: color,
      );
    }
    return TextStyle(
      fontSize: header ? 13.5 : 13,
      fontWeight: header || selected ? FontWeight.w500 : FontWeight.w400,
      color: color,
    );
  }

  BoxDecoration _rowDecoration({required bool hovered, bool selected = false}) {
    final hover = _windowsLight
        ? const Color(0xFFEBEEF0)
        : _macLight
        ? const Color(0xFFECECEC)
        : sidebarHoverBg;
    final selection = _windowsLight
        ? const Color(0xFFE4E9EB)
        : _macLight
        ? const Color(0xFFDFDFDF)
        : sidebarSelectedBg;
    return BoxDecoration(
      color: selected
          ? selection
          : hovered
          ? hover
          : hover.withValues(alpha: 0),
      borderRadius: _isMacOS
          ? const BorderRadius.all(Radius.circular(5))
          : farlinkButtonRadius,
    );
  }
}

/// Left collapsible navigation tree faithfully matching `01-home.png` &
/// `06-all-devices.png`:
/// - Flat sidebar with top clearance for macOS traffic lights
/// - Collapsible `我的设备` tree with live status dots + blue/gray rounded
///   platform tiles + `全部设备`
/// - Collapsible `远程协助` tree with `开始协助` + `收藏设备`
class SplitHomeSidebar extends ConsumerWidget {
  const SplitHomeSidebar({
    super.key,
    required this.onOpenSettings,
    required this.onOpenDevice,
    this.incomingBanner,
  });

  final VoidCallback onOpenSettings;
  final ValueChanged<DeviceEntry> onOpenDevice;
  final Widget? incomingBanner;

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
        icon: HomeGlyph.myDevices,
        label: '我的设备',
        expanded: state.myDevicesExpanded,
        onTap: ctrl.toggleMyDevicesExpanded,
      ),
      if (!_isMacOS && !_windows && state.myDevicesExpanded)
        const SizedBox(height: 2),
    ];
    final trailing = <Widget>[
      if (state.myDevicesExpanded)
        _SidebarNavRow(
          key: const ValueKey('all-devices'),
          leading: const HomeIcon(HomeGlyph.allDevices, size: 20),
          label: '全部设备',
          selected: state.section == HomeSection.allDevices,
          onTap: () => ctrl.selectSection(HomeSection.allDevices),
        ),
      if (!_isMacOS && !_windows) const SizedBox(height: 14),
      _SectionTreeHeader(
        key: const ValueKey('remote-assist'),
        icon: HomeGlyph.assistance,
        label: '远程协助',
        expanded: state.remoteAssistExpanded,
        onTap: ctrl.toggleRemoteAssistExpanded,
      ),
      if (state.remoteAssistExpanded) ...[
        if (!_isMacOS && !_windows) const SizedBox(height: 2),
        _SidebarNavRow(
          key: const ValueKey('start-assist'),
          leading: const HomeIcon(HomeGlyph.startAssist, size: 20),
          label: '开始协助',
          selected: state.section == HomeSection.remoteAssist,
          onTap: () => ctrl.selectSection(HomeSection.remoteAssist),
        ),
        _SidebarNavRow(
          key: const ValueKey('favorites'),
          leading: const HomeIcon(HomeGlyph.favorites, size: 20),
          label: '收藏设备',
          selected: state.section == HomeSection.favorites,
          onTap: () => ctrl.selectSection(HomeSection.favorites),
        ),
      ],
    ];
    final trailingStart = leading.length + devices.length;
    Map<String, int>? indices;

    return Container(
      width: _windows
          ? WindowsHome.sidebar
          : _isMacOS
          ? 240
          : 224,
      decoration: BoxDecoration(
        color: _windows
            ? WindowsHome.chrome(tokens)
            : tokens._macLight
            ? const Color(0xFFF8F8F8)
            : tokens.sidebarBg,
        border: _isMacOS || _windows
            ? null
            : Border(right: BorderSide(color: tokens.separator)),
      ),
      child: Column(
        children: [
          // Top drag region + room for macOS traffic lights or Windows/Linux brand
          _isMacOS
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
                    height: _windows ? WindowsHome.caption : 54,
                    width: double.infinity,
                    padding: EdgeInsets.symmetric(
                      horizontal: _windows ? 11 : 16,
                    ),
                    alignment: Alignment.centerLeft,
                    child: Row(
                      children: [
                        FarlinkAppIconBadge(
                          size: _windows ? 22 : 26,
                          borderRadius: _windows ? 6 : 7,
                        ),
                        SizedBox(width: _windows ? 5 : 9),
                        Text(
                          'Farlink',
                          style: TextStyle(
                            fontSize: _windows ? 12 : 15,
                            fontWeight: _windows
                                ? FontWeight.w500
                                : FontWeight.w700,
                            letterSpacing: 0.2,
                            color: tokens.textPrimary,
                          ),
                        ),
                      ],
                    ),
                  ),
                ),
          if (!state.mobileViewer)
            incomingBanner ?? const IncomingSessionsButton(),
          Expanded(
            child: ListView.builder(
              padding: _windows
                  ? const EdgeInsets.fromLTRB(4, 6, 4, 6)
                  : EdgeInsets.symmetric(horizontal: _isMacOS ? 8 : 10),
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
                  onDoubleClick: () {
                    final current = ref.read(farlinkControllerProvider);
                    final selected = ref.read(homeSelectedDeviceProvider);
                    if (current.section == HomeSection.deviceDetail &&
                        current.selectedDeviceId == d.id &&
                        selected != null &&
                        selected.id == d.id) {
                      onOpenDevice(selected);
                    } else {
                      ctrl.selectDevice(d.id);
                    }
                  },
                );
              },
            ),
          ),
          // Keep settings pinned below the scrollable tree.
          if (!state.mobileViewer)
            Container(
              decoration: _windows
                  ? BoxDecoration(
                      border: Border(
                        top: BorderSide(
                          color: tokens._windowsLight
                              ? const Color(0xFFE4E9EB)
                              : tokens.textMuted.withValues(alpha: .14),
                        ),
                      ),
                    )
                  : null,
              padding: _windows
                  ? const EdgeInsets.fromLTRB(4, 7, 4, 7)
                  : _isMacOS
                  ? const EdgeInsets.fromLTRB(8, 4, 8, 12)
                  : const EdgeInsets.fromLTRB(10, 4, 10, 12),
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

mixin _SidebarPointer<T extends StatefulWidget> on State<T> {
  bool _hovered = false;

  Widget _target(Widget Function(bool hovered) builder) {
    if (_windows) {
      return WindowsHomeFeedback(
        builder: (state) => Opacity(
          opacity: state == WidgetState.pressed ? .6 : 1,
          child: builder(state != null),
        ),
      );
    }
    return MouseRegion(
      cursor: SystemMouseCursors.click,
      onEnter: (_) => setState(() => _hovered = true),
      onExit: (_) => setState(() => _hovered = false),
      child: builder(_hovered),
    );
  }
}

class _SectionTreeHeader extends StatefulWidget {
  const _SectionTreeHeader({
    super.key,
    required this.icon,
    required this.label,
    required this.expanded,
    required this.onTap,
  });

  final HomeGlyph icon;
  final String label;
  final bool expanded;
  final VoidCallback onTap;

  @override
  State<_SectionTreeHeader> createState() => _SectionTreeHeaderState();
}

class _SectionTreeHeaderState extends State<_SectionTreeHeader>
    with _SidebarPointer<_SectionTreeHeader> {
  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    return _target(
      (hovered) => GestureDetector(
        behavior: _isMacOS || _windows ? HitTestBehavior.opaque : null,
        onTap: widget.onTap,
        child: Container(
          height: _windows ? 36 : 34,
          margin: _rowMargin,
          padding: _windows
              ? const EdgeInsets.only(left: 12, right: 10)
              : const EdgeInsets.symmetric(horizontal: 8),
          decoration: tokens._rowDecoration(hovered: hovered),
          child: Row(
            children: [
              HomeIcon(
                widget.icon,
                windowsAsset: widget.icon == HomeGlyph.myDevices
                    ? 'my_device'
                    : 'remote_assist',
                size: _windows ? 20 : 18,
                color: _windows ? WindowsHome.ink(tokens) : tokens.textPrimary,
              ),
              SizedBox(
                width: _windows
                    ? 8
                    : _isMacOS
                    ? 7
                    : 9,
              ),
              Expanded(
                child: Text(
                  widget.label,
                  maxLines: _isMacOS || _windows ? 1 : null,
                  overflow: _isMacOS ? TextOverflow.ellipsis : null,
                  style: tokens._labelStyle(header: true),
                ),
              ),
              AnimatedRotation(
                turns: widget.expanded ? 0.0 : -0.5,
                duration: farlinkButtonFeedback,
                curve: Curves.easeOutCubic,
                child: SizedBox.square(
                  dimension: _windows
                      ? 20
                      : _isMacOS
                      ? 12
                      : 13,
                  child: Center(
                    child: HomeIcon(
                      HomeGlyph.up,
                      windowsAsset: 'icon_chevron',
                      size: _windows ? 20 : 4.5,
                      width: _windows ? 20 : 8,
                      color: _windows
                          ? WindowsHome.ink(tokens)
                          : tokens.textPrimary,
                    ),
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

class _SidebarDeviceRow extends StatefulWidget {
  const _SidebarDeviceRow({
    super.key,
    required this.device,
    required this.selected,
    required this.onTap,
    required this.onDoubleClick,
  });

  final DeviceEntry device;
  final bool selected;
  final VoidCallback onTap;
  final VoidCallback onDoubleClick;

  @override
  State<_SidebarDeviceRow> createState() => _SidebarDeviceRowState();
}

class _SidebarDeviceRowState extends State<_SidebarDeviceRow>
    with _SidebarPointer<_SidebarDeviceRow> {
  Widget _onlinePoint(FarlinkTokens tokens) {
    final dot = Container(
      width: 6,
      height: 6,
      decoration: BoxDecoration(
        shape: BoxShape.circle,
        color: _windows
            ? const Color(0xFF33DD36)
            : tokens._macLight
            ? const Color(0xFF42D839)
            : tokens.onlineGreen,
      ),
    );
    if (!_windows) return dot;
    return WindowsHomeSvg(
      'online_point',
      width: 8,
      height: 8,
      fallback: Center(child: dot),
    );
  }

  Widget _deviceGesture(Widget child) {
    if (!_isMacOS && !_windows) {
      return GestureDetector(onTap: widget.onTap, child: child);
    }
    // A competing double-tap recognizer would delay every single selection.
    // Count completed primary clicks on this device's keyed row instead.
    return Semantics(
      onTap: widget.onTap,
      child: RawGestureDetector(
        behavior: HitTestBehavior.opaque,
        excludeFromSemantics: true,
        gestures: {
          SerialTapGestureRecognizer:
              GestureRecognizerFactoryWithHandlers<SerialTapGestureRecognizer>(
                () => SerialTapGestureRecognizer(
                  allowedButtonsFilter: (buttons) => buttons == kPrimaryButton,
                ),
                (recognizer) {
                  recognizer.onSerialTapUp = (tap) {
                    if (tap.count == 2) {
                      widget.onDoubleClick();
                    } else {
                      widget.onTap();
                    }
                  };
                },
              ),
        },
        child: child,
      ),
    );
  }

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    final d = widget.device;
    final activeOnline = d.online || d.connected || (d.lan && !d.presenceKnown);

    return Padding(
      padding: _isMacOS || _windows
          ? EdgeInsets.zero
          : const EdgeInsets.only(bottom: 2),
      child: _target(
        (hovered) => _deviceGesture(
          AnimatedContainer(
            duration: _windows ? Duration.zero : farlinkButtonFeedback,
            height: _isMacOS ? 34 : 36,
            margin: _rowMargin,
            padding: _rowPadding(),
            decoration: tokens._rowDecoration(
              hovered: hovered,
              selected: widget.selected,
            ),
            child: Row(
              children: [
                if (_windows) ...[
                  Container(
                    width: 4,
                    height: widget.selected ? 16 : 0,
                    decoration: BoxDecoration(
                      color: widget.selected
                          ? tokens._selectionBar
                          : tokens._selectionBar.withValues(alpha: 0),
                      borderRadius: BorderRadius.circular(2),
                    ),
                  ),
                  const SizedBox(width: 16),
                ],
                SizedBox(
                  width: 12,
                  child: activeOnline
                      ? Center(child: _onlinePoint(tokens))
                      : null,
                ),
                SizedBox(
                  width: _windows
                      ? 6
                      : _isMacOS
                      ? 5
                      : 4,
                ),
                PlatformRoundedTile(device: d, size: 20, active: activeOnline),
                SizedBox(
                  width: _windows
                      ? 12
                      : _isMacOS
                      ? 8
                      : 9,
                ),
                Expanded(
                  child: Text(
                    d.displayName.isNotEmpty ? d.displayName : d.id,
                    maxLines: _isMacOS || _windows ? 1 : null,
                    overflow: TextOverflow.ellipsis,
                    style: tokens._labelStyle(
                      selected: widget.selected,
                      online: activeOnline,
                    ),
                  ),
                ),
                ControlledBadge(d),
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

class _SidebarNavRowState extends State<_SidebarNavRow>
    with _SidebarPointer<_SidebarNavRow> {
  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    return Padding(
      padding: _isMacOS || _windows
          ? EdgeInsets.zero
          : const EdgeInsets.only(bottom: 2),
      child: _target(
        (hovered) => GestureDetector(
          behavior: _isMacOS || _windows ? HitTestBehavior.opaque : null,
          onTap: widget.onTap,
          child: AnimatedContainer(
            duration: _windows ? Duration.zero : farlinkButtonFeedback,
            height: _isMacOS ? 34 : 36,
            margin: _rowMargin,
            padding: _rowPadding(),
            decoration: tokens._rowDecoration(
              hovered: hovered,
              selected: widget.selected,
            ),
            child: Row(
              children: [
                if (_windows) ...[
                  Container(
                    width: 4,
                    height: widget.selected ? 16 : 0,
                    decoration: BoxDecoration(
                      color: widget.selected
                          ? tokens._selectionBar
                          : tokens._selectionBar.withValues(alpha: 0),
                      borderRadius: BorderRadius.circular(2),
                    ),
                  ),
                  const SizedBox(width: 34),
                ] else
                  SizedBox(width: _isMacOS ? 17 : 16),
                SizedBox.square(
                  dimension: 20,
                  child: Center(child: widget.leading),
                ),
                SizedBox(
                  width: _windows
                      ? 12
                      : _isMacOS
                      ? 8
                      : 9,
                ),
                Expanded(
                  child: Text(
                    widget.label,
                    maxLines: _isMacOS || _windows ? 1 : null,
                    overflow: TextOverflow.ellipsis,
                    style: tokens._labelStyle(selected: widget.selected),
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
  const _SidebarSettingsRow({required this.selected, required this.onTap});

  final bool selected;
  final VoidCallback onTap;

  @override
  State<_SidebarSettingsRow> createState() => _SidebarSettingsRowState();
}

class _SidebarSettingsRowState extends State<_SidebarSettingsRow>
    with _SidebarPointer<_SidebarSettingsRow> {
  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    return _target(
      (hovered) => GestureDetector(
        behavior: _isMacOS || _windows ? HitTestBehavior.opaque : null,
        onTap: widget.onTap,
        child: AnimatedContainer(
          duration: _windows ? Duration.zero : farlinkButtonFeedback,
          height: _isMacOS ? 34 : 36,
          margin: _rowMargin,
          padding: _rowPadding(settings: true),
          decoration: tokens._rowDecoration(
            hovered: hovered,
            selected: widget.selected,
          ),
          child: Row(
            children: [
              if (_windows) ...[
                Container(
                  width: 4,
                  height: 16,
                  decoration: BoxDecoration(
                    color: widget.selected
                        ? tokens._selectionBar
                        : tokens._selectionBar.withValues(alpha: 0),
                    borderRadius: BorderRadius.circular(2),
                  ),
                ),
                const SizedBox(width: 8),
              ],
              HomeIcon(
                widget.selected
                    ? HomeGlyph.settingsSelected
                    : HomeGlyph.settings,
                size: _windows
                    ? 20
                    : _isMacOS
                    ? 18
                    : 17,
                color: _windows
                    ? WindowsHome.ink(tokens)
                    : widget.selected
                    ? tokens._selectionBar
                    : tokens.textPrimary,
                windowsAsset: 'setting',
              ),
              SizedBox(
                width: _windows
                    ? 8
                    : _isMacOS
                    ? 7
                    : 9,
              ),
              Expanded(
                child: Text(
                  '设置',
                  maxLines: _isMacOS || _windows ? 1 : null,
                  overflow: TextOverflow.ellipsis,
                  style: tokens._labelStyle(selected: widget.selected),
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
    required this.device,
    required this.size,
    required this.active,
  });

  final DeviceEntry device;
  final double size;
  final bool active;

  @override
  Widget build(BuildContext context) {
    final mobile = HomeIcon.isMobile(context);
    final osVersion = device.osVersion;
    final BoxDecoration decoration;
    if (mobile) {
      final tokens = FarlinkTokens.of(context);
      decoration = BoxDecoration(
        color: active ? tokens.tileBlue : tokens.tileGray,
        borderRadius: BorderRadius.circular(size * 0.22),
      );
    } else {
      final platform = _windows && device.platform.toLowerCase() == 'androidtv'
          ? 'tv'
          : DevicePlatformIcon.normalizePlatform(
              device.platform,
              osVersion: osVersion,
            );
      final glyph = HomeIcon.platformGlyph(
        platform,
        online: active,
        size: size,
      );
      if (glyph != null) return HomeIcon(glyph, size: size);

      // Match the UU tile behind the Windows 10 panes and unknown-platform monitor.
      decoration = BoxDecoration(
        gradient: LinearGradient(
          begin: Alignment.topCenter,
          end: Alignment.bottomCenter,
          colors: active
              ? const [Color(0xFF4992FF), Color(0xFF1E75F6)]
              : const [Color(0xFFB4B4B9), Color(0xFFA6A6AB)],
        ),
        borderRadius: BorderRadius.circular(size * 0.2),
      );
    }
    return Container(
      width: size,
      height: size,
      decoration: decoration,
      child: Center(
        child: DevicePlatformIcon(
          platform: device.platform,
          osVersion: osVersion,
          size: size * (mobile ? 0.56 : 0.68),
          color: const Color(0xFFFFFFFF),
        ),
      ),
    );
  }
}
