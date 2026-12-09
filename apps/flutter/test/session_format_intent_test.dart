import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/session/control_center_menu.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

const _id = 'format-test-peer';

class _FormatController extends FarlinkController {
  _FormatController({bool trueColor = false, bool previewWasEnabled = false})
    : super(autoStartCore: false) {
    state = FarlinkAppState(
      activeSessionId: _id,
      snapshot: CoreSnapshot(
        coreLoaded: true,
        local: const LocalDeviceState(platform: 'macos'),
        sessions: [
          RemoteSessionState(
            remoteId: _id,
            displayName: 'Test host',
            status: 'connected',
            trueColor: trueColor,
            hdrEnabled: previewWasEnabled,
          ),
        ],
      ),
    );
  }

  int reply = -2;
  final requests = <(String, int, int, int, int)>[];
  FarlinkAppState get current => state;

  @override
  int? sendSessionQualityRequest({
    required String remoteId,
    required int qualityPreset,
    required int targetFps,
    required int bitrateCapBps,
    required int trueColor,
  }) {
    requests.add((
      remoteId,
      qualityPreset,
      targetFps,
      bitrateCapBps,
      trueColor,
    ));
    return reply;
  }
}

void main() {
  test('true-color-only -2 explains that a live change was not saved', () {
    final ctrl = _FormatController(previewWasEnabled: true);
    addTearDown(ctrl.dispose);

    ctrl.setSessionQuality(trueColor: true);

    expect(ctrl.requests, [(_id, -1, -1, -1, 1)]);
    expect(ctrl.current.latestToast?.title, '当前连接不能切换真彩，此次未保存');
    expect(ctrl.current.latestToast?.isError, isTrue);
    expect(ctrl.current.activeSession?.trueColor, isFalse);
    expect(ctrl.current.activeSession?.hdrEnabled, isTrue);
    expect(ctrl.current.sessionOverrides, isEmpty);
  });

  test('mixed and unrelated native failures retain the general error', () {
    final ctrl = _FormatController(trueColor: true);
    addTearDown(ctrl.dispose);

    ctrl.setSessionQuality(trueColor: false, qualityPreset: 3);
    expect(ctrl.requests.single, (_id, 3, -1, -1, 0));
    expect(ctrl.current.latestToast?.title, '无法应用画质设置');

    ctrl.setSessionQuality(targetFps: 60);
    expect(ctrl.current.latestToast?.title, '无法应用画质设置');

    ctrl.reply = -1;
    ctrl.setSessionQuality(trueColor: false);
    expect(ctrl.current.latestToast?.title, '无法应用画质设置');
    expect(ctrl.current.activeSession?.trueColor, isTrue);
    expect(ctrl.current.sessionOverrides, isEmpty);
  });

  test(
    'a successful mixed request preserves quality, FPS and color intent',
    () {
      final ctrl = _FormatController(trueColor: true)..reply = 0;
      addTearDown(ctrl.dispose);

      ctrl.setSessionQuality(
        qualityPreset: 2,
        targetFps: 120,
        bitrateCapBps: 14 * 1000000,
        trueColor: true,
      );

      expect(ctrl.requests.single, (_id, 2, 120, 14000000, 1));
      expect(ctrl.current.latestToast, isNull);
      expect(ctrl.current.sessionOverrides[_id]?.qualityPreset, 2);
      expect(ctrl.current.sessionOverrides[_id]?.targetFps, 120);
      expect(ctrl.current.sessionOverrides[_id]?.bitrateCapBps, 14000000);
      expect(ctrl.current.sessionOverrides[_id]?.trueColor, isTrue);
    },
  );

  testWidgets('desktop format controls do not operate the HDR preview', (
    tester,
  ) async {
    tester.view.physicalSize = const Size(1200, 900);
    tester.view.devicePixelRatio = 1;
    addTearDown(tester.view.reset);
    final ctrl = _FormatController(previewWasEnabled: true);
    await tester.pumpWidget(
      ProviderScope(
        overrides: [farlinkControllerProvider.overrideWith((_) => ctrl)],
        child: ShadApp(
          theme: buildFarlinkTheme(Brightness.light),
          home: ControlCenterMenu(
            anchor: const Rect.fromLTWH(45, 20, 70, 32),
            onClose: () {},
            onZoom: (_) {},
            actualSize: false,
            onActualSize: (_) {},
            pinnedToolbar: false,
            onTogglePinnedToolbar: () {},
            fullscreenBallHidden: false,
            onToggleFullscreenBall: () {},
            swapCtrlCommand: false,
            onToggleCtrlCommand: () {},
          ),
        ),
      ),
    );
    await tester.pumpAndSettle();
    await tester.tap(find.text('画质'));
    await tester.pumpAndSettle();
    expect(find.text('4:4:4'), findsOneWidget);
    expect(find.text('勾选状态仅表示连接配置，未验证实际输出。'), findsOneWidget);
    expect(find.text('未接入'), findsOneWidget);

    await tester.ensureVisible(find.text('HDR'));
    await tester.tap(find.text('HDR'));
    await tester.pumpAndSettle();
    expect(ctrl.requests, isEmpty);
    expect(ctrl.current.latestToast, isNull);
    expect(ctrl.current.activeSession?.trueColor, isFalse);

    await tester.ensureVisible(find.text('真彩'));
    await tester.tap(find.text('真彩'));
    await tester.pumpAndSettle();
    expect(ctrl.requests.single, (_id, -1, -1, -1, 1));
    expect(ctrl.current.latestToast?.title, '当前连接不能切换真彩，此次未保存');
    expect(ctrl.current.activeSession?.trueColor, isFalse);
    expect(ctrl.current.activeSession?.hdrEnabled, isTrue);
    expect(ctrl.current.sessionOverrides, isEmpty);

    // Nearby quality and session controls retain their original behavior.
    expect(find.text('使用安全中转连接'), findsOneWidget);
    ctrl.reply = 0;
    await tester.ensureVisible(find.text('自动（高清）'));
    await tester.tap(find.text('自动（高清）'));
    await tester.pumpAndSettle();
    expect(ctrl.requests.last, (_id, 2, -1, 0, -1));
    expect(ctrl.current.sessionOverrides[_id]?.qualityPreset, 2);
    expect(ctrl.current.activeSession?.hdrEnabled, isTrue);
  });
}
