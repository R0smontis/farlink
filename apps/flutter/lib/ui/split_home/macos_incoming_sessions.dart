import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/farlink_controller.dart';
import '../../core/farlink_models.dart';
import '../../core/incoming_session.dart';
import '../../core/native_bridge.dart';
import '../../theme/farlink_theme.dart';
import '../widgets/macos_dialog_button.dart';
import 'device_sessions.dart';
import 'incoming_sessions_button.dart';
import 'split_home_sidebar.dart';

const _ink = Color(0xFFFFFFFF);
const _blue = BoxDecoration(
  gradient: LinearGradient(
    begin: Alignment.topLeft,
    end: Alignment.bottomRight,
    colors: [Color(0xFF377FFF), Color(0xFF559AFF)],
  ),
);
String _caption(int count) => '当前有 $count 台设备正在控制此电脑';

class MacIncomingCard extends ConsumerWidget {
  const MacIncomingCard({super.key, required this.onOpen});
  final VoidCallback onOpen;

  @override
  Widget build(BuildContext context, WidgetRef ref) {
    final count = ref.watch(
      farlinkControllerProvider.select(
        (s) => s.snapshot.incomingSessions.where((r) => !r.dataOnly).length,
      ),
    );
    if (count == 0) return const SizedBox.shrink();
    return Padding(
      padding: const EdgeInsets.fromLTRB(8, 0, 8, 10),
      child: Semantics(
        button: true,
        label: '展开本机被控详情',
        child: GestureDetector(
          onTap: onOpen,
          child: Container(
            key: const ValueKey('mac-incoming-card'),
            height: 88,
            clipBehavior: Clip.antiAlias,
            decoration: _blue.copyWith(
              borderRadius: BorderRadius.circular(4),
              boxShadow: const [
                BoxShadow(
                  color: Color(0x122864B8),
                  blurRadius: 14,
                  offset: Offset(0, 5),
                ),
              ],
            ),
            child: Stack(
              fit: StackFit.expand,
              children: [
                const _Watermark(size: 64, right: 12),
                const Positioned(
                  top: 7,
                  right: 7,
                  child: Icon(LucideIcons.maximize2, size: 14, color: _ink),
                ),
                Padding(
                  padding: const EdgeInsets.only(left: 16, right: 6),
                  child: Column(
                    mainAxisAlignment: MainAxisAlignment.center,
                    crossAxisAlignment: CrossAxisAlignment.start,
                    children: [
                      const Text(
                        '本机被控中',
                        style: TextStyle(
                          color: _ink,
                          fontSize: 16,
                          fontWeight: FontWeight.w600,
                        ),
                      ),
                      const SizedBox(height: 6),
                      FittedBox(
                        fit: BoxFit.scaleDown,
                        child: Text(
                          _caption(count),
                          style: const TextStyle(
                            color: _ink,
                            fontSize: 11.5,
                            fontWeight: FontWeight.w500,
                          ),
                        ),
                      ),
                    ],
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

class _Watermark extends StatelessWidget {
  const _Watermark({required this.size, required this.right});
  final double size, right;
  @override
  Widget build(BuildContext context) => Positioned(
    right: right,
    bottom: 0,
    child: CustomPaint(
      size: Size.square(size),
      painter: const _DisplayWatermark(),
    ),
  );
}

// A monitor and three broadcast arcs. The same artwork scales with the
// compact sidebar and the expanded session header.
class _DisplayWatermark extends CustomPainter {
  const _DisplayWatermark();
  @override
  void paint(Canvas canvas, Size size) {
    canvas.save();
    canvas.scale(size.width / 100);
    final paint = Paint()
      ..color = const Color(0x20FFFFFF)
      ..style = PaintingStyle.stroke
      ..strokeWidth = 7;
    final frame = Path()
      ..moveTo(55, 21)
      ..lineTo(82, 21)
      ..quadraticBezierTo(91, 21, 91, 30)
      ..lineTo(91, 74)
      ..quadraticBezierTo(91, 84, 82, 84)
      ..lineTo(21, 84)
      ..quadraticBezierTo(11, 84, 11, 74)
      ..lineTo(11, 66)
      ..moveTo(8, 98)
      ..lineTo(95, 98);
    canvas.drawPath(frame, paint);
    for (final radius in [7.0, 21.0, 35.0]) {
      canvas.drawArc(Rect.fromCircle(center: const Offset(8, 18), radius: radius),
          0, 1.5707963267948966, false, paint);
    }
    canvas.restore();
  }

  @override
  bool shouldRepaint(_DisplayWatermark oldDelegate) => false;
}

class MacIncomingPage extends ConsumerWidget {
  const MacIncomingPage({super.key, required this.onClose});
  final VoidCallback onClose;

  @override
  Widget build(BuildContext context, WidgetRef ref) {
    final tokens = FarlinkTokens.of(context);
    final rows = ref.watch(
      farlinkControllerProvider.select((s) => s.snapshot.incomingSessions),
    );
    final account = ref.watch(
      farlinkControllerProvider.select((s) => s.snapshot.account),
    );
    final devices = {
      if (account.signedIn)
        for (final d in account.devices) d.deviceId: d,
    };
    final active = rows.where((row) => !row.dataOnly).toList(growable: false);
    final oldest = active.fold(
      0,
      (int n, row) => n > row.elapsed.inSeconds ? n : row.elapsed.inSeconds,
    );
    final light = ShadTheme.of(context).brightness == Brightness.light;
    Widget group(String title, bool own) {
      final members = active.where(
        (r) => devices.containsKey(r.deviceId) == own,
      );
      if (members.isEmpty) return const SizedBox.shrink();
      return Padding(
        padding: const EdgeInsets.fromLTRB(40, 24, 40, 0),
        child: Column(
          crossAxisAlignment: CrossAxisAlignment.stretch,
          children: [
            Text(
              title,
              style: TextStyle(
                color: tokens.textPrimary,
                fontSize: 14,
                fontWeight: FontWeight.w600,
              ),
            ),
            const SizedBox(height: 10),
            for (final r in members)
              _MacIncomingRow(
                key: ValueKey((r.remoteId, r.ticket)),
                row: r,
                device: devices[r.deviceId],
              ),
          ],
        ),
      );
    }

    return CallbackShortcuts(
      bindings: {const SingleActivator(LogicalKeyboardKey.escape): onClose},
      child: FocusScope(
        autofocus: true,
        child: ColoredBox(
          color: tokens.workspaceBg,
          child: Column(
            children: [
              GestureDetector(
                behavior: HitTestBehavior.opaque,
                onPanStart: (_) => FarlinkNativeBridge.startMainWindowDrag(),
                onDoubleTap: () => FarlinkNativeBridge.zoomMainWindow(),
                child: const SizedBox(height: 52, width: double.infinity),
              ),
              Expanded(
                child: Container(
                  key: const ValueKey('mac-incoming-page'),
                  margin: const EdgeInsets.fromLTRB(6, 0, 6, 6),
                  clipBehavior: Clip.antiAlias,
                  decoration: BoxDecoration(
                    color: tokens.workspaceBg,
                    borderRadius: const BorderRadius.vertical(
                      top: Radius.circular(4),
                      bottom: Radius.circular(14),
                    ),
                    boxShadow: const [
                      BoxShadow(
                        color: Color(0x30000000),
                        blurRadius: 3,
                        offset: Offset(0, 1),
                      ),
                    ],
                  ),
                  child: ListView(
                    padding: const EdgeInsets.only(bottom: 20),
                    children: [
                      Container(
                        height: 140,
                        decoration: _blue,
                        child: Stack(
                          fit: StackFit.expand,
                          children: [
                            const _Watermark(size: 146, right: 60),
                            Positioned(
                              top: 2,
                              right: 2,
                              child: ShadIconButton.ghost(
                                width: 36,
                                height: 36,
                                padding: EdgeInsets.zero,
                                onPressed: onClose,
                                icon: const Icon(
                                  LucideIcons.minimize2,
                                  color: _ink,
                                  size: 17,
                                  semanticLabel: '收起详情',
                                ),
                              ),
                            ),
                            Positioned(
                              left: 40,
                              top: 40,
                              child: Column(
                                crossAxisAlignment: CrossAxisAlignment.start,
                                children: [
                                  Row(
                                    children: [
                                      const Text(
                                        '本机被控中',
                                        style: TextStyle(
                                          fontSize: 24,
                                          color: _ink,
                                          fontWeight: FontWeight.w600,
                                        ),
                                      ),
                                      const SizedBox(width: 10),
                                      SessionElapsed(
                                        oldest,
                                        style: const TextStyle(
                                          color: _ink,
                                          fontSize: 28,
                                          fontWeight: FontWeight.w600,
                                        ),
                                      ),
                                    ],
                                  ),
                                  const SizedBox(height: 5),
                                  Text(
                                    _caption(active.length),
                                    style: const TextStyle(
                                      color: _ink,
                                      fontSize: 14,
                                      fontWeight: FontWeight.w500,
                                    ),
                                  ),
                                ],
                              ),
                            ),
                            Positioned(
                              right: 40,
                              bottom: 39,
                              child: ShadButton(
                                height: 22,
                                padding: const EdgeInsets.symmetric(
                                  horizontal: 10,
                                ),
                                enabled:
                                    active.isNotEmpty &&
                                    active.every((r) => r.canDisconnect),
                                onPressed: () => confirmIncomingDisconnect(
                                  context,
                                  ref,
                                  active,
                                ),
                                backgroundColor: light
                                    ? _ink
                                    : tokens.softButtonBg,
                                hoverBackgroundColor: light
                                    ? _ink
                                    : tokens.softButtonBg,
                                pressedBackgroundColor: light
                                    ? const Color(0xFFE4E4E4)
                                    : tokens.softButtonHoverBg,
                                foregroundColor: tokens.textPrimary,
                                child: const Text(
                                  '断开所有远控',
                                  style: TextStyle(fontSize: 12),
                                ),
                              ),
                            ),
                          ],
                        ),
                      ),
                      group('本账号设备', true),
                      group('其他设备', false),
                    ],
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

class _MacIncomingRow extends ConsumerWidget {
  const _MacIncomingRow({
    required super.key,
    required this.row,
    required this.device,
  });
  final IncomingSession row;
  final AccountDeviceEntry? device;
  @override
  Widget build(BuildContext context, WidgetRef ref) {
    final tokens = FarlinkTokens.of(context);
    final label = incomingLabel(row, device);
    final description = row.displayDeviceId.isNotEmpty
        ? '无线副屏'
        : row.watchOnly
        ? '观看模式'
        : '远程控制';
    return Container(
      height: 84,
      margin: const EdgeInsets.only(bottom: 8),
      padding: const EdgeInsets.symmetric(horizontal: 15),
      decoration: BoxDecoration(
        borderRadius: BorderRadius.circular(7),
        border: Border.all(color: tokens.separator),
        color: ShadTheme.of(context).brightness == Brightness.light
            ? const Color(0xFFFAFAFA)
            : tokens.sidebarBg,
      ),
      child: Row(
        children: [
          PlatformRoundedTile(
            device: DeviceEntry(
              id: row.deviceId,
              displayName: label,
              platform: device?.platform ?? row.platform,
            ),
            size: 40,
            active: true,
          ),
          const SizedBox(width: 12),
          Expanded(
            child: Column(
              mainAxisAlignment: MainAxisAlignment.center,
              crossAxisAlignment: CrossAxisAlignment.start,
              children: [
                Text(
                  label,
                  maxLines: 1,
                  overflow: TextOverflow.ellipsis,
                  style: TextStyle(color: tokens.textPrimary, fontSize: 14),
                ),
                const SizedBox(height: 5),
                DefaultTextStyle(
                  style: TextStyle(color: tokens.textSecondary, fontSize: 12),
                  child: Row(
                    children: [
                      Text(description),
                      Container(
                        height: 11,
                        width: 1,
                        margin: const EdgeInsets.symmetric(horizontal: 9),
                        color: tokens.separator,
                      ),
                      const Text('连接时长 '),
                      SessionElapsed(row.elapsed.inSeconds),
                    ],
                  ),
                ),
              ],
            ),
          ),
          MacDialogButton(
            '断开远控',
            row.canDisconnect
                ? () => confirmIncomingDisconnect(context, ref, [row])
                : null,
            minWidth: 66,
          ),
        ],
      ),
    );
  }
}
