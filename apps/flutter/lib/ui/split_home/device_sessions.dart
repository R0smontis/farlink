import 'dart:async';

import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/farlink_controller.dart';
import '../../core/farlink_models.dart';
import '../../theme/farlink_theme.dart';
import '../widgets/home_icon.dart';
import 'incoming_sessions_button.dart';

class ControlledBadge extends ConsumerWidget {
  const ControlledBadge(this.device, {super.key});
  final DeviceEntry device;

  @override
  Widget build(BuildContext context, WidgetRef ref) {
    final count = ref.watch(
      farlinkControllerProvider.select((state) {
        if (device.id.isNotEmpty &&
            state.snapshot.local.deviceId == device.id) {
          return state.snapshot.incomingSessions
              .where((r) => !r.dataOnly)
              .length;
        }
        return state.windowForDevice(device)?.isConnected == true ? 1 : 0;
      }),
    );
    if (count == 0) return const SizedBox.shrink();
    final color = ShadTheme.of(context).brightness == Brightness.dark
        ? const Color(0xFF81B5FF)
        : const Color(0xFF2269EA);
    return Container(
      margin: const EdgeInsets.only(left: 4),
      padding: const EdgeInsets.symmetric(horizontal: 4, vertical: 1),
      decoration: BoxDecoration(
        border: Border.all(color: color),
        borderRadius: farlinkCompactButtonRadius,
      ),
      child: Row(
        mainAxisSize: MainAxisSize.min,
        spacing: 3,
        children: [
          HomeIcon(HomeGlyph.session, color: color, size: 12),
          Text(
            '$count',
            semanticsLabel: '被控中 $count',
            style: TextStyle(
              color: color,
              fontSize: 11,
              fontWeight: FontWeight.w600,
            ),
          ),
        ],
      ),
    );
  }
}

// The account device list excludes this computer. Its incoming sessions are
// shown on All Devices. A remote detail page knows only our own active window.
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

    if (device == null) {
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
    } else {
      final details = ref.watch(
        farlinkControllerProvider.select((s) {
          final current = s.windowForDevice(device);
          if (current == null || !current.isConnected) return null;
          return (
            s.snapshot.local.hostName,
            current.connectionDetail,
            current.elapsedSeconds,
          );
        }),
      );
      if (details == null) return const SizedBox.shrink();
      disconnectAll = () => ref
          .read(farlinkControllerProvider.notifier)
          .showSessionWindow(device, disconnect: true);
      rows.add(
        session(
          details.$1.isEmpty ? '本机' : '${details.$1}（本机）',
          details.$2,
          details.$3,
          disconnectAll,
        ),
      );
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
                        Text(
                          device == null ? '本机被控中' : '被控中',
                          style: const TextStyle(fontSize: 14),
                        ),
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

class SessionElapsed extends StatefulWidget {
  const SessionElapsed(this.seconds, {super.key, this.style});
  final int seconds;
  final TextStyle? style;
  @override
  State<SessionElapsed> createState() => _ElapsedState();
}

class _ElapsedState extends State<SessionElapsed> {
  final _clock = Stopwatch()..start();
  Timer? _timer;
  @override
  void initState() {
    super.initState();
    _timer = Timer.periodic(const Duration(seconds: 1), (_) => setState(() {}));
  }

  @override
  void didUpdateWidget(SessionElapsed oldWidget) {
    super.didUpdateWidget(oldWidget);
    if (oldWidget.seconds != widget.seconds) _clock.reset();
  }

  @override
  void dispose() {
    _timer?.cancel();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) {
    final time = Duration(seconds: widget.seconds + _clock.elapsed.inSeconds);
    final label = [
      time.inHours,
      time.inMinutes % 60,
      time.inSeconds % 60,
    ].map((n) => n.toString().padLeft(2, '0')).join(':');
    return Text(
      label,
      style: TextStyle(
        fontSize: 12,
        color: FarlinkTokens.of(context).textSecondary,
        fontFeatures: const [FontFeature.tabularFigures()],
      ).merge(widget.style),
    );
  }
}
