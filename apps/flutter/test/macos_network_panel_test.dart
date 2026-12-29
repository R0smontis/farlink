import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/session/session_network_panel.dart';
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

const _address = '2001:0db8:0000:0000:0000:ff00:0042:8329';

class _NetworkController extends FarlinkController {
  _NetworkController() : super(autoStartCore: false) {
    state = const FarlinkAppState(
      activeSessionId: 'peer',
      videoPullStats: (fps: 119, presentedFps: 117, skipped: 1, waitMs: 5.8, maxGapMs: 16.7),
      snapshot: CoreSnapshot(
        coreLoaded: true,
        local: LocalDeviceState(platform: 'macos'),
        sessions: [
          RemoteSessionState(
            remoteId: 'peer',
            displayName: 'Demo',
            status: 'connected',
            network: SessionNetworkStats(
              rttMs: 1,
              frameLatencyMs: 6.5,
              clientIp: _address,
              remoteIp: '192.0.2.12',
              receiveFps: 120,
              captureMethod: 'DXGI',
            ),
          ),
        ],
      ),
    );
  }
}

void main() {
  for (final size in [const Size(780, 560), const Size(120, 120)]) {
    testWidgets('Mac network diagnostics remain accessible at $size', (
      tester,
    ) async {
      var closed = false;
      var copied = false;
      final narrow = size.width < 200;
      await tester.pumpWidget(
        ProviderScope(
          overrides: [
            farlinkControllerProvider.overrideWith((_) => _NetworkController()),
          ],
          child: ShadApp(
            theme: buildFarlinkTheme(
              narrow ? Brightness.dark : Brightness.light,
            ),
            home: Align(
              child: SizedBox.fromSize(
                size: size,
                child: MediaQuery(
                  data: MediaQueryData(
                    size: size,
                    textScaler: TextScaler.linear(narrow ? 2 : 1),
                  ),
                  child: SessionNetworkPanel(
                    viewport: size,
                    anchor: const Rect.fromLTWH(701, 5, 58, 24),
                    visible: true,
                    onClose: () => closed = true,
                    onCopyAll: () => copied = true,
                  ),
                ),
              ),
            ),
          ),
        ),
      );
      await tester.pumpAndSettle();
      final card = tester.getRect(
        find.byKey(const ValueKey('session-network-popover-card')),
      );
      final viewport = tester.getRect(find.byType(SessionNetworkPanel));
      expect(viewport.contains(card.topLeft), isTrue);
      expect(viewport.contains(card.bottomRight), isTrue);
      expect(find.text('网络延时'), findsOneWidget);
      expect(find.text('119 fps'), findsOneWidget);
      expect(find.text('系统呈现'), findsOneWidget);
      expect(find.text('117 fps'), findsOneWidget);
      expect(find.text('平均等待取帧'), findsOneWidget);
      expect(find.text('16.7 ms'), findsOneWidget);
      expect(find.text('1 帧'), findsOneWidget);
      expect(find.text('DXGI'), findsOneWidget);
      final address = tester.widget<Text>(find.text(_address));
      expect(address.maxLines, isNull);
      expect(address.softWrap, isTrue);
      await tester.ensureVisible(find.text('复制全部信息'));
      await tester.pumpAndSettle();
      await tester.tap(find.text('复制全部信息'));
      await tester.pump();
      expect(copied, isTrue);
      await tester.sendKeyEvent(LogicalKeyboardKey.escape);
      await tester.pump();
      expect(closed, isTrue);
    }, variant: TargetPlatformVariant.only(TargetPlatform.macOS));
  }
}
