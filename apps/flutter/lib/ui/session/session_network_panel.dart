import 'dart:math' as math;

import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/farlink_controller.dart';
import '../../theme/farlink_theme.dart';

class SessionNetworkPanel extends ConsumerStatefulWidget {
  const SessionNetworkPanel({
    super.key,
    required this.viewport,
    required this.visible,
  });

  final Size viewport;
  final bool visible;

  @override
  ConsumerState<SessionNetworkPanel> createState() =>
      _SessionNetworkPanelState();
}

typedef _NetworkReadout = ({
  String traversal,
  int width,
  int height,
  int fps,
  double? rttMs,
  int? videoBitrateBps,
  double? videoLoss,
  bool? encrypted,
  bool privacyAvailable,
  bool privacyActive,
});

_NetworkReadout? _networkReadout(FarlinkAppState state) {
  final session = state.activeSession;
  if (session == null) return null;
  return (
    traversal: session.traversal,
    width: session.width,
    height: session.height,
    fps: session.fps,
    rttMs: session.network.rttMs,
    videoBitrateBps: session.network.videoBitrateBps,
    videoLoss: session.network.videoLoss,
    encrypted: session.network.encrypted,
    privacyAvailable: session.privacyAvailable,
    privacyActive: session.privacyActive,
  );
}

enum _NetworkField {
  route('连接方式'),
  picture('画面尺寸'),
  fps('帧率'),
  rtt('往返延迟'),
  bitrate('视频接收码率'),
  loss('视频丢包'),
  encryption('媒体加密'),
  privacy('被控端防窥');

  const _NetworkField(this.label);
  final String label;

  String value(_NetworkReadout s) => switch (this) {
    route => switch (s.traversal) {
      'direct' => '直连',
      'relay' => '中转',
      _ => '—',
    },
    picture => s.width > 0 && s.height > 0 ? '${s.width} × ${s.height}' : '—',
    fps => s.fps > 0 ? '${s.fps} fps' : '—',
    rtt => s.rttMs == null ? '—' : '${s.rttMs!.toStringAsFixed(1)} ms',
    bitrate =>
      s.videoBitrateBps == null
          ? '—'
          : '${(s.videoBitrateBps! / 1000000).toStringAsFixed(1)} Mbps',
    loss =>
      s.videoLoss == null ? '—' : '${(s.videoLoss! * 100).toStringAsFixed(1)}%',
    encryption => switch (s.encrypted) {
      true => '已加密',
      false => '未加密',
      null => '—',
    },
    privacy =>
      !s.privacyAvailable
          ? '—'
          : s.privacyActive
          ? '开启'
          : '关闭',
  };
}

class _SessionNetworkPanelState extends ConsumerState<SessionNetworkPanel> {
  final fields = _NetworkField.values.toSet();
  Offset? position;
  double width = 240;
  double height = 176;
  double fontSize = 12;
  bool showLabels = true;
  bool editing = false;

  Future<void> _fields() async {
    await showShadDialog<void>(
      context: context,
      builder: (context) => StatefulBuilder(
        builder: (context, dialogState) {
          void change(VoidCallback action) {
            setState(action);
            dialogState(() {});
          }

          return ShadDialog(
            title: const Text('网络状态显示'),
            actions: [
              ShadButton.outline(
                onPressed: () => Navigator.of(context).pop(),
                child: const Text('完成'),
              ),
            ],
            child: SizedBox(
              width: 300,
              child: Column(
                mainAxisSize: MainAxisSize.min,
                crossAxisAlignment: CrossAxisAlignment.start,
                children: [
                  for (final field in _NetworkField.values)
                    Padding(
                      padding: const EdgeInsets.symmetric(vertical: 4),
                      child: ShadCheckbox(
                        value: fields.contains(field),
                        onChanged: (value) => change(() {
                          if (value) {
                            fields.add(field);
                          } else if (fields.length > 1) {
                            fields.remove(field);
                          }
                        }),
                        label: Text(field.label),
                      ),
                    ),
                  ShadCheckbox(
                    value: showLabels,
                    onChanged: (value) => change(() => showLabels = value),
                    label: const Text('显示字段名'),
                  ),
                  const SizedBox(height: 10),
                  Text('字号 ${fontSize.round()}'),
                  ShadSlider(
                    initialValue: fontSize,
                    min: 10,
                    max: 22,
                    divisions: 12,
                    onChanged: (value) => change(() => fontSize = value),
                  ),
                ],
              ),
            ),
          );
        },
      ),
    );
  }

  @override
  Widget build(BuildContext context) {
    if (!widget.visible ||
        widget.viewport.width < 84 ||
        widget.viewport.height < 96) {
      return const SizedBox.shrink();
    }
    final readout = ref.watch(
      farlinkControllerProvider.select(_networkReadout),
    );
    if (readout == null) return const SizedBox.shrink();
    final tokens = FarlinkTokens.of(context);
    final maxW = widget.viewport.width - 16;
    final maxH = widget.viewport.height - 16;
    final w = width.clamp(math.min(168, maxW), maxW);
    final h = height.clamp(math.min(92, maxH), maxH);
    final offset = position ?? const Offset(14, 54);
    final at = Offset(
      offset.dx.clamp(8, widget.viewport.width - w - 8),
      offset.dy.clamp(8, widget.viewport.height - h - 8),
    );
    final title = Row(
      children: [
        Expanded(
          child: Text(
            '网络状态',
            style: TextStyle(
              fontSize: 12,
              fontWeight: FontWeight.w600,
              color: tokens.textPrimary,
            ),
          ),
        ),
        if (editing)
          ShadButton.ghost(
            width: 26,
            height: 26,
            padding: EdgeInsets.zero,
            onPressed: _fields,
            child: Semantics(
              label: '选择字段与字号',
              child: const Icon(LucideIcons.slidersHorizontal, size: 14),
            ),
          ),
        ShadButton.ghost(
          width: 26,
          height: 26,
          padding: EdgeInsets.zero,
          onPressed: () => setState(() => editing = !editing),
          child: Semantics(
            label: editing ? '锁定位置' : '编辑位置',
            child: Icon(
              editing ? LucideIcons.lockOpen : LucideIcons.lock,
              size: 14,
            ),
          ),
        ),
      ],
    );
    return Positioned(
      left: at.dx,
      top: at.dy,
      width: w.toDouble(),
      height: h.toDouble(),
      child: DecoratedBox(
        decoration: BoxDecoration(
          color: tokens.workspaceBg.withValues(alpha: 0.96),
          border: Border.all(color: tokens.border),
          borderRadius: BorderRadius.circular(9),
        ),
        child: Stack(
          children: [
            Positioned.fill(
              child: Padding(
                padding: const EdgeInsets.fromLTRB(9, 3, 9, 8),
                child: Column(
                  children: [
                    if (editing)
                      GestureDetector(
                        behavior: HitTestBehavior.opaque,
                        onPanUpdate: (event) =>
                            setState(() => position = at + event.delta),
                        child: title,
                      )
                    else
                      title,
                    Expanded(
                      child: SingleChildScrollView(
                        child: Column(
                          children: [
                            for (final field in _NetworkField.values)
                              if (fields.contains(field))
                                Row(
                                  children: [
                                    if (showLabels)
                                      Expanded(
                                        child: Text(
                                          field.label,
                                          maxLines: 1,
                                          overflow: TextOverflow.ellipsis,
                                          style: TextStyle(
                                            fontSize: fontSize,
                                            color: tokens.textSecondary,
                                          ),
                                        ),
                                      ),
                                    Expanded(
                                      child: Text(
                                        field.value(readout),
                                        maxLines: 1,
                                        overflow: TextOverflow.ellipsis,
                                        textAlign: showLabels
                                            ? TextAlign.end
                                            : TextAlign.start,
                                        style: TextStyle(
                                          fontSize: fontSize,
                                          color: tokens.textPrimary,
                                          fontFeatures: const [
                                            FontFeature.tabularFigures(),
                                          ],
                                        ),
                                      ),
                                    ),
                                  ],
                                ),
                          ],
                        ),
                      ),
                    ),
                  ],
                ),
              ),
            ),
            if (editing)
              Positioned(
                right: 0,
                bottom: 0,
                child: MouseRegion(
                  cursor: SystemMouseCursors.resizeDownRight,
                  child: GestureDetector(
                    behavior: HitTestBehavior.opaque,
                    onPanUpdate: (event) => setState(() {
                      width = (w + event.delta.dx).clamp(
                        math.min(168, maxW),
                        maxW,
                      );
                      height = (h + event.delta.dy).clamp(
                        math.min(92, maxH),
                        maxH,
                      );
                    }),
                    child: SizedBox(
                      width: 20,
                      height: 20,
                      child: Icon(
                        LucideIcons.grip,
                        size: 12,
                        color: tokens.textMuted,
                      ),
                    ),
                  ),
                ),
              ),
          ],
        ),
      ),
    );
  }
}
