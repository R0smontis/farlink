import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/farlink_controller.dart';
import '../../core/incoming_session.dart';
import '../../theme/farlink_theme.dart';

class IncomingSessionsButton extends ConsumerWidget {
  const IncomingSessionsButton({super.key});

  @override
  Widget build(BuildContext context, WidgetRef ref) {
    final count = ref.watch(
      farlinkControllerProvider.select(
        (s) => s.snapshot.incomingSessions.where((r) => !r.dataOnly).length,
      ),
    );
    if (count == 0) return const SizedBox.shrink();
    return Padding(
      padding: const EdgeInsets.fromLTRB(10, 0, 10, 8),
      child: ShadButton.outline(
        foregroundColor: FarlinkTokens.of(context).brandBlue,
        leading: const Icon(LucideIcons.monitor, size: 16),
        onPressed: () => showShadDialog<void>(
          context: context,
          builder: (_) => const _IncomingSessionsDialog(),
        ),
        child: Text('本机被控中 · $count'),
      ),
    );
  }
}

class _IncomingSessionsDialog extends ConsumerWidget {
  const _IncomingSessionsDialog();

  static String duration(Duration value) =>
      '${value.inHours.toString().padLeft(2, '0')}:${value.inMinutes.remainder(60).toString().padLeft(2, '0')}:${value.inSeconds.remainder(60).toString().padLeft(2, '0')}';

  @override
  Widget build(BuildContext context, WidgetRef ref) {
    final rows = ref.watch(
      farlinkControllerProvider.select(
        (s) => s.snapshot.incomingSessions.where((r) => !r.dataOnly).toList(),
      ),
    );
    Future<void> confirm(List<IncomingSession> targets) async {
      final ok = await showShadDialog<bool>(
        context: context,
        builder: (dialog) => ShadDialog.alert(
          title: Text(
            targets.length == 1
                ? '断开与 ${targets.single.displayName} 的连接？'
                : '断开这 ${targets.length} 个连接？',
          ),
          actions: [
            ShadButton.outline(
              onPressed: () => Navigator.pop(dialog, false),
              child: const Text('取消'),
            ),
            ShadButton.destructive(
              onPressed: () => Navigator.pop(dialog, true),
              child: const Text('确认断开'),
            ),
          ],
        ),
      );
      if (ok != true || !context.mounted) return;
      final ctrl = ref.read(farlinkControllerProvider.notifier);
      for (final row in targets) {
        ctrl.disconnectIncoming(row.remoteId, row.ticket);
      }
    }

    return ShadDialog(
      title: const Text('正在控制本机的设备'),
      actions: [
        if (rows.length > 1 && rows.every((row) => row.canDisconnect))
          ShadButton.outline(
            onPressed: () => confirm(rows),
            child: const Text('全部断开'),
          ),
        ShadButton(
          onPressed: () => Navigator.pop(context),
          child: const Text('关闭'),
        ),
      ],
      child: ConstrainedBox(
        constraints: BoxConstraints(
          maxWidth: 440,
          maxHeight: MediaQuery.sizeOf(context).height * .5,
        ),
        child: rows.isEmpty
            ? const Text('所有连接已结束')
            : SingleChildScrollView(
                child: Column(
                  children: rows.map((row) {
                    final start = row.startedAt;
                    final time =
                        '${start.hour.toString().padLeft(2, '0')}:${start.minute.toString().padLeft(2, '0')}';
                    return Padding(
                      key: ValueKey((row.remoteId, row.ticket)),
                      padding: const EdgeInsets.symmetric(vertical: 6),
                      child: Row(
                        children: [
                          Expanded(
                            child: Column(
                              crossAxisAlignment: CrossAxisAlignment.start,
                              children: [
                                Text(
                                  row.displayName,
                                  overflow: TextOverflow.ellipsis,
                                  maxLines: 1,
                                ),
                                Text(
                                  '$time 开始 · ${duration(row.elapsed)}',
                                  style: ShadTheme.of(context).textTheme.muted,
                                ),
                              ],
                            ),
                          ),
                          if (row.clipboardEnabled case final bool enabled)
                            ShadButton.ghost(
                              onPressed: () => ref
                                  .read(farlinkControllerProvider.notifier)
                                  .setIncomingClipboard(
                                    row.remoteId,
                                    row.ticket,
                                    !enabled,
                                  ),
                              child: Text(enabled ? '停止共享剪贴板' : '共享剪贴板'),
                            ),
                          ShadButton.outline(
                            onPressed: row.canDisconnect
                                ? () => confirm([row])
                                : null,
                            child: const Text('断开'),
                          ),
                        ],
                      ),
                    );
                  }).toList(),
                ),
              ),
      ),
    );
  }
}
