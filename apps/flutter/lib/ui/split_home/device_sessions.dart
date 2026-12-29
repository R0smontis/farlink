import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/farlink_controller.dart';
import '../../core/farlink_models.dart';
import '../../theme/farlink_theme.dart';
import '../widgets/home_icon.dart';
import 'incoming_sessions_button.dart';
import 'session_elapsed.dart';
import 'device_control_panel.dart' show DeviceControlPanel;

export 'session_elapsed.dart';
export 'device_control_panel.dart' show ControlledBadge;

class DeviceSessions extends ConsumerStatefulWidget {
  const DeviceSessions({super.key, this.device});
  final DeviceEntry? device;

  @override
  ConsumerState<DeviceSessions> createState() => _DeviceSessionsState();
}

class _DeviceSessionsState extends ConsumerState<DeviceSessions> {
  bool _expanded = true;

  @override
  Widget build(BuildContext context) {
    final device = widget.device;
    if (device != null) return DeviceControlPanel(device: device);
    final tokens = FarlinkTokens.of(context);
    final rows = <Widget>[];
    VoidCallback? disconnectAll;
    Widget session(
      String name,
      String route,
      int? seconds,
      VoidCallback? disconnect,
    ) => Container(
      constraints: const BoxConstraints(minHeight: 46),
      padding: const EdgeInsets.symmetric(horizontal: 16, vertical: 6),
      decoration: BoxDecoration(
        border: Border(top: BorderSide(color: tokens.separator)),
      ),
      child: Row(
        spacing: 12,
        children: [
          HomeIcon(HomeGlyph.session, color: tokens.textSecondary, size: 16),
          Expanded(
            flex: 3,
            child: Text(
              name,
              style: TextStyle(fontSize: 13, color: tokens.textPrimary),
              maxLines: 1,
              overflow: TextOverflow.ellipsis,
            ),
          ),
          if (route.isNotEmpty)
            Expanded(
              flex: 2,
              child: Text(
                route == 'LAN' ? '局域网直连' : route,
                style: TextStyle(fontSize: 12, color: tokens.textSecondary),
                maxLines: 1,
                overflow: TextOverflow.ellipsis,
              ),
            ),
          if (seconds != null) SessionElapsed(seconds, key: ValueKey(name)),
          const SizedBox(width: 8),
          ShadButton.destructive(
            height: 28,
            padding: const EdgeInsets.symmetric(horizontal: 10),
            enabled: disconnect != null,
            onPressed: disconnect,
            child: const Text('断开远控', style: TextStyle(fontSize: 12)),
          ),
        ],
      ),
    );

    final incoming = ref.watch(
      farlinkControllerProvider.select((s) => s.snapshot.incomingSessions),
    );
    final viewers = incoming.where((row) => !row.dataOnly).toList();
    if (viewers.isEmpty) return const SizedBox.shrink();
    for (final row in viewers) {
      rows.add(
        session(
          row.displayName,
          row.connectionDetail,
          row.elapsed.inSeconds,
          row.canDisconnect
              ? () => confirmIncomingDisconnect(context, ref, [row])
              : null,
        ),
      );
    }
    if (viewers.every((r) => r.canDisconnect)) {
      disconnectAll = () => confirmIncomingDisconnect(context, ref, viewers);
    }

    return Container(
      margin: const EdgeInsets.only(bottom: 14),
      decoration: BoxDecoration(
        color: tokens.cardBg,
        borderRadius: farlinkPanelRadius,
        border: Border.all(color: tokens.border),
      ),
      child: Column(
        children: [
          Padding(
            padding: const EdgeInsets.symmetric(horizontal: 12, vertical: 8),
            child: Row(
              children: [
                Expanded(
                  child: ShadButton.ghost(
                    height: 30,
                    mainAxisAlignment: MainAxisAlignment.start,
                    padding: const EdgeInsets.symmetric(horizontal: 4),
                    onPressed: () => setState(() => _expanded = !_expanded),
                    child: Row(
                      spacing: 8,
                      children: [
                        HomeIcon(
                          HomeGlyph.network,
                          size: 16,
                          color: tokens.brandBlue,
                        ),
                        Text('本机被控中', style: const TextStyle(fontSize: 14)),
                        Text(
                          '${rows.length}',
                          style: TextStyle(
                            fontSize: 13,
                            color: tokens.brandBlue,
                          ),
                        ),
                        RotatedBox(
                          quarterTurns: _expanded ? 2 : 0,
                          child: HomeIcon(
                            HomeGlyph.down,
                            size: 14,
                            color: tokens.brandBlue,
                            semanticLabel: _expanded ? '收起会话' : '展开会话',
                          ),
                        ),
                      ],
                    ),
                  ),
                ),
                ShadButton.destructive(
                  height: 30,
                  size: ShadButtonSize.sm,
                  enabled: disconnectAll != null,
                  onPressed: disconnectAll,
                  child: const Text('断开所有远控', style: TextStyle(fontSize: 12)),
                ),
              ],
            ),
          ),
          AnimatedSize(
            duration: MediaQuery.disableAnimationsOf(context)
                ? Duration.zero
                : const Duration(milliseconds: 150),
            alignment: Alignment.topCenter,
            child: _expanded ? Column(children: rows) : const SizedBox.shrink(),
          ),
        ],
      ),
    );
  }
}
