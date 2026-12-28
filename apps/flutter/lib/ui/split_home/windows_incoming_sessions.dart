import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/farlink_controller.dart';
import '../../core/farlink_models.dart';
import '../../core/incoming_session.dart';
import '../../theme/farlink_theme.dart';
import 'device_sessions.dart';
import 'incoming_sessions_button.dart';
import 'split_home_sidebar.dart';
import 'windows_home_layout.dart';

/// The host can have a data channel to a peer without sharing its display.
final _viewers = Provider.autoDispose<List<IncomingSession>>((ref) {
  final incoming = ref.watch(
    farlinkControllerProvider.select(
      (state) => state.snapshot.incomingSessions,
    ),
  );
  return incoming.where((row) => !row.dataOnly).toList(growable: false);
});

String _summary(int count) => '当前有 $count 台设备正在控制此电脑';

class WindowsIncomingCard extends ConsumerWidget {
  const WindowsIncomingCard({super.key, required this.onOpen});
  final VoidCallback onOpen;

  @override
  Widget build(BuildContext context, WidgetRef ref) {
    final count = ref.watch(_viewers.select((rows) => rows.length));
    if (count == 0) return const SizedBox.shrink();
    final t = FarlinkTokens.of(context);
    return Padding(
      padding: const EdgeInsets.fromLTRB(6, 6, 6, 2),
      child: ShadButton(
        key: const ValueKey('windows-incoming-card'),
        height: 88,
        padding: EdgeInsets.zero,
        expands: true,
        onPressed: onOpen,
        backgroundColor: _bannerColor(t),
        foregroundColor: t.onBrand,
        child: Stack(
          fit: StackFit.expand,
          children: [
            Positioned(
              right: 8,
              bottom: -6,
              child: Icon(
                LucideIcons.monitorCheck,
                size: 76,
                color: t.onBrand.withValues(alpha: .09),
              ),
            ),
            Positioned(
              top: 6,
              right: 8,
              child: Icon(LucideIcons.arrowUpRight, size: 14, color: t.onBrand),
            ),
            Padding(
              padding: const EdgeInsets.symmetric(horizontal: 18),
              child: Column(
                mainAxisAlignment: MainAxisAlignment.center,
                crossAxisAlignment: CrossAxisAlignment.start,
                children: [
                  const Text(
                    '本机被控中',
                    style: TextStyle(fontSize: 16, fontWeight: FontWeight.w600),
                  ),
                  const SizedBox(height: 5),
                  Text(
                    _summary(count),
                    maxLines: 1,
                    overflow: TextOverflow.ellipsis,
                    style: const TextStyle(fontSize: 12),
                  ),
                ],
              ),
            ),
          ],
        ),
      ),
    );
  }
}

class WindowsIncomingPage extends ConsumerWidget {
  const WindowsIncomingPage({super.key, required this.onClose});
  final VoidCallback onClose;

  @override
  Widget build(BuildContext context, WidgetRef ref) {
    final rows = ref.watch(_viewers);
    final account = ref.watch(
      farlinkControllerProvider.select((s) => s.snapshot.account),
    );
    final known = {
      if (account.signedIn)
        for (final d in account.devices)
          if (d.deviceId.isNotEmpty) d.deviceId: d,
    };
    final own = <IncomingSession>[];
    final others = <IncomingSession>[];
    for (final row in rows) {
      (known.containsKey(row.deviceId) ? own : others).add(row);
    }
    final t = FarlinkTokens.of(context);
    final oldest = rows.fold<int>(
      0,
      (value, row) =>
          value > row.elapsed.inSeconds ? value : row.elapsed.inSeconds,
    );
    final canEndAll = rows.isNotEmpty && rows.every((row) => row.canDisconnect);

    Widget group(String title, List<IncomingSession> entries) => Padding(
      padding: const EdgeInsets.fromLTRB(40, 24, 40, 0),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: [
          Text(title, style: TextStyle(fontSize: 14, color: t.textPrimary)),
          const SizedBox(height: 6),
          for (final row in entries)
            _IncomingRow(
              key: ValueKey((row.remoteId, row.ticket)),
              row: row,
              device: known[row.deviceId],
            ),
        ],
      ),
    );

    return CallbackShortcuts(
      bindings: {const SingleActivator(LogicalKeyboardKey.escape): onClose},
      child: FocusScope(
        autofocus: true,
        child: ColoredBox(
          color: WindowsHome.chrome(t),
          child: Container(
            margin: const EdgeInsets.fromLTRB(6, 1, 6, 5),
            clipBehavior: Clip.antiAlias,
            decoration: BoxDecoration(
              color: WindowsHome.workspace(t),
              borderRadius: WindowsHome.cardRadius,
              border: Border.all(color: t.border),
            ),
            child: ListView(
              padding: const EdgeInsets.only(bottom: 24),
              children: [
                ColoredBox(
                  color: _bannerColor(t),
                  child: Stack(
                    children: [
                      Container(
                        constraints: const BoxConstraints(minHeight: 160),
                        padding: const EdgeInsets.symmetric(
                          horizontal: 40,
                          vertical: 28,
                        ),
                        alignment: Alignment.center,
                        child: Row(
                          children: [
                            Expanded(
                              child: DefaultTextStyle.merge(
                                style: TextStyle(
                                  fontSize: 16,
                                  color: t.onBrand,
                                ),
                                child: Column(
                                  mainAxisSize: MainAxisSize.min,
                                  crossAxisAlignment: CrossAxisAlignment.start,
                                  children: [
                                    Wrap(
                                      spacing: 24,
                                      children: [
                                        Text(
                                          '本机被控中',
                                          style: TextStyle(
                                            fontWeight: FontWeight.bold,
                                            fontSize: 28,
                                            color: t.onBrand,
                                          ),
                                        ),
                                        SessionElapsed(
                                          oldest,
                                          style: TextStyle(
                                            fontWeight: FontWeight.bold,
                                            fontSize: 28,
                                            color: t.onBrand,
                                          ),
                                        ),
                                      ],
                                    ),
                                    const SizedBox(height: 10),
                                    Text(_summary(rows.length)),
                                  ],
                                ),
                              ),
                            ),
                            const SizedBox(width: 16),
                            _DisconnectButton(
                              label: '断开所有远控',
                              onPressed: canEndAll
                                  ? () => confirmIncomingDisconnect(
                                      context,
                                      ref,
                                      rows,
                                    )
                                  : null,
                            ),
                          ],
                        ),
                      ),
                      Positioned(
                        top: 4,
                        right: 4,
                        child: ShadIconButton.ghost(
                          width: 32,
                          height: 32,
                          onPressed: onClose,
                          padding: EdgeInsets.zero,
                          hoverBackgroundColor: t.onBrand.withValues(
                            alpha: .16,
                          ),
                          icon: Icon(
                            LucideIcons.minimize2,
                            semanticLabel: '收起被控详情',
                            color: t.onBrand,
                            size: 18,
                          ),
                        ),
                      ),
                    ],
                  ),
                ),
                if (own.isNotEmpty) group('本账号设备', own),
                if (others.isNotEmpty) group('其他设备', others),
              ],
            ),
          ),
        ),
      ),
    );
  }
}

Color _bannerColor(FarlinkTokens tokens) =>
    tokens.brandBlue == FarlinkTokens.light.brandBlue
    ? const Color(0xFF3386FF)
    : tokens.brandBlue;

class _IncomingRow extends ConsumerWidget {
  const _IncomingRow({
    required super.key,
    required this.row,
    required this.device,
  });
  final IncomingSession row;
  final AccountDeviceEntry? device;

  @override
  Widget build(BuildContext context, WidgetRef ref) {
    final t = FarlinkTokens.of(context);
    final detail = row.connectionDetail;
    final label = switch (detail) {
      'LAN' => '局域网直连',
      '' => '远程控制',
      _ => detail,
    };
    return Container(
      constraints: const BoxConstraints(minHeight: 72),
      margin: const EdgeInsets.only(bottom: WindowsHome.rowGap),
      padding: const EdgeInsets.symmetric(horizontal: 15, vertical: 10),
      decoration: BoxDecoration(
        color: WindowsHome.card(t),
        border: Border.all(color: t.border),
        borderRadius: WindowsHome.cardRadius,
      ),
      child: Row(
        children: [
          PlatformRoundedTile(
            device: DeviceEntry(
              id: row.remoteId,
              displayName: incomingLabel(row, device),
              platform: device?.platform ?? row.platform,
            ),
            active: true,
            size: 40,
          ),
          const SizedBox(width: 14),
          Expanded(
            child: Column(
              mainAxisSize: MainAxisSize.min,
              crossAxisAlignment: CrossAxisAlignment.start,
              children: [
                Text(
                  incomingLabel(row, device),
                  maxLines: 1,
                  overflow: TextOverflow.ellipsis,
                  style: TextStyle(fontSize: 14, color: t.textPrimary),
                ),
                const SizedBox(height: 5),
                Wrap(
                  crossAxisAlignment: WrapCrossAlignment.center,
                  spacing: 5,
                  children: [
                    Container(
                      padding: const EdgeInsets.symmetric(
                        horizontal: 4,
                        vertical: 1,
                      ),
                      decoration: BoxDecoration(
                        border: Border.all(color: t.border),
                        borderRadius: WindowsHome.cardRadius,
                      ),
                      child: Text(
                        label,
                        maxLines: 1,
                        overflow: TextOverflow.ellipsis,
                        style: TextStyle(color: t.textSecondary, fontSize: 12),
                      ),
                    ),
                    Text(
                      '连接时长',
                      style: TextStyle(color: t.textSecondary, fontSize: 12),
                    ),
                    SessionElapsed(row.elapsed.inSeconds),
                  ],
                ),
              ],
            ),
          ),
          const SizedBox(width: 12),
          _DisconnectButton(
            label: '断开远控',
            onPressed: row.canDisconnect
                ? () => confirmIncomingDisconnect(context, ref, [row])
                : null,
          ),
        ],
      ),
    );
  }
}

class _DisconnectButton extends StatelessWidget {
  const _DisconnectButton({required this.label, required this.onPressed});
  final String label;
  final VoidCallback? onPressed;

  @override
  Widget build(BuildContext context) {
    final t = FarlinkTokens.of(context);
    return ShadButton.outline(
      enabled: onPressed != null,
      onPressed: onPressed,
      height: 26,
      padding: const EdgeInsets.symmetric(horizontal: 20),
      backgroundColor: WindowsHome.card(t),
      foregroundColor: t.textPrimary,
      child: Text(label, style: const TextStyle(fontSize: 12)),
    );
  }
}
