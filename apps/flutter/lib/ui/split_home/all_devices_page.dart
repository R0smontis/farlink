import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/farlink_controller.dart';
import '../../core/farlink_models.dart';
import '../../theme/farlink_theme.dart';
import 'home_devices_provider.dart';
import 'split_home_sidebar.dart';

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
  });

  final void Function(DeviceEntry device, bool isLocal) onShowDeviceInfo;
  final void Function(DeviceEntry device) onOpenDevice;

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
            lanEndpoint: device.lanListening
                ? (device.lanAddress, device.lanPort)
                : null,
          ),
          value.addDeviceBannerDismissed,
        );
      }),
    );
    final ctrl = ref.read(farlinkControllerProvider.notifier);
    final tokens = FarlinkTokens.of(context);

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
      endpoint: lan != null ? '${lan.$1}:${lan.$2}' : '',
    );

    final all = ref.watch(homeDeviceListProvider);
    final computers = <(DeviceEntry, bool)>[
      (localEntry, true),
      for (final d in all)
        if (d.platform != 'ios' && d.platform != 'android') (d, false),
    ];
    final mobiles = <(DeviceEntry, bool)>[
      for (final d in all)
        if (d.platform == 'ios' || d.platform == 'android') (d, false),
    ];

    return SingleChildScrollView(
      padding: const EdgeInsets.fromLTRB(38, 22, 38, 36),
      child: Center(
        child: ConstrainedBox(
          constraints: const BoxConstraints(maxWidth: 760),
          child: Column(
            crossAxisAlignment: CrossAxisAlignment.stretch,
            children: [
              if (!bannerDismissed) ...[
                Container(
                  padding: const EdgeInsets.fromLTRB(18, 16, 14, 16),
                  decoration: BoxDecoration(
                    color: tokens.cardBg,
                    borderRadius: BorderRadius.circular(10),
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
                              style: TextStyle(
                                fontSize: 12.5,
                                color: tokens.textSecondary,
                              ),
                            ),
                          ],
                        ),
                      ),
                      GestureDetector(
                        onTap: ctrl.dismissAddDeviceBanner,
                        child: MouseRegion(
                          cursor: SystemMouseCursors.click,
                          child: Padding(
                            padding: const EdgeInsets.all(4),
                            child: Icon(
                              LucideIcons.x,
                              size: 14,
                              color: tokens.textMuted,
                            ),
                          ),
                        ),
                      ),
                    ],
                  ),
                ),
                const SizedBox(height: 24),
              ],

              // Section: 电脑
              _CollapsibleGroupHeader(
                title: '电脑',
                count: computers.length,
                expanded: _computersExpanded,
                onTap: () =>
                    setState(() => _computersExpanded = !_computersExpanded),
              ),
              if (_computersExpanded) ...[
                const SizedBox(height: 10),
                for (final (device, isLocal) in computers)
                  Padding(
                    padding: const EdgeInsets.only(bottom: 10),
                    child: AllDevicesCardRow(
                      device: device,
                      isLocal: isLocal,
                      onInfo: () => widget.onShowDeviceInfo(device, isLocal),
                      onOpen: isLocal ? null : () => widget.onOpenDevice(device),
                    ),
                  ),
              ],

              if (mobiles.isNotEmpty) ...[
                const SizedBox(height: 14),
                _CollapsibleGroupHeader(
                  title: '手机/平板',
                  count: mobiles.length,
                  expanded: _mobileExpanded,
                  onTap: () =>
                      setState(() => _mobileExpanded = !_mobileExpanded),
                ),
                if (_mobileExpanded) ...[
                  const SizedBox(height: 10),
                  for (final (device, isLocal) in mobiles)
                    Padding(
                      padding: const EdgeInsets.only(bottom: 10),
                      child: AllDevicesCardRow(
                        device: device,
                        isLocal: isLocal,
                        onInfo: () => widget.onShowDeviceInfo(device, isLocal),
                        onOpen: () => widget.onOpenDevice(device),
                      ),
                    ),
                ],
              ],
            ],
          ),
        ),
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
            Icon(
              expanded ? LucideIcons.chevronDown : LucideIcons.chevronRight,
              size: 15,
              color: tokens.textPrimary,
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
  });

  final DeviceEntry device;
  final bool isLocal;
  final VoidCallback onInfo;
  final VoidCallback? onOpen;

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
          duration: const Duration(milliseconds: 100),
          height: 62,
          padding: const EdgeInsets.symmetric(horizontal: 16),
          decoration: BoxDecoration(
            color: _hovered && widget.onOpen != null
                ? tokens.cardHoverBg
                : tokens.cardBg,
            borderRadius: BorderRadius.circular(10),
            border: Border.all(color: tokens.border),
          ),
          child: Row(
            children: [
              PlatformRoundedTile(
                platform: d.platform,
                size: 36,
                active: true,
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
