import 'dart:math' as math;
import 'dart:ui';

import 'package:flutter/foundation.dart';
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/farlink_controller.dart';
import '../../core/session_media.dart';
import '../../theme/farlink_theme.dart';

/// 会话内网络状态浮层 (`05-界面结构.md` §13.11 & `02-artifacts/07-netinfo-fields.txt`).
class SessionNetworkPanel extends ConsumerStatefulWidget {
  const SessionNetworkPanel({
    super.key,
    required this.viewport,
    required this.visible,
    this.duration,
    this.onCopyAll,
    this.onClose,
  });

  final Size viewport;
  final bool visible;
  final ValueListenable<Duration>? duration;
  final VoidCallback? onCopyAll;
  final VoidCallback? onClose;

  @override
  ConsumerState<SessionNetworkPanel> createState() =>
      _SessionNetworkPanelState();
}

typedef _NetworkReadout = ({
  String remoteId,
  String traversal,
  String lanAddress,
  String platform,
  int width,
  int height,
  int fps,
  int qualityPreset,
  int bitrateCapBps,
  String videoFormat,
  String? turnDetail,
  bool customBitrateEnabled,
  bool privacyAvailable,
  bool privacyActive,
  double? rttMs,
  double? frameLatencyMs,
  int? videoBitrateBps,
  double? videoLoss,
  bool? encrypted,
  bool? audioDataEncrypted,
  String? codecName,
  bool? hardwareEncoder,
  bool? hardwareDecoder,
  String? captureMethod,
  String? clientIp,
  String? remoteIp,
  String? remoteVersion,
  String localPlatform,
  String localVersion,
  String localLanAddress,
});

_NetworkReadout? _networkReadout(FarlinkAppState state) {
  final session = state.activeSession;
  if (session == null) return null;
  final local = state.snapshot.local;
  return (
    remoteId: session.remoteId,
    traversal: session.traversal,
    lanAddress: session.lanAddress,
    platform: session.platform,
    width: session.width,
    height: session.height,
    fps: session.fps,
    qualityPreset: session.qualityPreset,
    bitrateCapBps: session.bitrateCapBps,
    videoFormat: session.media.videoFormatLabel,
    turnDetail: session.media.turnDetail,
    customBitrateEnabled: session.customBitrateEnabled,
    privacyAvailable: session.privacyAvailable,
    privacyActive: session.privacyActive,
    rttMs: session.network.rttMs,
    frameLatencyMs: session.network.frameLatencyMs,
    videoBitrateBps: session.network.videoBitrateBps,
    videoLoss: session.network.videoLoss,
    encrypted: session.network.encrypted,
    audioDataEncrypted: session.media.audioDataEncrypted,
    codecName: session.network.codecName,
    hardwareEncoder: session.network.hardwareEncoder,
    hardwareDecoder: session.network.hardwareDecoder,
    captureMethod: session.network.captureMethod,
    clientIp: session.network.clientIp,
    remoteIp: session.network.remoteIp,
    remoteVersion: session.network.remoteVersion,
    localPlatform: local.platform,
    localVersion: local.version,
    localLanAddress: local.lanAddress,
  );
}

enum _NetworkGroup {
  latency('网络延时（当前 / 平均 / 最高）'),
  fluency('流畅度（帧率 / 丢包率 / 带宽）'),
  codec('编解码（画质 / 编码 / 采集）'),
  connection('连接标识（IP / 系统 / 版本 / 通道）');

  const _NetworkGroup(this.label);
  final String label;
}

class _SessionNetworkPanelState extends ConsumerState<SessionNetworkPanel> {
  final Set<_NetworkGroup> groups = _NetworkGroup.values.toSet();
  Offset? position;
  double width = 340;
  double height = 548;
  double fontSize = 11.5;
  bool showLabels = true;
  bool editing = false;

  String? _lastRemoteId;
  double _rttSum = 0;
  int _rttCount = 0;
  double? _maxRtt;

  @override
  void initState() {
    super.initState();
    final initial = _networkReadout(ref.read(farlinkControllerProvider));
    if (initial != null) {
      _lastRemoteId = initial.remoteId;
      _recordRtt(initial.rttMs);
    }
  }

  void _recordRtt(double? rtt) {
    if (rtt == null || !rtt.isFinite || rtt < 0) return;
    _rttSum += rtt;
    _rttCount += 1;
    _maxRtt = _maxRtt == null ? rtt : math.max(_maxRtt!, rtt);
  }

  double? get _avgRtt => _rttCount > 0 ? _rttSum / _rttCount : null;

  String _formatDuration(Duration? d) {
    if (d == null) return '—';
    final s = d.inSeconds;
    return [
      s ~/ 3600,
      s ~/ 60 % 60,
      s % 60,
    ].map((n) => n.toString().padLeft(2, '0')).join(':');
  }

  String _channelLabel(_NetworkReadout s) => sessionRouteLabel(
    traversal: s.traversal, lan: s.lanAddress.isNotEmpty,
    encrypted: s.audioDataEncrypted ?? s.encrypted,
  );

  String _qualityLabel(_NetworkReadout s) {
    if (s.customBitrateEnabled && s.bitrateCapBps > 0) {
      return '自定义 ${(s.bitrateCapBps / 1000000).round()}M';
    }
    return switch (s.qualityPreset) {
      0 => '原画',
      1 => '超清',
      2 => '高清',
      3 => '标清',
      4 => '省流',
      _ => '自动',
    };
  }

  void _copyDefault(_NetworkReadout s) {
    final durText = _formatDuration(widget.duration?.value);
    final rttNow = s.rttMs != null ? '${s.rttMs!.toStringAsFixed(0)} ms' : '未知';
    final rttAvg = _avgRtt != null ? '${_avgRtt!.toStringAsFixed(0)} ms' : rttNow;
    final rttMax = _maxRtt != null ? '${_maxRtt!.toStringAsFixed(0)} ms' : rttNow;
    final clientIp =
        s.clientIp ?? (s.localLanAddress.isNotEmpty ? s.localLanAddress : '未知');
    final remoteIp =
        s.remoteIp ?? (s.lanAddress.isNotEmpty ? s.lanAddress : '未知');
    final lines = [
      '控制端系统: ${s.localPlatform} | 客户端系统: ${s.platform}',
      '控制端版本: ${s.localVersion} | 客户端版本: ${s.remoteVersion ?? '未知'}',
      '控制端IP: $clientIp | 被控端IP: $remoteIp',
      '实际路由: ${_channelLabel(s)} | 加密: ${sessionEncryptionLabel(s.encrypted, s.audioDataEncrypted)} | 连接时间: $durText',
      if (s.turnDetail case final turn?) '单次中转: $turn',
      '输出格式: ${s.videoFormat}',
      '网络延时: 当前 $rttNow / 平均 $rttAvg / 最高 $rttMax',
      '帧率: ${s.fps > 0 ? '${s.fps} fps' : '未知'} | 丢包率: ${s.videoLoss != null ? '${(s.videoLoss! * 100).toStringAsFixed(1)}%' : '0.0%'} | 带宽占用: ${s.videoBitrateBps != null ? '${(s.videoBitrateBps! / 1000000).toStringAsFixed(1)} Mbps' : '未知'}',
    ].join('\n');
    Clipboard.setData(ClipboardData(text: lines));
  }

  Future<void> _configureFields() async {
    await showShadDialog<void>(
      context: context,
      builder: (context) => StatefulBuilder(
        builder: (context, dialogState) {
          void change(VoidCallback action) {
            setState(action);
            dialogState(() {});
          }

          return ShadDialog(
            title: const Text('网络状态显示设置'),
            actions: [
              ShadButton.outline(
                onPressed: () => Navigator.of(context).pop(),
                child: const Text('完成'),
              ),
            ],
            child: SizedBox(
              width: 310,
              child: Column(
                mainAxisSize: MainAxisSize.min,
                crossAxisAlignment: CrossAxisAlignment.start,
                children: [
                  for (final group in _NetworkGroup.values)
                    Padding(
                      padding: const EdgeInsets.symmetric(vertical: 4),
                      child: ShadCheckbox(
                        value: groups.contains(group),
                        onChanged: (value) => change(() {
                          if (value) {
                            groups.add(group);
                          } else if (groups.length > 1) {
                            groups.remove(group);
                          }
                        }),
                        label: Text(group.label),
                      ),
                    ),
                  Padding(
                    padding: const EdgeInsets.symmetric(vertical: 4),
                    child: ShadCheckbox(
                      value: showLabels,
                      onChanged: (value) => change(() => showLabels = value),
                      label: const Text('显示字段名'),
                    ),
                  ),
                  const SizedBox(height: 10),
                  Text('字号 ${fontSize.toStringAsFixed(1)}'),
                  ShadSlider(
                    initialValue: fontSize,
                    min: 10,
                    max: 16,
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
        widget.viewport.width < 120 ||
        widget.viewport.height < 120) {
      return const SizedBox.shrink();
    }
    ref.listen<_NetworkReadout?>(
      farlinkControllerProvider.select(_networkReadout),
      (prev, next) {
        if (next == null) return;
        if (next.remoteId != _lastRemoteId) {
          _lastRemoteId = next.remoteId;
          _rttSum = 0;
          _rttCount = 0;
          _maxRtt = null;
          _recordRtt(next.rttMs);
        } else if (prev?.rttMs != next.rttMs || _rttCount == 0) {
          _recordRtt(next.rttMs);
        }
      },
    );
    final s = ref.watch(farlinkControllerProvider.select(_networkReadout));
    if (s == null) return const SizedBox.shrink();
    if (_lastRemoteId != s.remoteId) {
      _lastRemoteId = s.remoteId;
      _rttSum = 0;
      _rttCount = 0;
      _maxRtt = null;
      _recordRtt(s.rttMs);
    } else if (_rttCount == 0 && s.rttMs != null) {
      _recordRtt(s.rttMs);
    }

    final tokens = FarlinkTokens.of(context);
    final isDark = ShadTheme.of(context).brightness == Brightness.dark;
    final maxW = widget.viewport.width - 16;
    final maxH = widget.viewport.height - 16;
    final w = width.clamp(math.min(240.0, maxW), maxW);
    final h = height.clamp(math.min(160.0, maxH), maxH);
    final offset = position ?? const Offset(14, 52);
    final at = Offset(
      offset.dx.clamp(8.0, math.max(8.0, widget.viewport.width - w - 8)),
      offset.dy.clamp(8.0, math.max(8.0, widget.viewport.height - h - 8)),
    );

    final channelLabel = _channelLabel(s);
    final rtt = s.rttMs;
    final avgRtt = _avgRtt;
    final maxRtt = _maxRtt;
    Color rttColor(double? v) {
      if (v == null) return tokens.textPrimary;
      if (v <= 40) return tokens.onlineGreen;
      if (v <= 100) return tokens.warning;
      return tokens.danger;
    }

    String formatRtt(double? v) {
      if (v == null) return '—';
      return v == v.roundToDouble()
          ? '${v.toStringAsFixed(0)} ms'
          : '${v.toStringAsFixed(1)} ms';
    }

    final header = Row(
      children: [
        Text(
          '网络状态',
          style: TextStyle(
            fontSize: 12.5,
            fontWeight: FontWeight.w600,
            color: tokens.textPrimary,
          ),
        ),
        const SizedBox(width: 6),
        Container(
          padding: const EdgeInsets.symmetric(horizontal: 6, vertical: 2),
          decoration: BoxDecoration(
            color: tokens.keycapBg,
            borderRadius: BorderRadius.circular(5),
          ),
          child: Text(
            channelLabel,
            style: TextStyle(
              fontSize: 10.5,
              fontWeight: FontWeight.w500,
              color: tokens.keycapText,
            ),
          ),
        ),
        const Spacer(),
        if (editing)
          ShadButton.ghost(
            width: 24,
            height: 24,
            padding: EdgeInsets.zero,
            onPressed: _configureFields,
            child: Semantics(
              label: '选择字段与字号',
              child: Icon(
                LucideIcons.slidersHorizontal,
                size: 13.5,
                color: tokens.textSecondary,
              ),
            ),
          ),
        ShadButton.ghost(
          width: 24,
          height: 24,
          padding: EdgeInsets.zero,
          onPressed: () => setState(() => editing = !editing),
          child: Semantics(
            label: editing ? '锁定位置' : '编辑位置',
            child: Icon(
              editing ? LucideIcons.lockOpen : LucideIcons.lock,
              size: 13.5,
              color: editing ? tokens.keycapText : tokens.textSecondary,
            ),
          ),
        ),
        if (widget.onClose != null)
          ShadButton.ghost(
            width: 24,
            height: 24,
            padding: EdgeInsets.zero,
            onPressed: widget.onClose,
            child: Icon(LucideIcons.x, size: 13.5, color: tokens.textSecondary),
          ),
      ],
    );

    Widget metricRow(String label, String value, {Color? valueColor}) {
      return Padding(
        padding: const EdgeInsets.symmetric(vertical: 2),
        child: Row(
          children: [
            if (showLabels)
              ConstrainedBox(
                constraints: const BoxConstraints(minWidth: 72, maxWidth: 96),
                child: Text(
                  label,
                  maxLines: 1,
                  overflow: TextOverflow.ellipsis,
                  style: TextStyle(
                    fontSize: fontSize,
                    color: tokens.textMuted,
                  ),
                ),
              ),
            if (showLabels) const SizedBox(width: 8),
            Expanded(
              child: Text(
                value,
                maxLines: 1,
                overflow: TextOverflow.ellipsis,
                textAlign: showLabels ? TextAlign.end : TextAlign.start,
                style: TextStyle(
                  fontSize: fontSize,
                  fontWeight: FontWeight.w500,
                  color: valueColor ?? tokens.textPrimary,
                  fontFeatures: const [FontFeature.tabularFigures()],
                ),
              ),
            ),
          ],
        ),
      );
    }

    Widget divider() => Container(
      height: 1,
      margin: const EdgeInsets.symmetric(vertical: 6),
      color: isDark ? const Color(0x22FFFFFF) : const Color(0x16000000),
    );

    final resolutionStr =
        s.width > 0 && s.height > 0 ? '${s.width}×${s.height}' : '未知';
    final codecStr = s.codecName ?? '未知';
    final encKind = switch (s.hardwareEncoder) {
      true => '硬编',
      false => '软编',
      null => '未知',
    };
    final decKind = switch (s.hardwareDecoder) {
      true => '硬解',
      false => '软解',
      null => '未知',
    };
    final clientIp =
        s.clientIp ?? (s.localLanAddress.isNotEmpty ? s.localLanAddress : '未知');
    final remoteIp =
        s.remoteIp ?? (s.lanAddress.isNotEmpty ? s.lanAddress : '未知');

    return Positioned(
      left: at.dx,
      top: at.dy,
      width: w.toDouble(),
      height: h.toDouble(),
      child: ClipRRect(
        borderRadius: BorderRadius.circular(12),
        child: BackdropFilter(
          filter: ImageFilter.blur(sigmaX: 20, sigmaY: 20),
          child: DecoratedBox(
            decoration: BoxDecoration(
              color: isDark
                  ? const Color(0xE01D2026)
                  : const Color(0xECF4F5F7),
              border: Border.all(
                color: isDark
                    ? const Color(0x2BFFFFFF)
                    : const Color(0xAAFFFFFF),
              ),
              borderRadius: BorderRadius.circular(12),
              boxShadow: const [
                BoxShadow(
                  color: Color(0x30000000),
                  blurRadius: 20,
                  offset: Offset(0, 8),
                ),
              ],
            ),
            child: Stack(
              children: [
                Positioned.fill(
                  child: Padding(
                    padding: const EdgeInsets.fromLTRB(12, 8, 12, 8),
                    child: Column(
                      crossAxisAlignment: CrossAxisAlignment.stretch,
                      children: [
                        if (editing)
                          GestureDetector(
                            behavior: HitTestBehavior.opaque,
                            onPanUpdate: (event) =>
                                setState(() => position = at + event.delta),
                            child: MouseRegion(
                              cursor: SystemMouseCursors.grab,
                              child: header,
                            ),
                          )
                        else
                          header,
                        const SizedBox(height: 6),
                        Expanded(
                          child: SingleChildScrollView(
                            child: Column(
                              crossAxisAlignment: CrossAxisAlignment.stretch,
                              children: [
                                if (groups.contains(_NetworkGroup.latency)) ...[
                                  Container(
                                    padding: const EdgeInsets.symmetric(
                                      horizontal: 10,
                                      vertical: 8,
                                    ),
                                    decoration: BoxDecoration(
                                      color: isDark
                                          ? const Color(0x14FFFFFF)
                                          : const Color(0x99FFFFFF),
                                      borderRadius: BorderRadius.circular(8),
                                      border: Border.all(
                                        color: isDark
                                            ? const Color(0x1CFFFFFF)
                                            : tokens.border,
                                      ),
                                    ),
                                    child: Column(
                                      crossAxisAlignment:
                                          CrossAxisAlignment.stretch,
                                      children: [
                                        Row(
                                          children: [
                                            Text(
                                              '网络延时',
                                              style: TextStyle(
                                                fontSize: 11,
                                                fontWeight: FontWeight.w600,
                                                color: tokens.textSecondary,
                                              ),
                                            ),
                                            const Spacer(),
                                            Text(
                                              '帧延时 ${s.frameLatencyMs != null ? '${s.frameLatencyMs!.toStringAsFixed(1)} ms' : '—'}',
                                              style: TextStyle(
                                                fontSize: 10.5,
                                                color: tokens.textMuted,
                                                fontFeatures: const [
                                                  FontFeature.tabularFigures(),
                                                ],
                                              ),
                                            ),
                                          ],
                                        ),
                                        const SizedBox(height: 6),
                                        Row(
                                          children: [
                                            Expanded(
                                              child: _RttStatCell(
                                                label: '当前',
                                                value: formatRtt(rtt),
                                                color: rttColor(rtt),
                                              ),
                                            ),
                                            Expanded(
                                              child: _RttStatCell(
                                                label: '平均延时',
                                                value: formatRtt(avgRtt),
                                                color: rttColor(avgRtt),
                                              ),
                                            ),
                                            Expanded(
                                              child: _RttStatCell(
                                                label: '最高延时',
                                                value: formatRtt(maxRtt),
                                                color: rttColor(maxRtt),
                                              ),
                                            ),
                                          ],
                                        ),
                                      ],
                                    ),
                                  ),
                                ],
                                if (groups.contains(_NetworkGroup.fluency)) ...[
                                  divider(),
                                  metricRow(
                                    '帧率',
                                    s.fps > 0 ? '${s.fps} fps' : '—',
                                  ),
                                  metricRow(
                                    '丢包率',
                                    s.videoLoss != null
                                        ? '${(s.videoLoss! * 100).toStringAsFixed(1)}%'
                                        : '0.0%',
                                  ),
                                  metricRow(
                                    '带宽占用',
                                    s.videoBitrateBps != null
                                        ? '${(s.videoBitrateBps! / 1000000).toStringAsFixed(1)} Mbps'
                                        : '—',
                                  ),
                                ],
                                if (groups.contains(_NetworkGroup.codec)) ...[
                                  divider(),
                                  metricRow(
                                    '画质',
                                    '$resolutionStr · ${_qualityLabel(s)}',
                                  ),
                                  metricRow('输出格式', s.videoFormat),
                                  metricRow(
                                    '编解码器',
                                    '$codecStr ($encKind / $decKind)',
                                  ),
                                  metricRow(
                                    '采集方式',
                                    s.captureMethod ?? '未知',
                                  ),
                                ],
                                if (groups
                                    .contains(_NetworkGroup.connection)) ...[
                                  divider(),
                                  metricRow(
                                    '防窥屏',
                                    !s.privacyAvailable
                                        ? '—'
                                        : s.privacyActive
                                        ? '开启'
                                        : '关闭',
                                  ),
                                  metricRow('实际路由', channelLabel),
                                  metricRow('传输加密', sessionEncryptionLabel(s.encrypted, s.audioDataEncrypted)),
                                  if (s.turnDetail case final detail?)
                                    metricRow('单次中转', detail),
                                  if (widget.duration != null)
                                    ValueListenableBuilder<Duration>(
                                      valueListenable: widget.duration!,
                                      builder: (_, dur, _) => metricRow(
                                        '连接时间',
                                        _formatDuration(dur),
                                      ),
                                    )
                                  else
                                    metricRow('连接时间', '—'),
                                  metricRow('控制端 IP', clientIp),
                                  metricRow('被控端 IP', remoteIp),
                                  metricRow('控制端系统', s.localPlatform),
                                  metricRow('客户端系统', s.platform),
                                  metricRow('控制端版本', s.localVersion),
                                  metricRow(
                                    '客户端版本',
                                    s.remoteVersion ?? '未知',
                                  ),
                                ],
                              ],
                            ),
                          ),
                        ),
                        const SizedBox(height: 6),
                        ShadButton.outline(
                          size: ShadButtonSize.sm,
                          height: 28,
                          onPressed: widget.onCopyAll ?? () => _copyDefault(s),
                          leading: Icon(
                            LucideIcons.copy,
                            size: 12.5,
                            color: tokens.textPrimary,
                          ),
                          child: const Text(
                            '复制全部信息',
                            style: TextStyle(fontSize: 11.5),
                          ),
                        ),
                      ],
                    ),
                  ),
                ),
                if (editing)
                  Positioned(
                    right: 2,
                    bottom: 2,
                    child: MouseRegion(
                      cursor: SystemMouseCursors.resizeDownRight,
                      child: GestureDetector(
                        behavior: HitTestBehavior.opaque,
                        onPanUpdate: (event) => setState(() {
                          width = (w + event.delta.dx).clamp(
                            math.min(240.0, maxW),
                            maxW,
                          );
                          height = (h + event.delta.dy).clamp(
                            math.min(160.0, maxH),
                            maxH,
                          );
                        }),
                        child: SizedBox(
                          width: 18,
                          height: 18,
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
        ),
      ),
    );
  }
}

class _RttStatCell extends StatelessWidget {
  const _RttStatCell({
    required this.label,
    required this.value,
    required this.color,
  });

  final String label;
  final String value;
  final Color color;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    return Column(
      crossAxisAlignment: CrossAxisAlignment.start,
      children: [
        Text(label, style: TextStyle(fontSize: 10.5, color: tokens.textMuted)),
        const SizedBox(height: 2),
        Text(
          value,
          style: TextStyle(
            fontSize: 13.5,
            fontWeight: FontWeight.w700,
            color: color,
            fontFeatures: const [FontFeature.tabularFigures()],
          ),
        ),
      ],
    );
  }
}
