import 'dart:math' as math;
import 'dart:ui';

import 'package:flutter/foundation.dart';
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/farlink_controller.dart';
import '../../core/farlink_models.dart';
import '../../core/session_media.dart';
import '../../theme/farlink_theme.dart';
import 'network_warnings.dart';

typedef _NetworkReadout = ({
  String remoteId,
  String traversal,
  String connectionMode,
  String lanAddress,
  String platform,
  int width,
  int height,
  int fps,
  int? receiveFps,
  int? rasterFps,
  VideoPullStats? pullStats,
  double? playoutWaitMs,
  double? decodeTimeMs,
  int targetFps,
  String? negotiatedFrameRateLabel,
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
    connectionMode: session.connectionMode,
    lanAddress: session.lanAddress,
    platform: session.platform,
    width: session.width,
    height: session.height,
    fps: session.fps,
    receiveFps: session.network.receiveFps,
    rasterFps: state.videoPullStats?.fps ?? session.network.rasterFps,
    pullStats: state.videoPullStats,
    playoutWaitMs: session.network.playoutWaitMs,
    decodeTimeMs: session.network.decodeTimeMs,
    targetFps: session.effectiveTargetFps ?? session.targetFps,
    negotiatedFrameRateLabel: session.negotiatedFrameRateLabel,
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
    localVersion: local.versionLabel,
    localLanAddress: local.lanAddress,
  );
}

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
  traversal: s.traversal,
  lan: s.lanAddress.isNotEmpty,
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

String _formatRtt(double? v) {
  if (v == null) return '—';
  return v == v.roundToDouble()
      ? '${v.toStringAsFixed(0)} ms'
      : '${v.toStringAsFixed(1)} ms';
}

/// 顶栏网络图标点击弹出的详细信息菜单，锚定于网络图标正下方。
class SessionNetworkPanel extends ConsumerStatefulWidget {
  const SessionNetworkPanel({
    super.key,
    required this.viewport,
    required this.visible,
    this.anchor,
    this.duration,
    this.onCopyAll,
    this.cardKey,
    this.onClose,
  });

  final Size viewport;
  final bool visible;
  final Rect? anchor;
  final ValueListenable<Duration>? duration;
  final VoidCallback? onCopyAll;
  final Key? cardKey;
  final VoidCallback? onClose;

  @override
  ConsumerState<SessionNetworkPanel> createState() =>
      _SessionNetworkPanelState();
}

class _SessionNetworkPanelState extends ConsumerState<SessionNetworkPanel> {
  final _focusNode = FocusNode();
  final _details = ScrollController();
  double fontSize = 11.5;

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
    WidgetsBinding.instance.addPostFrameCallback((_) {
      if (mounted && widget.visible) _focusNode.requestFocus();
    });
  }

  @override
  void didUpdateWidget(covariant SessionNetworkPanel oldWidget) {
    super.didUpdateWidget(oldWidget);
    if (widget.visible && !oldWidget.visible) {
      WidgetsBinding.instance.addPostFrameCallback((_) {
        if (mounted) _focusNode.requestFocus();
      });
    }
  }

  @override
  void dispose() {
    _details.dispose();
    _focusNode.dispose();
    super.dispose();
  }

  void _recordRtt(double? rtt) {
    if (rtt == null || !rtt.isFinite || rtt < 0) return;
    _rttSum += rtt;
    _rttCount += 1;
    _maxRtt = _maxRtt == null ? rtt : math.max(_maxRtt!, rtt);
  }

  double? get _avgRtt => _rttCount > 0 ? _rttSum / _rttCount : null;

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
      if (s.negotiatedFrameRateLabel case final rate?) '帧率协商: $rate',
      '网络延时: 当前 $rttNow / 平均 $rttAvg / 最高 $rttMax',
      '帧率: ${formatVideoRates(s.receiveFps, s.fps, s.rasterFps, s.playoutWaitMs)} | 丢包率: ${s.videoLoss != null ? '${(s.videoLoss! * 100).toStringAsFixed(1)}%' : '0.0%'} | 带宽占用: ${formatBitrateBps(s.videoBitrateBps, empty: '未知')}',
      if (s.pullStats case final stats?) formatVideoPullStats(stats),
    ].join('\n');
    Clipboard.setData(ClipboardData(text: lines));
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
    const margin = 8.0;
    final isMac = defaultTargetPlatform == TargetPlatform.macOS;
    final maxW = math.max(220.0, widget.viewport.width - margin * 2);
    final maxH = math.max(180.0, widget.viewport.height - margin * 2);
    final w = isMac
        ? math.min(320.0, widget.viewport.width - margin * 2)
        : 340.0.clamp(math.min(240.0, maxW), maxW).toDouble();
    final h = isMac
        ? math.min(530.0, widget.viewport.height - margin * 2)
        : 520.0.clamp(math.min(180.0, maxH), maxH).toDouble();
    final anchor = widget.anchor;
    final desiredLeft = anchor != null ? anchor.center.dx - w / 2 : 14.0;
    final desiredTop = anchor != null ? anchor.bottom + 6 : 52.0;
    final left = desiredLeft
        .clamp(margin, math.max(margin, widget.viewport.width - w - margin))
        .toDouble();
    final top = desiredTop
        .clamp(margin, math.max(margin, widget.viewport.height - h - margin))
        .toDouble();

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

    Widget closeButton() => ShadButton.ghost(
      width: 24,
      height: 24,
      padding: EdgeInsets.zero,
      onPressed: widget.onClose,
      child: Icon(
        LucideIcons.x,
        size: 13.5,
        color: tokens.textSecondary,
      ),
    );

    final scaledSize = isMac ? MediaQuery.textScalerOf(context).scale(12) : 12.0;
    // 窄窗或大字号下，标题和复制按钮随详情一起滚动，避免挤占内容区。
    final stacked = isMac && w < 16 * scaledSize;
    final scrollAll = isMac && (stacked || h < 180 || scaledSize > 16);
    final inset = w < 180 ? 8.0 : 14.0;
    final ink = isDark ? const Color(0xFFF3F4F6) : const Color(0xFF0B111B);
    final rule = isDark ? const Color(0xFF42454C) : const Color(0xFFE7E8EB);

    Widget macHeader() => Container(
      padding: const EdgeInsets.symmetric(vertical: 13),
      margin: const EdgeInsets.only(bottom: 8),
      decoration: BoxDecoration(border: Border(bottom: BorderSide(color: rule))),
      child: Row(
        children: [
          Expanded(
            child: DefaultTextStyle(
              style: TextStyle(
                fontSize: 13,
                fontWeight: FontWeight.w700,
                color: ink,
              ),
              child: Wrap(
                crossAxisAlignment: WrapCrossAlignment.center,
                children: [
                  SizedBox(
                    width: 26,
                    child: Row(
                      crossAxisAlignment: CrossAxisAlignment.end,
                      children: [
                        for (final bar in const [7.0, 12.0, 16.0])
                          Container(
                            width: 3,
                            height: bar,
                            margin: const EdgeInsets.only(right: 3.5),
                            decoration: BoxDecoration(
                              color: tokens.onlineGreen,
                              borderRadius: BorderRadius.circular(2),
                            ),
                          ),
                      ],
                    ),
                  ),
                  const Text('网络延时'),
                  Text(
                    ': ${_formatRtt(rtt)}',
                    style: TextStyle(
                      color: rtt != null && rtt > 40 ? rttColor(rtt) : ink,
                    ),
                  ),
                ],
              ),
            ),
          ),
          if (widget.onClose != null) closeButton(),
        ],
      ),
    );

    Widget metricRow(String label, String value, {Color? valueColor, bool wrap = false}) {
      if (isMac) {
        const style = TextStyle(fontSize: 12, height: 20 / 12);
        final name = Text(
          label,
          style: style.copyWith(
            color: isDark ? const Color(0xFFB8BBC3) : const Color(0xFF696E77),
          ),
        );
        final data = Text(
          value,
          softWrap: true,
          textAlign: TextAlign.left,
          style: style.copyWith(
            color: valueColor ?? ink,
            fontWeight: FontWeight.w500,
            fontFeatures: const [FontFeature.tabularFigures()],
          ),
        );
        if (stacked) {
          return Column(
            crossAxisAlignment: CrossAxisAlignment.stretch,
            children: [name, data],
          );
        }
        return Row(
          crossAxisAlignment: CrossAxisAlignment.start,
          children: [
            SizedBox(width: math.min(100.0, w * 0.36), child: name),
            Expanded(child: data),
          ],
        );
      }
      return Padding(
        padding: const EdgeInsets.symmetric(vertical: 2),
        child: Row(
          children: [
            ConstrainedBox(
              constraints: const BoxConstraints(minWidth: 72, maxWidth: 96),
              child: Text(
                label,
                maxLines: 1,
                overflow: TextOverflow.ellipsis,
                style: TextStyle(fontSize: fontSize, color: tokens.textMuted),
              ),
            ),
            const SizedBox(width: 8),
            Expanded(
              child: Text(
                value,
                maxLines: wrap ? null : 1,
                overflow: wrap ? TextOverflow.clip : TextOverflow.ellipsis,
                softWrap: wrap,
                textAlign: TextAlign.end,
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
      height: isMac ? 0.5 : 1,
      margin: const EdgeInsets.symmetric(vertical: 6),
      color: isMac
          ? rule
          : (isDark ? const Color(0x22FFFFFF) : const Color(0x16000000)),
    );

    Widget scrollDetails(Widget content) {
      if (!isMac) return SingleChildScrollView(child: content);
      return ScrollConfiguration(
        behavior: ScrollConfiguration.of(context).copyWith(scrollbars: false),
        child: RawScrollbar(
          controller: _details,
          thumbVisibility: true,
          thumbColor: tokens.textMuted.withValues(alpha: .5),
          thickness: 4,
          radius: const Radius.circular(3),
          child: SingleChildScrollView(
            controller: _details,
            padding: const EdgeInsets.only(right: 7),
            child: content,
          ),
        ),
      );
    }

    Widget copyButton() => ShadButton.outline(
      size: ShadButtonSize.sm,
      height: scrollAll ? 0 : 28,
      expands: scrollAll ? true : null,
      padding: scrollAll ? const EdgeInsets.symmetric(vertical: 7) : null,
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

    final card = Positioned(
      key: const ValueKey('session-network-popover-card'),
      left: left,
      top: top,
      width: w,
      height: h,
      child: ClipRRect(
        key: widget.cardKey,
        borderRadius: farlinkPanelRadius,
        child: BackdropFilter(
          enabled: !isMac,
          filter: ImageFilter.blur(sigmaX: 20, sigmaY: 20),
          child: DecoratedBox(
            decoration: BoxDecoration(
              color: isMac
                  ? (isDark ? const Color(0xFF24262B) : const Color(0xFFFFFFFF))
                  : isDark
                  ? const Color(0xE01D2026)
                  : const Color(0xECF4F5F7),
              border: Border.all(
                color: isMac
                    ? rule
                    : isDark
                    ? const Color(0x2BFFFFFF)
                    : const Color(0xAAFFFFFF),
              ),
              borderRadius: farlinkPanelRadius,
              boxShadow: const [
                BoxShadow(
                  color: Color(0x30000000),
                  blurRadius: 20,
                  offset: Offset(0, 8),
                ),
              ],
            ),
            child: Padding(
              padding: isMac
                  ? EdgeInsets.fromLTRB(inset, 0, inset, 10)
                  : const EdgeInsets.fromLTRB(12, 10, 12, 10),
              child: Column(
                crossAxisAlignment: CrossAxisAlignment.stretch,
                children: [
                  if (isMac && !scrollAll) macHeader(),
                  if (!isMac) Row(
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
                        padding: const EdgeInsets.symmetric(
                          horizontal: 6,
                          vertical: 2,
                        ),
                        decoration: BoxDecoration(
                          color: tokens.keycapBg,
                          borderRadius: farlinkButtonRadius,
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
                      if (widget.onClose != null) closeButton(),
                    ],
                  ),
                  if (!isMac) const SizedBox(height: 6),
                  Expanded(
                    child: scrollDetails(
                      Column(
                        crossAxisAlignment: CrossAxisAlignment.stretch,
                        children: [
                          if (isMac) ...[
                            if (scrollAll) macHeader(),
                            metricRow(
                              '帧延时',
                              s.frameLatencyMs == null
                                  ? '—'
                                  : '${s.frameLatencyMs!.toStringAsFixed(1)} ms',
                            ),
                            metricRow(
                              '平均延时',
                              _formatRtt(avgRtt),
                              valueColor: rttColor(avgRtt),
                            ),
                            metricRow(
                              '最高延时',
                              _formatRtt(maxRtt),
                              valueColor: rttColor(maxRtt),
                            ),
                          ] else Container(
                            padding: const EdgeInsets.symmetric(
                              horizontal: 10,
                              vertical: 8,
                            ),
                            decoration: BoxDecoration(
                              color: isDark
                                  ? const Color(0x14FFFFFF)
                                  : const Color(0x99FFFFFF),
                              borderRadius: farlinkFieldRadius,
                              border: Border.all(
                                color: isDark
                                    ? const Color(0x1CFFFFFF)
                                    : tokens.border,
                              ),
                            ),
                            child: Column(
                              crossAxisAlignment: CrossAxisAlignment.stretch,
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
                                        value: _formatRtt(rtt),
                                        color: rttColor(rtt),
                                      ),
                                    ),
                                    Expanded(
                                      child: _RttStatCell(
                                        label: '平均延时',
                                        value: _formatRtt(avgRtt),
                                        color: rttColor(avgRtt),
                                      ),
                                    ),
                                    Expanded(
                                      child: _RttStatCell(
                                        label: '最高延时',
                                        value: _formatRtt(maxRtt),
                                        color: rttColor(maxRtt),
                                      ),
                                    ),
                                  ],
                                ),
                              ],
                            ),
                          ),
                          divider(),
                          if (s.negotiatedFrameRateLabel case final rate?)
                            metricRow('帧率协商', rate),
                          if (s.receiveFps case final fps?)
                            metricRow('接收帧率', '$fps fps'),
                          metricRow('解码输出', s.fps > 0 || s.receiveFps != null
                              ? '${s.fps} fps' : '—'),
                          if (s.rasterFps case final fps?)
                            metricRow('渲染取帧', '$fps fps'),
                          if (s.pullStats?.presentedFps case final fps?)
                            metricRow('系统呈现', '$fps fps'),
                          if (s.pullStats?.waitMs case final wait?)
                            metricRow('平均等待取帧', '${wait.toStringAsFixed(1)} ms'),
                          if (s.pullStats?.maxGapMs case final gap?)
                            metricRow('最长取帧间隔', '${gap.toStringAsFixed(1)} ms'),
                          if (s.pullStats case final stats?)
                            metricRow('取帧前跳过', '${stats.skipped} 帧'),
                          if (s.playoutWaitMs case final wait?)
                            metricRow('解码前排队', '${wait.toStringAsFixed(1)} ms',
                                valueColor: latencyWarning(wait)),
                          metricRow(
                            '丢包率',
                            s.videoLoss != null
                                ? '${(s.videoLoss! * 100).toStringAsFixed(1)}%'
                                : '0.0%',
                            valueColor: lossWarning(s.videoLoss),
                          ),
                          metricRow(
                            '带宽占用',
                            formatBitrateBps(s.videoBitrateBps),
                            valueColor: bitrateWarning(s.videoBitrateBps, s.fps,
                                s.qualityPreset, s.bitrateCapBps),
                          ),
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
                          ...() {
                            final activeFps = (s.fps > 0
                                    ? s.fps
                                    : (s.receiveFps ?? s.targetFps))
                                .clamp(15, 240);
                            final budgetMs = 1000.0 / activeFps;
                            final megapixels = (s.width > 0 && s.height > 0)
                                ? (s.width * s.height) / 1000000.0
                                : 2.07;
                            final codecFactor = codecStr == 'AV1'
                                ? 1.35
                                : codecStr == 'H.265'
                                ? 1.15
                                : 1.0;
                            final is444 = s.videoFormat.contains('4:4:4');
                            final chromaFactor = is444 ? 1.45 : 1.0;
                            final decMeasured = s.decodeTimeMs;
                            final double decPct;
                            final String decTag;
                            if (decMeasured != null && decMeasured > 0) {
                              decPct = ((decMeasured / budgetMs) * 100.0)
                                  .clamp(1.0, 100.0);
                              decTag =
                                  '${decPct.round()}% (${decMeasured.toStringAsFixed(1)} ms)';
                            } else {
                              final base = s.hardwareDecoder == false ? 3.8 : 1.1;
                              final est = (base *
                                      megapixels *
                                      (activeFps / 60.0) *
                                      codecFactor *
                                      chromaFactor)
                                  .clamp(2.0, 99.0);
                              decPct = est;
                              decTag = '约 ${est.round()}%';
                            }
                            final encBase = s.hardwareEncoder == false ? 6.2 : 1.8;
                            final bitrateFactor = s.videoBitrateBps != null &&
                                    s.videoBitrateBps! > 0
                                ? (s.videoBitrateBps! / 25000000.0).clamp(0.5, 2.2)
                                : 1.0;
                            final fpsDropBoost =
                                (s.targetFps > 30 &&
                                        s.receiveFps != null &&
                                        s.receiveFps! > 0 &&
                                        s.receiveFps! < s.targetFps * 0.85)
                                    ? 1.35
                                    : 1.0;
                            final encPct = (encBase *
                                    megapixels *
                                    (activeFps / 60.0) *
                                    codecFactor *
                                    chromaFactor *
                                    (0.75 + 0.25 * bitrateFactor) *
                                    fpsDropBoost)
                                .clamp(2.0, 99.0);
                            Color? loadColor(double pct) {
                              if (pct >= 85) return const Color(0xFFFF4D4F);
                              if (pct >= 60) return const Color(0xFFFAAD14);
                              return null;
                            }
                            return [
                              metricRow(
                                '被控编码压力',
                                '约 ${encPct.round()}%',
                                valueColor: loadColor(encPct),
                              ),
                              metricRow(
                                '主控解码压力',
                                decTag,
                                valueColor: loadColor(decPct),
                              ),
                            ];
                          }(),
                          metricRow('采集方式', s.captureMethod ?? '未知'),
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
                          metricRow(
                            '传输加密',
                            sessionEncryptionLabel(
                              s.encrypted,
                              s.audioDataEncrypted,
                            ),
                          ),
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
                          metricRow('控制端版本', s.localVersion, wrap: true),
                          metricRow('客户端版本', s.remoteVersion ?? '未知', wrap: true),
                          if (scrollAll) ...[
                            const SizedBox(height: 6),
                            copyButton(),
                          ],
                        ],
                      ),
                    ),
                  ),
                  if (!scrollAll) ...[
                    const SizedBox(height: 6),
                    copyButton(),
                  ],
                ],
              ),
            ),
          ),
        ),
      ),
    );

    if (widget.onClose == null) return card;
    return Focus(
      focusNode: _focusNode,
      onKeyEvent: (_, event) {
        if (event is KeyDownEvent &&
            event.logicalKey == LogicalKeyboardKey.escape) {
          widget.onClose?.call();
          return KeyEventResult.handled;
        }
        return KeyEventResult.ignored;
      },
      child: Stack(
        children: [
          Positioned.fill(
            child: GestureDetector(
              behavior: HitTestBehavior.opaque,
              onTap: widget.onClose,
              excludeFromSemantics: true,
            ),
          ),
          card,
        ],
      ),
    );
  }
}

String _shortResolutionLabel(int width, int height) {
  if (width <= 0 || height <= 0) return '—';
  final longEdge = math.max(width, height);
  final shortEdge = math.min(width, height);
  if (longEdge >= 3800 || shortEdge >= 2100) return '4K';
  if (longEdge >= 2500 || shortEdge >= 1400) return '2K';
  if (shortEdge >= 1000) return '1080P';
  if (shortEdge >= 700) return '720P';
  return '${shortEdge}P';
}

String _uuChannelTag(_NetworkReadout s) {
  if (s.lanAddress.isNotEmpty || s.traversal == 'lan') return 'UDP LAN';
  return switch (s.traversal) {
    'direct' => 'UDP P2P',
    'relay' => 'RELAY',
    _ => 'UDP',
  };
}

String _formatHudClock(Duration d) {
  final secs = d.inSeconds < 0 ? 0 : d.inSeconds;
  final h = (secs ~/ 3600).toString().padLeft(2, '0');
  final m = ((secs ~/ 60) % 60).toString().padLeft(2, '0');
  final s = (secs % 60).toString().padLeft(2, '0');
  return '$h:$m:$s';
}

/// UU 远程风格半透明、点击穿透、单列纯数值悬浮网络状态条（桌面端默认右下角）。
class SessionNetworkHudOverlay extends ConsumerStatefulWidget {
  const SessionNetworkHudOverlay({
    super.key,
    required this.viewport,
    required this.visible,
    this.cardKey,
    this.duration,
    this.onClose,
  });

  final Size viewport;
  final Key? cardKey;
  final bool visible;
  final ValueListenable<Duration>? duration;
  final VoidCallback? onClose;

  @override
  ConsumerState<SessionNetworkHudOverlay> createState() =>
      _SessionNetworkHudOverlayState();
}

class _SessionNetworkHudOverlayState
    extends ConsumerState<SessionNetworkHudOverlay> {

  @override
  Widget build(BuildContext context) {
    if (!widget.visible ||
        widget.viewport.width < 120 ||
        widget.viewport.height < 100) {
      return const SizedBox.shrink();
    }
    final s = ref.watch(farlinkControllerProvider.select(_networkReadout));
    if (s == null) return const SizedBox.shrink();
    final uiPrefs = ref.watch(
      farlinkControllerProvider.select(
        (v) => (
          opacity: v.statsOverlayOpacity,
          showLabels: v.statsOverlayShowLabels,
        ),
      ),
    );

    const fg = Color(0xFFF3F4F6);
    const muted = Color(0xFFB4BAC6);
    final lossText = s.videoLoss != null
        ? '${(s.videoLoss! * 100).toStringAsFixed(1)}% loss'
        : '0.0% loss';
    final frmText = s.frameLatencyMs != null
        ? '${s.frameLatencyMs!.round()} ms frm.'
        : null;
    final resText = _shortResolutionLabel(s.width, s.height);

    Widget buildColumn(Duration elapsed) {
      final rows = <(String, String, Color?)>[
        ('时长', _formatHudClock(elapsed), null),
        ('通道', _uuChannelTag(s), null),
        (s.rasterFps == null ? '解码输出' : '渲染取帧', '${s.rasterFps ?? s.fps} fps', null),
        ('带宽', formatBitrateBps(s.videoBitrateBps),
          bitrateWarning(s.videoBitrateBps, s.fps, s.qualityPreset, s.bitrateCapBps)),
        ('延迟', _formatRtt(s.rttMs), latencyWarning(s.rttMs)),
        if (frmText != null) ('帧延迟', frmText, latencyWarning(s.frameLatencyMs)),
        ('丢包', lossText, lossWarning(s.videoLoss)),
        if (resText != '—') ('画质', resText, null),
      ];
      return DefaultTextStyle(
        style: const TextStyle(
          fontSize: 11.5,
          height: 1.32,
          color: fg,
          fontFeatures: [FontFeature.tabularFigures()],
        ),
        child: Column(
          crossAxisAlignment: CrossAxisAlignment.start,
          mainAxisSize: MainAxisSize.min,
          children: [
            for (final (label, val, warning) in rows)
              Text.rich(
                TextSpan(
                  children: [
                    if (uiPrefs.showLabels)
                      TextSpan(
                        text: '$label ',
                        style: const TextStyle(color: muted, fontSize: 10.5),
                      ),
                    TextSpan(text: val, style: warning == null ? null : TextStyle(color: warning)),
                  ],
                ),
                maxLines: 1,
                softWrap: false,
              ),
          ],
        ),
      );
    }

    final content = widget.duration != null
        ? ValueListenableBuilder<Duration>(
            valueListenable: widget.duration!,
            builder: (_, d, __) => buildColumn(d),
          )
        : buildColumn(Duration.zero);

    return Positioned(
      key: const ValueKey('session-network-hud'),
      right: 14,
      bottom: 14,
      child: IgnorePointer(
        key: widget.cardKey,
        child: Container(
          padding: const EdgeInsets.symmetric(horizontal: 10, vertical: 7),
          decoration: BoxDecoration(
            color: const Color(0xFF1F232B).withValues(alpha: uiPrefs.opacity),
            borderRadius: farlinkFieldRadius,
          ),
          child: content,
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
