import 'dart:math' as math;

import 'package:flutter/foundation.dart'
    show defaultTargetPlatform, TargetPlatform;
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';

import '../../core/farlink_controller.dart';
import '../../core/farlink_models.dart';
import '../../theme/farlink_theme.dart';
import '../widgets/home_icon.dart';
import '../widgets/windows_home_svg.dart';
import 'device_sessions.dart';
import 'android_widgets.dart';
import 'home_devices_provider.dart';
import 'partner_target.dart';
import 'split_home_sidebar.dart';
import 'windows_home_layout.dart';

bool get _isMacOS => defaultTargetPlatform == TargetPlatform.macOS;
double _deviceCardHeight(bool macOS) =>
    macOS || WindowsHome.enabled ? 56.0 : 62.0;

/// Collapsible groups of computers and mobile devices, with the local row first.
class AllDevicesPage extends ConsumerStatefulWidget {
  const AllDevicesPage({
    super.key,
    required this.onShowDeviceInfo,
    required this.onOpenDevice,
    this.onConnectAndroid,
    this.onEditPreferences,
  });

  final void Function(DeviceEntry device, bool isLocal) onShowDeviceInfo;
  final void Function(DeviceEntry device) onOpenDevice;
  final ValueChanged<DeviceEntry>? onConnectAndroid;
  final void Function(DeviceEntry device)? onEditPreferences;

  @override
  ConsumerState<AllDevicesPage> createState() => _AllDevicesPageState();
}

class _AllDevicesPageState extends ConsumerState<AllDevicesPage> {
  bool _computersExpanded = true;
  bool _mobileExpanded = true;
  bool _showGuide = true;

  // Phone rows must not select a computer from homeDeviceListProvider.
  void _openDevice(DeviceEntry device) {
    if (device.platform == 'android' && widget.onConnectAndroid != null) {
      widget.onConnectAndroid!(device);
    } else if (device.platform == 'ios' || device.platform == 'android') {
      widget.onShowDeviceInfo(device, false);
    } else {
      widget.onOpenDevice(device);
    }
  }

  @override
  Widget build(BuildContext context) {
    final local = ref.watch(
      farlinkControllerProvider.select((value) {
        final device = value.snapshot.local;
        return (
          deviceId: device.deviceId,
          hostName: device.hostName,
          platform: device.platform,
          deviceInfoJson: device.deviceInfoJson,
          lanEndpoint: device.lanListening
              ? (device.lanAddress, device.lanPort)
              : null,
        );
      }),
    );
    final lan = local.lanEndpoint;
    final localEntry = DeviceEntry(
      id: local.deviceId.isNotEmpty ? local.deviceId : 'local',
      displayName: local.platform == 'android' && local.hostName.isNotEmpty
          ? local.hostName
          : local.platform == 'macos'
          ? '本机 Mac'
          : local.platform == 'windows'
          ? '本机 Windows'
          : '本机设备',
      online: true,
      presenceKnown: true,
      platform: local.platform,
      deviceInfoJson: local.deviceInfoJson,
      endpoint: lan != null ? partnerEndpoint(lan.$1, lan.$2) : '',
    );

    final all = ref.watch(allDevicesListProvider);

    if (local.platform == 'android') {
      bool mobile(DeviceEntry d) =>
          d.platform == 'android' || d.platform == 'ios';
      final s = AndroidStyle.of(context);
      final others = all.where((d) => d.id != localEntry.id);
      final handhelds = [localEntry, ...others.where(mobile)];
      final pcs = others.where((d) => !mobile(d)).toList();
      return ListView(
        padding: const EdgeInsets.fromLTRB(16, 0, 16, 24),
        children: [
          for (final (title, members) in [('手机/平板', handhelds), ('电脑', pcs)])
            if (members.isNotEmpty) ...[
              Padding(
                padding: const EdgeInsets.fromLTRB(4, 2, 0, 12),
                child: Text(
                  '$title ${members.length}',
                  style: s.text(13, color: s.secondary),
                ),
              ),
              AndroidGroup(
                indent: 54,
                children: [
                  for (final d in members)
                    AndroidRow(
                      d.displayName.isEmpty ? d.id : d.displayName,
                      leading: AndroidPlatformBadge(d, size: 28),
                      detail: identical(d, localEntry)
                          ? Container(
                              padding: const EdgeInsets.symmetric(
                                horizontal: 5,
                                vertical: 1,
                              ),
                              decoration: BoxDecoration(
                                color: s.blue.withValues(alpha: .12),
                                borderRadius: BorderRadius.circular(3),
                              ),
                              child: Text(
                                '本机',
                                style: s.text(10, color: s.blue),
                              ),
                            )
                          : null,
                      onTap: () => identical(d, localEntry)
                          ? widget.onShowDeviceInfo(d, true)
                          : _openDevice(d),
                      onLongPress: () =>
                          widget.onShowDeviceInfo(d, identical(d, localEntry)),
                    ),
                ],
              ),
              const SizedBox(height: 22),
            ],
        ],
      );
    }

    final computers = <(DeviceEntry, bool)>[
      (localEntry, true),
      for (final d in all)
        if (d.platform != 'ios' && d.platform != 'android') (d, false),
    ];
    final mobiles = <(DeviceEntry, bool)>[
      for (final d in all)
        if (d.platform == 'ios' || d.platform == 'android') (d, false),
    ];

    return LayoutBuilder(
      builder: (context, constraints) {
        final macOS = _isMacOS;
        // 40 pt on each side at the reference width, less in narrow windows.
        final gutters = WindowsHome.enabled
            ? WindowsHome.gutter(constraints.maxWidth)
            : math.max(
                macOS ? math.min(40.0, constraints.maxWidth / 12) : 38.0,
                (constraints.maxWidth - 760) / 2,
              );
        final headerGap = SliverToBoxAdapter(
          child: SizedBox(
            height: WindowsHome.enabled
                ? 4
                : macOS
                ? 8
                : 10,
          ),
        );
        return CustomScrollView(
          semanticChildCount:
              (_computersExpanded ? computers.length : 0) +
              (_mobileExpanded ? mobiles.length : 0),
          slivers: [
            SliverPadding(
              padding: EdgeInsets.fromLTRB(
                gutters,
                WindowsHome.enabled
                    ? 0
                    : macOS
                    ? 24
                    : 22,
                gutters,
                36,
              ),
              sliver: SliverMainAxisGroup(
                slivers: [
                  const SliverToBoxAdapter(child: DeviceSessions()),
                  if (WindowsHome.enabled && _showGuide)
                    SliverToBoxAdapter(
                      child: WindowsDeviceGuide(
                        onDismiss: () => setState(() => _showGuide = false),
                      ),
                    ),
                  SliverToBoxAdapter(
                    key: const ValueKey('computers-header'),
                    child: _CollapsibleGroupHeader(
                      title: '电脑',
                      count: computers.length,
                      expanded: _computersExpanded,
                      onTap: () => setState(
                        () => _computersExpanded = !_computersExpanded,
                      ),
                    ),
                  ),
                  if (_computersExpanded) ...[
                    headerGap,
                    _deviceCards(computers, key: const ValueKey('computers')),
                  ],
                  if (mobiles.isNotEmpty) ...[
                    SliverToBoxAdapter(child: SizedBox(height: macOS ? 8 : 14)),
                    SliverToBoxAdapter(
                      key: const ValueKey('mobiles-header'),
                      child: _CollapsibleGroupHeader(
                        title: '手机/平板',
                        count: mobiles.length,
                        expanded: _mobileExpanded,
                        onTap: () =>
                            setState(() => _mobileExpanded = !_mobileExpanded),
                      ),
                    ),
                    if (_mobileExpanded) ...[
                      headerGap,
                      _deviceCards(
                        mobiles,
                        key: const ValueKey('mobiles'),
                        semanticIndexOffset: _computersExpanded
                            ? computers.length
                            : 0,
                      ),
                    ],
                  ],
                ],
              ),
            ),
          ],
        );
      },
    );
  }

  Widget _deviceCards(
    List<(DeviceEntry, bool)> devices, {
    required Key key,
    int semanticIndexOffset = 0,
  }) {
    // Preserve mounted card state if the device changes order. The local row
    // is distinct even when a recent record has the same device ID.
    Map<(bool, String), int>? indices;
    final macOS = _isMacOS;
    final gap = WindowsHome.enabled
        ? WindowsHome.rowGap
        : macOS
        ? 8.0
        : 10.0;
    final padding = EdgeInsets.only(bottom: gap);
    return SliverFixedExtentList.builder(
      key: key,
      itemCount: devices.length,
      itemExtent: _deviceCardHeight(macOS) + gap,
      semanticIndexOffset: semanticIndexOffset,
      findChildIndexCallback: (key) {
        if (key is! ValueKey<(bool, String)>) return null;
        return (indices ??= {
          for (var i = 0; i < devices.length; i++)
            (devices[i].$2, devices[i].$1.id): i,
        })[key.value];
      },
      itemBuilder: (context, index) {
        final (device, isLocal) = devices[index];
        return Padding(
          key: ValueKey((isLocal, device.id)),
          padding: padding,
          child: AllDevicesCardRow._list(
            macOS: macOS,
            device: device,
            isLocal: isLocal,
            onInfo: () => widget.onShowDeviceInfo(device, isLocal),
            onEditPreferences: isLocal || widget.onEditPreferences == null
                ? null
                : () => widget.onEditPreferences!(device),
            onOpen: isLocal ? null : () => _openDevice(device),
          ),
        );
      },
    );
  }
}

class _CollapsibleGroupHeader extends StatelessWidget {
  const _CollapsibleGroupHeader({
    required this.title,
    required this.count,
    required this.expanded,
    required this.onTap,
  });

  final String title;
  final int count;
  final bool expanded;
  final VoidCallback onTap;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    final macOS = _isMacOS;
    final light =
        macOS && tokens.workspaceBg == FarlinkTokens.light.workspaceBg;
    final foreground = light ? const Color(0xFF1A1A1A) : tokens.textPrimary;
    final useUpArrow =
        (macOS || WindowsHome.enabled) && !HomeIcon.isMobile(context);
    return GestureDetector(
      onTap: onTap,
      child: MouseRegion(
        cursor: WindowsHome.enabled
            ? SystemMouseCursors.basic
            : SystemMouseCursors.click,
        child: Row(
          children: [
            // Keep a minimum hit height while allowing larger text to grow.
            if (macOS || WindowsHome.enabled)
              const SizedBox(width: 4, height: 32),
            AnimatedRotation(
              turns: WindowsHome.enabled
                  ? (expanded ? 0 : -.25)
                  : (useUpArrow ? 0.25 : 0.0) + (expanded ? 0.25 : 0.0),
              duration: farlinkButtonFeedback,
              curve: Curves.easeOutCubic,
              child: WindowsHome.enabled
                  ? HomeIcon(
                      HomeGlyph.down,
                      windowsAsset: 'group_icon',
                      size: 20,
                      color: WindowsHome.ink(tokens),
                    )
                  : useUpArrow
                  ? SizedBox.square(
                      dimension: 20,
                      child: Center(
                        child: HomeIcon(
                          HomeGlyph.up,
                          width: 12,
                          size: 6.75,
                          color: foreground,
                        ),
                      ),
                    )
                  : HomeIcon(HomeGlyph.right, size: 18, color: foreground),
            ),
            const SizedBox(width: 6),
            Text(
              title,
              style: TextStyle(
                fontSize: macOS ? 14 : 14.5,
                fontWeight: WindowsHome.enabled
                    ? FontWeight.w400
                    : macOS
                    ? FontWeight.w500
                    : FontWeight.w600,
                color: foreground,
              ),
            ),
            SizedBox(width: macOS ? 4 : 6),
            Text(
              '$count',
              style: TextStyle(
                fontSize: macOS ? 14 : 13,
                color: light ? const Color(0xFF666666) : tokens.textMuted,
              ),
            ),
          ],
        ),
      ),
    );
  }
}

class AllDevicesCardRow extends StatefulWidget {
  const AllDevicesCardRow({
    super.key,
    required this.device,
    required this.isLocal,
    required this.onInfo,
    required this.onOpen,
    this.onEditPreferences,
  }) : _macOS = false;

  // Favorites uses the public constructor and keeps its own row layout.
  const AllDevicesCardRow._list({
    required bool macOS,
    required this.device,
    required this.isLocal,
    required this.onInfo,
    required this.onOpen,
    this.onEditPreferences,
  }) : _macOS = macOS;

  final bool _macOS;
  final DeviceEntry device;
  final bool isLocal;
  final VoidCallback onInfo;
  final VoidCallback? onOpen;
  final VoidCallback? onEditPreferences;

  @override
  State<AllDevicesCardRow> createState() => _AllDevicesCardRowState();
}

class _AllDevicesCardRowState extends State<AllDevicesCardRow> {
  bool _hovered = false;
  bool _pressed = false;

  void _release() {
    if (_pressed) setState(() => _pressed = false);
  }

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    final d = widget.device;
    final macOS = widget._macOS;
    final windows = WindowsHome.enabled;
    final winLight =
        windows && tokens.workspaceBg == FarlinkTokens.light.workspaceBg;
    final canPress = windows && widget.onOpen != null;
    final mobile = HomeIcon.isMobile(context);
    final light =
        macOS && tokens.workspaceBg == FarlinkTokens.light.workspaceBg;
    final blueBadge =
        (light ||
            (WindowsHome.enabled &&
                tokens.workspaceBg == FarlinkTokens.light.workspaceBg)) &&
        widget.isLocal &&
        FarlinkTokens.accentOf(context) == FarlinkAccent.glacierBlue;
    // The desktop detail and arrow artwork already includes its gray opacity.
    final actionTint = windows
        ? WindowsHome.ink(tokens)
        : light && !mobile
        ? const Color(0xFF000000)
        : tokens.textPrimary;
    final background = WindowsHome.enabled
        ? WindowsHome.card(tokens)
        : light
        ? const Color(0xFFFAFAFA)
        : tokens.cardBg;
    final hover = winLight
        ? const Color(0x99F9F9F9)
        : light
        ? const Color(0xFFF2F2F2)
        : tokens.cardHoverBg;
    return MouseRegion(
      cursor: windows
          ? SystemMouseCursors.basic
          : widget.onOpen != null
          ? SystemMouseCursors.click
          : MouseCursor.defer,
      onEnter: (_) => setState(() => _hovered = true),
      onExit: (_) => setState(() => _pressed = _hovered = false),
      child: GestureDetector(
        onTap: widget.onOpen,
        onTapDown: canPress ? (_) => setState(() => _pressed = true) : null,
        onTapCancel: canPress ? _release : null,
        onTapUp: canPress ? (_) => _release() : null,
        child: AnimatedContainer(
          duration: windows ? Duration.zero : farlinkButtonFeedback,
          height: _deviceCardHeight(macOS),
          padding: macOS
              ? const EdgeInsets.only(left: 15, right: 13)
              : const EdgeInsets.symmetric(horizontal: 16),
          decoration: BoxDecoration(
            color: (_hovered || _pressed) && widget.onOpen != null
                ? hover
                : background,
            boxShadow: canPress && _hovered && !_pressed
                ? const [
                    BoxShadow(color: Color(0x26000000), offset: Offset(0, 1)),
                  ]
                : null,
            borderRadius: WindowsHome.enabled
                ? WindowsHome.cardRadius
                : macOS
                ? BorderRadius.circular(5)
                : farlinkPanelRadius,
            border: Border.all(
              color: winLight
                  ? Color(
                      _pressed
                          ? 0x0F000000
                          : _hovered && canPress
                          ? 0x14000000
                          : 0x1A000000,
                    )
                  : light
                  ? const Color(0xFFEBEBEB)
                  : tokens.border,
            ),
          ),
          child: Row(
            children: [
              PlatformRoundedTile(
                device: d,
                size: mobile ? 36 : 32,
                active:
                    widget.isLocal ||
                    d.online ||
                    d.connected ||
                    (d.lan && !d.presenceKnown),
              ),
              SizedBox(
                width: WindowsHome.enabled
                    ? 12
                    : macOS
                    ? 6
                    : 14,
              ),
              Expanded(
                child: Row(
                  children: [
                    Flexible(
                      child: Text(
                        d.displayName.isNotEmpty ? d.displayName : d.id,
                        maxLines: macOS || WindowsHome.enabled ? 1 : null,
                        overflow: TextOverflow.ellipsis,
                        style: TextStyle(
                          fontSize: 14,
                          fontWeight: macOS || WindowsHome.enabled
                              ? FontWeight.w400
                              : FontWeight.w500,
                          color: light
                              ? const Color(0xFF1A1A1A)
                              : tokens.textPrimary,
                        ),
                      ),
                    ),
                    if (!widget.isLocal) ControlledBadge(d),
                    if (widget.isLocal) ...[
                      SizedBox(width: macOS ? 4 : 8),
                      Container(
                        padding: macOS
                            ? const EdgeInsets.symmetric(horizontal: 4)
                            : const EdgeInsets.symmetric(
                                horizontal: 7,
                                vertical: 2,
                              ),
                        decoration: BoxDecoration(
                          color: blueBadge
                              ? const Color(0xFFDFEEFF)
                              : tokens.keycapBg,
                          borderRadius: BorderRadius.circular(macOS ? 3 : 5),
                        ),
                        child: Text(
                          '本机',
                          style: TextStyle(
                            fontSize: 11,
                            height: macOS ? 13 / 11 : null,
                            fontWeight: FontWeight.w500,
                            color: blueBadge
                                ? const Color(0xFF407FFF)
                                : tokens.keycapText,
                          ),
                        ),
                      ),
                    ],
                  ],
                ),
              ),
              if (windows) ...[
                if (widget.onEditPreferences != null)
                  _WindowsRowAction(
                    glyph: HomeGlyph.preferences,
                    label: '偏好设置',
                    onTap: widget.onEditPreferences!,
                  ),
                _WindowsRowAction(
                  key: const ValueKey('device-info-button'),
                  glyph: HomeGlyph.detail,
                  label: '设备详情',
                  onTap: widget.onInfo,
                ),
              ] else ...[
                if (widget.onEditPreferences != null)
                  GestureDetector(
                    onTap: widget.onEditPreferences,
                    child: MouseRegion(
                      cursor: SystemMouseCursors.click,
                      child: Padding(
                        padding: const EdgeInsets.all(5),
                        child: HomeIcon(
                          HomeGlyph.preferences,
                          size: 18,
                          color: tokens.textSecondary,
                          semanticLabel: '偏好设置',
                        ),
                      ),
                    ),
                  ),
                GestureDetector(
                  key: const ValueKey('device-info-button'),
                  onTap: widget.onInfo,
                  child: MouseRegion(
                    cursor: SystemMouseCursors.click,
                    child: Padding(
                      padding: const EdgeInsets.all(2),
                      child: HomeIcon(
                        HomeGlyph.detail,
                        size: 24,
                        color: actionTint,
                        semanticLabel: '设备详情',
                      ),
                    ),
                  ),
                ),
              ],
              if (widget.onOpen != null) ...[
                const SizedBox(width: 8),
                HomeIcon(
                  HomeGlyph.arrowRight,
                  windowsAsset: 'dev_right_arrow',
                  size: 20,
                  color: actionTint,
                ),
              ] else if (macOS || WindowsHome.enabled)
                const SizedBox(width: 28),
            ],
          ),
        ),
      ),
    );
  }
}

class _WindowsRowAction extends StatelessWidget {
  const _WindowsRowAction({
    super.key,
    required this.glyph,
    required this.label,
    required this.onTap,
  });

  final HomeGlyph glyph;
  final String label;
  final VoidCallback onTap;

  @override
  Widget build(BuildContext context) {
    final ink = WindowsHome.ink(FarlinkTokens.of(context));
    final info = glyph == HomeGlyph.detail;
    return GestureDetector(
      behavior: HitTestBehavior.opaque,
      onTap: onTap,
      child: WindowsHomeFeedback(
        builder: (state) => Container(
          width: 32,
          height: 32,
          alignment: Alignment.center,
          decoration: !info && state != null
              ? BoxDecoration(
                  borderRadius: WindowsHome.cardRadius,
                  color: ink.withValues(
                    alpha: state == WidgetState.pressed ? .03 : .06,
                  ),
                )
              : null,
          child: HomeIcon(
            glyph,
            windowsAsset: info
                ? 'dev_info_${WindowsHomeSvg.variant(state)}'
                : 'setting',
            size: info ? 32 : 20,
            color: !info && state == WidgetState.pressed
                ? ink.withValues(alpha: .5)
                : ink,
            semanticLabel: label,
          ),
        ),
      ),
    );
  }
}
