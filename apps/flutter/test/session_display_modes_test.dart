import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/dialogs/session_tools_dialog.dart';
import 'package:farlink_app/ui/session/control_center_menu.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

const _peer = 'display-peer';
const _large = [3840, 2160];
const _current = [2560, 1440];
const _unusual = [1872, 1248];

class _Controller extends FarlinkController {
  _Controller() : super(autoStartCore: false) {
    show();
  }

  FarlinkAppState get current => state;

  void show({
    String? id = _peer,
    int selectedDisplay = 0,
    bool watchOnly = false,
    bool locked = false,
    bool mobile = false,
    String status = 'connected',
  }) {
    state = FarlinkAppState(
      activeSessionId: id,
      activeTextureId: 12,
      snapshot: CoreSnapshot(
        coreLoaded: true,
        local: LocalDeviceState(platform: mobile ? 'android' : 'windows'),
        sessions: [
          if (id != null)
            RemoteSessionState(
              remoteId: id,
              displayName: 'Test host',
              status: status,
              selectedDisplay: selectedDisplay,
              displayCount: 2,
              watchOnly: watchOnly,
              viewOnlyLocked: locked,
            ),
        ],
      ),
    );
  }
}

Map<String, dynamic> _snapshot({
  Object? current = _current,
  Object? modes = const [_current, _large, _unusual, _large],
  bool pending = false,
  bool failed = false,
}) => {
  'ok': true,
  'current': current,
  'modes': modes,
  'pending': pending,
  'failed': failed,
};

class _DisplayTool {
  Map<String, dynamic>? reply = _snapshot();
  Map<String, dynamic>? requestReply = const {'ok': true};
  bool updateOnWrite = false;
  final calls = <(String, Map<String, dynamic>)>[];

  Map<String, dynamic>? call(String id, Map<String, dynamic> request) {
    calls.add((id, request));
    if (request['op'] == 'display_modes') {
      return reply;
    }
    if (updateOnWrite && requestReply?['ok'] == true) {
      reply = _snapshot(pending: true);
    }
    return requestReply;
  }

  List<(String, Map<String, dynamic>)> get writes =>
      calls.where((call) => call.$2['op'] != 'display_modes').toList();
}

Future<void> _mount(
  WidgetTester tester,
  _Controller ctrl,
  _DisplayTool tool,
) async {
  tester.view.physicalSize = const Size(1200, 900);
  tester.view.devicePixelRatio = 1;
  addTearDown(tester.view.reset);
  await tester.pumpWidget(
    ProviderScope(
      overrides: [
        farlinkControllerProvider.overrideWith((_) => ctrl),
        sessionDisplayToolProvider.overrideWithValue(tool.call),
      ],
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
  await tester.tap(find.text('显示屏 1').first);
  await tester.pumpAndSettle();
  expect(tool.calls, isEmpty);
}

Future<void> _open(WidgetTester tester) async {
  final manage = find.text('系统分辨率管理…');
  await tester.ensureVisible(manage);
  await tester.tap(manage);
  await tester.pumpAndSettle();
  expect(find.text('显示分辨率'), findsOneWidget);
}

Finder _mode(String label) => find.widgetWithText(ShadButton, label);

void main() {
  testWidgets('only host inventory and acknowledged current mode are shown', (
    tester,
  ) async {
    final ctrl = _Controller();
    final tool = _DisplayTool()..updateOnWrite = true;
    await _mount(tester, ctrl, tool);
    expect(find.text('其他分辨率'), findsNothing);
    expect(find.text('1920×1080'), findsNothing);
    expect(find.text('当前画面尺寸未知'), findsOneWidget);
    await _open(tester);

    expect(find.text('当前分辨率：2560 × 1440'), findsOneWidget);
    expect(_mode('1872 × 1248'), findsOneWidget);
    expect(_mode('3840 × 2160'), findsOneWidget);
    expect(_mode('1280 × 720'), findsNothing);
    expect(tool.writes, isEmpty);
    expect(tester.widget<ShadButton>(_mode('2560 × 1440')).enabled, isFalse);

    await tester.tap(_mode('3840 × 2160'));
    await tester.pump();
    final flow = tool.calls.sublist(tool.calls.length - 3);
    expect(flow.map((call) => call.$1), everyElement(_peer));
    expect(flow.map((call) => call.$2), [
      {'op': 'display_modes'},
      {'op': 'set_display_mode', 'width': 3840, 'height': 2160},
      {'op': 'display_modes'},
    ]);
    expect(tool.writes, hasLength(1));
    expect(find.text('等待被控端确认…'), findsOneWidget);
    expect(find.text('当前分辨率：2560 × 1440'), findsOneWidget);
    expect(tester.widget<ShadButton>(_mode('1872 × 1248')).enabled, isFalse);

    tool.reply = _snapshot(failed: true);
    await tester.pump(const Duration(milliseconds: 700));
    expect(find.text('被控端未能切换到请求的分辨率'), findsOneWidget);
    expect(find.text('当前分辨率：2560 × 1440'), findsOneWidget);

    await tester.tap(_mode('3840 × 2160'));
    await tester.pump();
    tool.reply = _snapshot(current: _large);
    await tester.pump(const Duration(milliseconds: 700));
    expect(tool.writes, hasLength(2));
    expect(find.text('当前分辨率：3840 × 2160'), findsOneWidget);
    expect(find.text('等待被控端确认…'), findsNothing);
    expect(tester.widget<ShadButton>(_mode('3840 × 2160')).enabled, isFalse);
    expect(ctrl.current.sessionOverrides, isEmpty);

    await tester.tap(find.text('关闭'));
    await tester.pumpAndSettle();
    final callCount = tool.calls.length;
    await tester.pump(const Duration(milliseconds: 1400));
    expect(tool.calls, hasLength(callCount));
  });

  testWidgets('legacy absent operation and empty or malformed inventories', (
    tester,
  ) async {
    final ctrl = _Controller();
    final tool = _DisplayTool()..reply = null;
    await _mount(tester, ctrl, tool);
    await _open(tester);
    expect(find.text('当前客户端不支持此功能'), findsOneWidget);
    await tester.pump(const Duration(milliseconds: 1400));
    expect(tool.calls, hasLength(1));
    expect(tool.writes, isEmpty);

    await tester.tap(find.text('关闭'));
    await tester.pumpAndSettle();
    tool.reply = const {'ok': false, 'error': 'display_unavailable'};
    await _open(tester);
    expect(find.text('被控端未提供此显示屏的分辨率列表'), findsOneWidget);
    expect(_mode('1920 × 1080'), findsNothing);

    tool.reply = _snapshot(modes: const []);
    await tester.pump(const Duration(milliseconds: 700));
    expect(find.text('被控端未提供可选分辨率'), findsOneWidget);
    expect(_mode('2560 × 1440'), findsNothing);

    tool.reply = _snapshot(
      modes: [
        [-1, 1080],
      ],
    );
    await tester.pump(const Duration(milliseconds: 700));
    expect(find.text('被控端分辨率列表不可用'), findsOneWidget);
    expect(tester.takeException(), isNull);
    expect(tool.writes, isEmpty);
  });

  testWidgets(
    'inventory is rechecked at click, including immediate rejection',
    (tester) async {
      final tool = _DisplayTool();
      await _mount(tester, _Controller(), tool);
      await _open(tester);
      tool.reply = _snapshot(modes: const [_current, _unusual]);
      await tester.tap(_mode('3840 × 2160'));
      await tester.pump();
      expect(tool.writes, isEmpty);
      expect(find.text('分辨率列表已更新，请重新选择'), findsOneWidget);
      expect(_mode('3840 × 2160'), findsNothing);

      tool.requestReply = const {'ok': false, 'error': 'send_failed'};
      await tester.tap(_mode('1872 × 1248'));
      await tester.pump();
      expect(tool.writes, hasLength(1));
      expect(find.text('无法将请求发送给被控端'), findsOneWidget);
      expect(find.text('当前分辨率：2560 × 1440'), findsOneWidget);
    },
  );

  for (final switchScreen in [true, false]) {
    testWidgets(
      'stale display menu refuses ${switchScreen ? 'selected screen ABA' : 'same peer reconnect'}',
      (tester) async {
        final ctrl = _Controller();
        final tool = _DisplayTool();
        await _mount(tester, ctrl, tool);
        await _open(tester);

        // Coalesce the change before paint while the old button still exists.
        ctrl.show(id: switchScreen ? _peer : null, selectedDisplay: 1);
        ctrl.show();
        await tester.tap(_mode('3840 × 2160'));
        await tester.pump();
        expect(find.text('会话或显示屏已变更，请重新打开分辨率管理'), findsOneWidget);
        final retiredCalls = tool.calls.length;
        await tester.pump(const Duration(milliseconds: 1400));
        expect(tool.calls, hasLength(retiredCalls));
        expect(tool.writes, isEmpty);
      },
    );
  }

  testWidgets('watch-only, locked and mobile sessions cannot open the picker', (
    tester,
  ) async {
    final ctrl = _Controller();
    final tool = _DisplayTool();
    await _mount(tester, ctrl, tool);
    for (final (watchOnly, locked, mobile) in [
      (true, false, false),
      (false, true, false),
      (false, false, true),
    ]) {
      ctrl.show(watchOnly: watchOnly, locked: locked, mobile: mobile);
      await tester.pumpAndSettle();
      final manage = find.text('系统分辨率管理…');
      await tester.ensureVisible(manage);
      await tester.tap(manage);
      await tester.pumpAndSettle();
      expect(find.text('显示分辨率'), findsNothing);
      expect(tool.calls, isEmpty);
    }
  });
}
