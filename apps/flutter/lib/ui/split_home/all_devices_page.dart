import 'dart:math' as math;

import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/farlink_controller.dart';
import '../../core/farlink_models.dart';
import '../../theme/farlink_theme.dart';
import 'device_sessions.dart';
import 'home_devices_provider.dart';
import 'split_home_sidebar.dart';

const _deviceCardHeight = 62.0;
const _deviceCardGap = 10.0;

/// All Devices page faithfully matching `06-all-devices.png`:
/// - Dismissible `#F8F8F8` info banner with blue `i` badge
/// - Collapsible `电脑 N` / `手机/平板 N` section headers
/// - `62px` `#F8F8F8` cards with `36×36` blue rounded tile, optional `本机`
///   pale-blue badge, and distinct `ⓘ` (detail) + `›` (open device home) controls
class AllDevicesPage extends ConsumerStatefulWidget {
  const AllDevicesPage({
    super.key,
    required this.onShowDeviceInfo,
    required this.onOpenDevice,
    this.onEditPreferences,
  });

  final void Function(DeviceEntry device, bool isLocal) onShowDeviceInfo;
  final void Function(DeviceEntry device) onOpenDevice;
  final void Function(DeviceEntry device)? onEditPreferences;

  @override
  ConsumerState<AllDevicesPage> createState() => _AllDevicesPageState();
}

class _AllDevicesPageState extends ConsumerState<AllDevicesPage> {
  bool _computersExpanded = true;
  bool _mobileExpanded = true;

  @override
  Widget build(BuildContext context) {
    final (local, bannerDismissed) = ref.watch(
      farlinkControllerProvider.select((value) {
        final device = value.snapshot.local;
        return (
          (
            deviceId: device.deviceId,
            platform: device.platform,
            deviceInfoJson: device.deviceInfoJson,
            lanEndpoint: device.lanListening
                ? (device.lanAddress, device.lanPort)
                : null,
          ),
          value.addDeviceBannerDismissed,
        );
      }),
    );
    final ctrl = ref.read(farlinkControllerProvider.notifier);
    final lan = local.lanEndpoint;
    final localEntry = DeviceEntry(
      id: local.deviceId.isNotEmpty ? local.deviceId : 'local',
      displayName: local.platform == 'macos'
          ? '本机 Mac'
          : local.platform == 'windows'
              ? '本机 Windows'
              : '本机设备',
      online: true,
      presenceKnown: true,
      platform: local.platform,
      deviceInfoJson: local.deviceInfoJson,
      endpoint: lan != null ? '${lan.$1}:${lan.$2}' : '',
    );

    final all = ref.watch(allDevicesListProvider);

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
        // Match the old centered 760px column with at least 38px gutters.
        final gutters = math.max(38.0, (constraints.maxWidth - 760) / 2);
        return CustomScrollView(
          semanticChildCount:
              (_computersExpanded ? computers.length : 0) +
              (_mobileExpanded ? mobiles.length : 0),
          slivers: [
            SliverPadding(
              padding: EdgeInsets.fromLTRB(gutters, 22, gutters, 36),
              sliver: SliverMainAxisGroup(
                slivers: [
                  const SliverToBoxAdapter(child: DeviceSessions()),
                  if (!bannerDismissed) ...[
                    SliverToBoxAdapter(
                      key: const ValueKey('add-device-banner'),
                      child: _AddDeviceBanner(
                        onDismiss: ctrl.dismissAddDeviceBanner,
                      ),
                    ),
                    const SliverToBoxAdapter(child: SizedBox(height: 24)),
                  ],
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
                    const SliverToBoxAdapter(child: SizedBox(height: 10)),
                    _deviceCards(computers, key: const ValueKey('computers')),
                  ],
                  if (mobiles.isNotEmpty) ...[
                    const SliverToBoxAdapter(child: SizedBox(height: 14)),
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
                      const SliverToBoxAdapter(child: SizedBox(height: 10)),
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
    return SliverFixedExtentList.builder(
      key: key,
      itemCount: devices.length,
      itemExtent: _deviceCardHeight + _deviceCardGap,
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
          padding: const EdgeInsets.only(bottom: _deviceCardGap),
          child: AllDevicesCardRow(
            device: device,
            isLocal: isLocal,
            onInfo: () => widget.onShowDeviceInfo(device, isLocal),
            onEditPreferences: isLocal || widget.onEditPreferences == null
                ? null
                : () => widget.onEditPreferences!(device),
            onOpen: isLocal ? null : () => widget.onOpenDevice(device),
          ),
        );
      },
    );
  }
}

class _AddDeviceBanner extends StatelessWidget {
  const _AddDeviceBanner({required this.onDismiss});

  final VoidCallback onDismiss;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    return Container(
      padding: const EdgeInsets.fromLTRB(18, 16, 14, 16),
      decoration: BoxDecoration(
        color: tokens.cardBg,
        borderRadius: farlinkPanelRadius,
        border: Border.all(color: tokens.border),
      ),
      child: Row(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: [
          Container(
            width: 20,
            height: 20,
            margin: const EdgeInsets.only(top: 1),
            decoration: BoxDecoration(
              shape: BoxShape.circle,
              color: tokens.brandBlue,
            ),
            child: const Center(
              child: Text(
                'i',
                style: TextStyle(
                  fontSize: 12,
                  fontWeight: FontWeight.w700,
                  color: Color(0xFFFFFFFF),
                ),
              ),
            ),
          ),
          const SizedBox(width: 10),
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
                const SizedBox(height: 5),
                Text(
                  '用其他设备安装客户端后，登录同一账号或开启局域网直连即可开始远程控制与文件传输。',
                  style: TextStyle(fontSize: 12.5, color: tokens.textSecondary),
                ),
              ],
            ),
          ),
          GestureDetector(
            onTap: onDismiss,
            child: MouseRegion(
              cursor: SystemMouseCursors.click,
              child: Padding(
                padding: const EdgeInsets.all(4),
                child: Icon(LucideIcons.x, size: 14, color: tokens.textMuted),
              ),
            ),
          ),
        ],
      ),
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
    return GestureDetector(
      onTap: onTap,
      child: MouseRegion(
        cursor: SystemMouseCursors.click,
        child: Row(
          children: [
            AnimatedRotation(
              turns: expanded ? 0.25 : 0.0,
              duration: farlinkButtonFeedback,
              curve: Curves.easeOutCubic,
              child: Icon(
                LucideIcons.chevronRight,
                size: 15,
                color: tokens.textPrimary,
              ),
            ),
            const SizedBox(width: 6),
            Text(
              title,
              style: TextStyle(
                fontSize: 14.5,
                fontWeight: FontWeight.w600,
                color: tokens.textPrimary,
              ),
            ),
            const SizedBox(width: 6),
            Text(
              '$count',
              style: TextStyle(fontSize: 13, color: tokens.textMuted),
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
  });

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

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    final d = widget.device;
    return MouseRegion(
      cursor: widget.onOpen != null ? SystemMouseCursors.click : MouseCursor.defer,
      onEnter: (_) => setState(() => _hovered = true),
      onExit: (_) => setState(() => _hovered = false),
      child: GestureDetector(
        onTap: widget.onOpen,
        child: AnimatedContainer(
          duration: farlinkButtonFeedback,
          height: _deviceCardHeight,
          padding: const EdgeInsets.symmetric(horizontal: 16),
          decoration: BoxDecoration(
            color: _hovered && widget.onOpen != null
                ? tokens.cardHoverBg
                : tokens.cardBg,
            borderRadius: farlinkPanelRadius,
            border: Border.all(color: tokens.border),
          ),
          child: Row(
            children: [
              PlatformRoundedTile(
                device: d,
                size: 36,
                active: widget.isLocal ||
                    d.online ||
                    d.connected ||
                    (d.lan && !d.presenceKnown),
              ),
              const SizedBox(width: 14),
              Expanded(
                child: Row(
                  children: [
                    Flexible(
                      child: Text(
                        d.displayName.isNotEmpty ? d.displayName : d.id,
                        overflow: TextOverflow.ellipsis,
                        style: TextStyle(
                          fontSize: 14,
                          fontWeight: FontWeight.w500,
                          color: tokens.textPrimary,
                        ),
                      ),
                    ),
                    if (widget.isLocal) ...[
                      const SizedBox(width: 8),
                      Container(
                        padding: const EdgeInsets.symmetric(
                          horizontal: 7,
                          vertical: 2,
                        ),
                        decoration: BoxDecoration(
                          color: tokens.keycapBg,
                          borderRadius: BorderRadius.circular(5),
                        ),
                        child: Text(
                          '本机',
                          style: TextStyle(
                            fontSize: 11,
                            fontWeight: FontWeight.w500,
                            color: tokens.keycapText,
                          ),
                        ),
                      ),
                    ],
                  ],
                ),
              ),
              if (widget.onEditPreferences != null)
                GestureDetector(
                  onTap: widget.onEditPreferences,
                  child: MouseRegion(
                    cursor: SystemMouseCursors.click,
                    child: Padding(
                      padding: const EdgeInsets.all(6),
                      child: Icon(
                        LucideIcons.slidersHorizontal,
                        size: 15.5,
                        color: tokens.textMuted,
                        semanticLabel: '偏好设置',
                      ),
                    ),
                  ),
                ),
              GestureDetector(
                onTap: widget.onInfo,
                child: MouseRegion(
                  cursor: SystemMouseCursors.click,
                  child: Padding(
                    padding: const EdgeInsets.all(6),
                    child: Icon(
                      LucideIcons.info,
                      size: 16,
                      color: tokens.textMuted,
                    ),
                  ),
                ),
              ),
              if (widget.onOpen != null) ...[
                const SizedBox(width: 8),
                Icon(
                  LucideIcons.chevronRight,
                  size: 16,
                  color: tokens.textMuted,
                ),
              ],
            ],
          ),
        ),
      ),
    );
  }
}
