import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/farlink_controller.dart';
import '../../core/incoming_session.dart';
import '../../core/farlink_models.dart';
import '../../theme/farlink_theme.dart';
import '../dialogs/device_confirmation.dart';
import '../widgets/home_icon.dart';

String incomingLabel(IncomingSession row, AccountDeviceEntry? device) {
  final alias = device?.alias.trim() ?? '';
  if (alias.isNotEmpty) return alias;
  final name = row.displayName.trim();
  if (name != row.remoteId && name != row.deviceId && !isGenericPlaceholderDeviceName(name)) {
    return name;
  }
  final stored = device?.name.trim() ?? '';
  if (stored != row.deviceId && !isGenericPlaceholderDeviceName(stored)) return stored;
  if (row.platform == 'android' || device?.platform == 'android' ||
      name.toLowerCase().contains('android')) {
    return 'Android 设备';
  }
  return row.deviceId.startsWith('lan/') ? '局域网设备' : row.deviceId;
}

String _label(WidgetRef ref, IncomingSession row) {
  final a = ref.read(farlinkControllerProvider).snapshot.account;
  return incomingLabel(
    row,
    a.signedIn
        ? a.devices.where((d) => d.deviceId == row.deviceId).firstOrNull
        : null,
  );
}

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
        leading: const HomeIcon(HomeGlyph.session, size: 16),
        onPressed: () => showIncomingSessions(context),
        child: Text('本机被控中 · $count'),
      ),
    );
  }
}

void showIncomingSessions(BuildContext context) {
  showShadDialog<void>(
    context: context,
    builder: (_) => const _IncomingSessionsDialog(),
  );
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
    return ShadDialog(
      closeIcon: const HomeDialogClose(),
      title: const Text('正在控制本机的设备'),
      actions: [
        if (rows.length > 1 && rows.every((row) => row.canDisconnect))
          ShadButton.destructive(
            onPressed: () => confirmIncomingDisconnect(context, ref, rows),
            child: const Text('断开所有远控'),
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
                                  _label(ref, row),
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
                          ShadButton.destructive(
                            enabled: row.canDisconnect,
                            onPressed: row.canDisconnect
                                ? () => confirmIncomingDisconnect(
                                    context,
                                    ref,
                                    [row],
                                  )
                                : null,
                            child: const Text('断开远控'),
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

Future<void> confirmIncomingDisconnect(
  BuildContext context,
  WidgetRef ref,
  List<IncomingSession> targets,
) async {
  final message = targets.length == 1
      ? '断开与 ${_label(ref, targets.single)} 的连接？'
      : '断开这 ${targets.length} 个连接？';
  final ok = await showDeviceConfirmation(
    context: context,
    title: '断开远控',
    confirmLabel: '确认断开',
    message: message,
    fallback: (dialog) => ShadDialog.alert(
      title: Text(message),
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
  if (!ok || !context.mounted) return;
  final ctrl = ref.read(farlinkControllerProvider.notifier);
  for (final row in targets) {
    ctrl.disconnectIncoming(row.remoteId, row.ticket);
  }
}
