import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/core/session_media.dart';
import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/session/session_network_panel.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

void main() {
  test('Android FPS reports the acknowledgement separately from intent', () {
    final session = RemoteSessionState.fromJson({
      'platform': 'android',
      'target_fps': 120,
      'supports_high_fps': true,
      'max_fps': 120,
    });
    expect(session.negotiatedFrameRateLabel, isNull);
    expect(session.maxFps, 120);
    final limited = session.copyWith(effectiveTargetFps: 60);
    expect(limited.negotiatedFrameRateLabel, '请求 120 / 已确认 60 fps');
    expect(limited.targetFps, 120);
    expect(limited.copyWith(platform: 'windows').negotiatedFrameRateLabel, isNull);
    expect(limited.copyWith(effectiveTargetFps: 120).negotiatedFrameRateLabel,
        '请求 120 / 已确认 120 fps');
  });

  test('local snapshots keep the release suffix without inventing a version', () {
    expect(LocalDeviceState.fromJson({}).version, isEmpty);
    expect(const LocalDeviceState().versionLabel, '未知');
    for (final version in ['1.8.1', '1.8.1-pre.10.2', '1.8.1-beta.8.pre.10.2']) {
      expect(LocalDeviceState.fromJson({'version': version}).version, version);
    }
  });

  test('formatBitrateBps formats low and high bitrates without fake 0.0 Mbps', () {
    expect(formatBitrateBps(null), '—');
    expect(formatBitrateBps(null, empty: '未知'), '未知');
    expect(formatBitrateBps(0), '0 bps');
    expect(formatBitrateBps(9286), '9 Kbps');
    expect(formatBitrateBps(491330), '491 Kbps');
    expect(formatBitrateBps(1600000), '1.6 Mbps');
  });

  test('SessionNetworkStats.mergeFromJson preserves metadata across split mobile events', () {
    final afterHostInfo = const SessionNetworkStats().mergeFromJson({
      'remote_version': '1.8.0-beta.8',
      'capture_method': 'ScreenCaptureKit',
    });
    expect(afterHostInfo.remoteVersion, '1.8.0-beta.8');
    expect(afterHostInfo.captureMethod, 'ScreenCaptureKit');

    final afterStats = afterHostInfo.mergeFromJson({
      'rtt_ms': 9.4,
      'frame_latency_ms': 18.2,
      'receive_fps': 115,
      'raster_fps': 94,
      'playout_wait_ms': 108.17,
      'video_bitrate_bps': 420000,
      'video_loss': 0.0,
      'encrypted': true,
      'codec': 'H.265',
      'hardware_encoder': true,
      'hardware_decoder': true,
      'client_ip': '192.168.1.5',
      'remote_ip': '192.168.1.18',
    });
    expect(afterStats.remoteVersion, '1.8.0-beta.8');
    expect(afterStats.captureMethod, 'ScreenCaptureKit');
    expect(afterStats.frameLatencyMs, 18.2);
    final paused = afterStats.mergeFromJson({'raster_fps': 0});
    expect(paused.rasterFps, 0);
    expect(paused.receiveFps, 115);
    expect(paused.playoutWaitMs, 108.17);
    expect(paused.mergeFromJson({'playout_wait_ms': -1}).playoutWaitMs, isNull);
    expect(afterStats.videoBitrateBps, 420000);
    expect(afterStats.codecName, 'H.265');
    expect(afterStats.hardwareEncoder, isTrue);
    expect(afterStats.hardwareDecoder, isTrue);
    expect(afterStats.clientIp, '192.168.1.5');
    expect(afterStats.remoteIp, '192.168.1.18');
  });

  test('RemoteSessionState.trustRejectMessage translates host rejection reasons', () {
    expect(
      const RemoteSessionState(
        remoteId: '587438370',
        displayName: 'Win',
        trustRejectReason: 'remote_assistance_disabled',
      ).trustRejectMessage,
      '对方未开启「允许他人远程协助」',
    );
    expect(
      const RemoteSessionState(
        remoteId: '587438370',
        displayName: 'Win',
        trustRejectReason: 'public_key_not_trusted',
      ).trustRejectMessage,
      '对方未开启「允许同账号控制本设备」或当前设备未受信任',
    );
    expect(
      const RemoteSessionState(
        remoteId: '587438370',
        displayName: 'Win',
        trustRejectReason: 'confirmation_denied',
      ).trustRejectMessage,
      '对方拒绝了远程连接请求',
    );
  });

  testWidgets('SessionNetworkPanel renders full diagnostics including Kbps, codec, capture, IPs and version', (tester) async {
    final container = ProviderContainer();
    addTearDown(container.dispose);
    final ctrl = container.read(farlinkControllerProvider.notifier);
    ctrl.state = FarlinkAppState(
      snapshot: const CoreSnapshot(
        coreLoaded: true,
        local: LocalDeviceState(
          platform: 'windows',
          version: '1.8.0-beta.8.pre.123456.9',
          lanAddress: '192.168.1.64',
        ),
        sessions: [
          RemoteSessionState(
            remoteId: '394300542',
            displayName: 'MacBook',
            status: 'connected',
            traversal: 'direct',
            platform: 'macos',
            width: 3024,
            height: 1964,
            fps: 60,
            media: SessionMediaState(
              chroma: '420',
              decodedBits: 8,
              texture: 'nv12',
              audioDataEncrypted: true,
            ),
            network: SessionNetworkStats(
              rttMs: 8.5,
              frameLatencyMs: 14.3,
              receiveFps: 115,
              rasterFps: 54,
              playoutWaitMs: 8.6,
              videoBitrateBps: 450000,
              videoLoss: 0.0,
              encrypted: true,
              codecName: 'H.265',
              hardwareEncoder: true,
              hardwareDecoder: true,
              captureMethod: 'ScreenCaptureKit',
              clientIp: '120.245.28.232',
              remoteIp: '221.221.237.141',
              remoteVersion: '1.8.0-beta.8.pre.123456.10',
            ),
          ),
        ],
      ),
      activeSessionId: '394300542',
    );
    final duration = ValueNotifier(const Duration(seconds: 46));
    addTearDown(duration.dispose);

    await tester.pumpWidget(
      UncontrolledProviderScope(
        container: container,
        child: ShadApp(
          theme: buildFarlinkTheme(Brightness.light),
          home: Stack(
            children: [
              SessionNetworkPanel(
                viewport: const Size(1200, 800),
                visible: true,
                duration: duration,
              ),
            ],
          ),
        ),
      ),
    );
    await tester.pump();

    expect(find.text('帧延时 14.3 ms'), findsOneWidget);
    expect(find.text('115 fps'), findsOneWidget);
    expect(find.text('60 fps'), findsOneWidget);
    expect(find.text('54 fps'), findsOneWidget);
    expect(find.text('8.6 ms'), findsOneWidget);
    expect(ctrl.sessionNetworkSummary(), contains('接收 115 fps / 解码输出 60 fps / 渲染取帧 54 fps / 解码前排队 8.6 ms'));
    expect(find.text('450 Kbps'), findsOneWidget);
    expect(find.text('H.265 (硬编 / 硬解)'), findsOneWidget);
    expect(find.text('ScreenCaptureKit'), findsOneWidget);
    expect(find.text('120.245.28.232'), findsOneWidget);
    expect(find.text('221.221.237.141'), findsOneWidget);
    expect(find.text('00:00:46'), findsOneWidget);
    for (final version in ['1.8.0-beta.8.pre.123456.9', '1.8.0-beta.8.pre.123456.10']) {
      final label = tester.widget<Text>(find.text(version));
      expect(label.maxLines, isNull);
      expect(label.softWrap, isTrue);
    }
    expect(
      ctrl.sessionNetworkSummary(),
      contains('控制端版本: 1.8.0-beta.8.pre.123456.9 | 客户端版本: 1.8.0-beta.8.pre.123456.10'),
    );
  });

  test('sessionRouteLabel distinguishes LAN direct from NAT-punched P2P and relay', () {
    expect(
      sessionRouteLabel(traversal: 'lan', lan: false, encrypted: true),
      '局域网直连',
    );
    expect(
      sessionRouteLabel(traversal: 'direct', lan: false, encrypted: true),
      'P2P 打洞',
    );
    expect(
      sessionRouteLabel(traversal: 'direct', lan: true, encrypted: true),
      '局域网直连',
    );
    expect(
      sessionRouteLabel(traversal: 'relay', lan: false, encrypted: true),
      '安全中转连接',
    );
  });
}
