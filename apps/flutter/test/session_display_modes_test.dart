import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/core/session_displays.dart';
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
const _panel = {
  'display_id': 0, 'name': 'Panel', 'display_key': 'panel', 'mode_key': 'panel',
  'is_virtual': false, 'scale_percent': 100,
};
const _virtual = {
  'display_id': 7, 'name': 'Farlink Virtual Display', 'display_key': 'virtual',
  'mode_key': 'virtual', 'is_virtual': true, 'scale_percent': 150,
};
const _target = {
  'display_binding': 1, 'display_revision': 1, 'display_id': 0, 'display_key': 'panel',
};

class _Controller extends FarlinkController {
  _Controller() : super(autoStartCore: false) {
    show();
  }

  FarlinkAppState get current => state;

  void show({
    String? id = _peer,
    int binding = 1,
    int revision = 1,
    int received = 0,
    int? pendingDisplay,
    List<Map<String, Object>> sources = const [_panel, _virtual],
    bool canCreate = false,
    List<List<int>>? virtualModes,
    String? owned,
    bool virtualPending = false,
    String virtualError = '',
    Map<String, Object?>? followDisplay,
    bool displayModePending = false,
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
              platform: virtualModes == null ? 'unknown' : 'macos',
              status: status,
              displayCount: 2,
              displays: SessionDisplays.parse({
                'display_binding': binding, 'display_revision': revision,
                'display_sources': sources, 'received_display': received,
                'pending_display': pendingDisplay, 'can_create_virtual_display': canCreate,
                if (virtualModes != null) ...{
                  'platform': 'macos', 'virtual_display_limit': 4,
                  'virtual_display_modes': virtualModes,
                },
                'owned_virtual_key': owned, 'virtual_display_pending': virtualPending,
                'virtual_display_error': virtualError,
                'display_mode_pending': displayModePending,
                'follow_display': followDisplay,
              }),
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
  bool failedScale = false,
  int scale = 100,
  List<Object> scales = const [100, 200],
  bool? canFollow,
  bool following = false,
  Object? followLocalSize,
  String followError = '',
  bool? canRestore,
  bool followingHost = false,
  bool failedRestore = false,
}) => {
  'ok': true,
  'current': current,
  'modes': modes,
  'pending': pending,
  'failed': failed,
  'failed_scale': failedScale,
  'scale_percent': scale,
  'scales': scales,
  if (canFollow != null) 'can_follow': canFollow,
  if (canFollow != null) 'following': following,
  if (canFollow != null) 'follow_local_size': followLocalSize ??
      (following ? const [1280, 720] : null),
  if (canFollow != null) 'follow_error': followError,
  if (canRestore != null) 'can_restore': canRestore,
  if (canRestore != null) 'following_host': followingHost,
  'failed_restore': failedRestore,
};

class _DisplayTool {
  Map<String, dynamic>? reply = _snapshot();
  Map<String, dynamic>? requestReply = const {'ok': true};
  bool updateOnWrite = false;
  final calls = <(String, Map<String, dynamic>)>[];

  Map<String, dynamic>? call(String id, Map<String, dynamic> request) {
    calls.add((id, request));
    if (request['op'] == 'display_modes') {
      final data = reply;
      return data?['ok'] == true ? {...request, ...data!} : data;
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
  // Local display following reads the display's physical size, which is not
  // derived from the test view's physicalSize.
  tester.view.display.size = const Size(1200, 900);
  addTearDown(tester.view.display.reset);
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
        ),
      ),
    ),
  );
  await tester.pumpAndSettle();
  await tester.tap(find.text('Panel').first);
  await tester.pumpAndSettle();
  expect(tool.calls, isEmpty);
}

Future<void> _open(WidgetTester tester, {bool scale = false}) async {
  final ctx = tester.element(find.byType(ControlCenterMenu));
  final container = ProviderScope.containerOf(ctx, listen: false);
  final session = container.read(farlinkControllerProvider).activeSession!;
  showSessionToolsDialog(
    ctx,
    remoteId: session.remoteId,
    displayModes: true,
    displays: session.displays,
    scale: scale,
  );
  await tester.pumpAndSettle();
  expect(find.text(scale ? '主机显示缩放' : '显示分辨率'), findsWidgets);


}

Finder _mode(String label) => find.widgetWithText(ShadButton, label);

void main() {
  test('host virtual display limits and native pixels survive stream downscaling', () {
    SessionDisplays displays(String platform) => SessionDisplays.parse({
      'platform': platform,
      'display_binding': 1, 'display_revision': 1, 'received_display': 0,
      'display_sources': [
        {
          ..._panel,
          'current_mode': [1920, 1080],
          if (platform == 'macos') 'current_pixels': [3840, 2160],
        },
      ],
      'can_create_virtual_display': true, 'owned_virtual_key': 'virtual',
    });
    expect(displays('macos').canCreateMoreVirtual, isFalse);
    expect(displays('windows').canCreateMoreVirtual, isTrue);
    expect(displays('windows').active?.nativeSize, (width: 1920, height: 1080));
    expect(displays('macos').active?.nativeSize, (width: 3840, height: 2160));
  });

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
      {'op': 'display_modes', ..._target},
      {'op': 'set_display_mode', 'width': 3840, 'height': 2160, ..._target},
      {'op': 'display_modes', ..._target},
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

  for (final topologyChanged in [true, false]) {
    testWidgets(
      'stale display dialog refuses ${topologyChanged ? 'topology ABA' : 'same peer reconnect'}',
      (tester) async {
        final ctrl = _Controller();
        final tool = _DisplayTool();
        await _mount(tester, ctrl, tool);
        await _open(tester);

        // Coalesce the change before paint while the old button still exists.
        if (topologyChanged) {
          ctrl.show(revision: 2);
        } else {
          ctrl.show(id: null);
        }
        ctrl.show();
        await tester.tap(_mode('3840 × 2160'));
        await tester.pump();
        expect(find.text('会话或显示屏已变更，请重新打开显示设置'), findsOneWidget);
        final retiredCalls = tool.calls.length;
        await tester.pump(const Duration(milliseconds: 1400));
        expect(tool.calls, hasLength(retiredCalls));
        expect(tool.writes, isEmpty);
      },
    );
  }

  testWidgets('each display has independently acknowledged modes and density', (tester) async {
    final tool = _DisplayTool();
    await _mount(tester, _Controller(), tool);
    await _open(tester);
    await tester.tap(find.byType(ShadSelect<int>));
    await tester.pumpAndSettle();
    tool.reply = _snapshot(current: _unusual, scale: 150, scales: const [150, 200]);
    await tester.tap(find.text('显示屏 8（虚拟） · Farlink Virtual Display'));
    await tester.pumpAndSettle();
    expect(find.text('当前分辨率：1872 × 1248'), findsOneWidget);
    await tester.tap(_mode('3840 × 2160'));
    expect(tool.writes.single.$2, {
      ..._target, 'display_id': 7, 'display_key': 'virtual',
      'op': 'set_display_mode', 'width': 3840, 'height': 2160,
    });
    await tester.tap(find.text('关闭'));
    await tester.pumpAndSettle();

    tool.reply = _snapshot(scales: const []);
    await _open(tester, scale: true);
    expect(find.text('当前缩放：100%'), findsOneWidget);
    expect(find.text('该显示屏的缩放不可调整'), findsOneWidget);
    expect(_mode('200%'), findsNothing);
    tool.reply = _snapshot();
    await tester.pump(const Duration(milliseconds: 700));
    tool.updateOnWrite = true;
    await tester.tap(_mode('200%'));
    await tester.pump();
    expect(tool.writes.last.$2, {'op': 'set_display_scale', 'scale_percent': 200, ..._target});
    expect(find.text('当前缩放：100%'), findsOneWidget);
    tool.reply = _snapshot(failed: true, failedScale: true);
    await tester.pump(const Duration(milliseconds: 700));
    expect(find.text('被控端未能切换到请求的显示缩放'), findsOneWidget);
    tool.reply = _snapshot(scale: 200);
    await tester.pump(const Duration(milliseconds: 700));
    expect(find.text('当前缩放：200%'), findsOneWidget);
  });

  testWidgets('stale mode readback cannot authorize a write', (tester) async {
    final tool = _DisplayTool();
    await _mount(tester, _Controller(), tool);
    await _open(tester);
    tool.reply = {..._snapshot(), 'display_key': 'replacement'};
    await tester.tap(_mode('3840 × 2160'));
    await tester.pump();
    expect(tool.writes, isEmpty);
    expect(find.text('会话或显示屏已变更，请重新选择'), findsOneWidget);
  });

  testWidgets('Mac creation submenu sends an advertised mode for a second display', (tester) async {
    final ctrl = _Controller()..show(canCreate: true, owned: 'virtual', virtualModes: const [
      [1920, 1080, 60], [2560, 1440, 60], [3840, 2160, 120],
    ]);
    final tool = _DisplayTool();
    await _mount(tester, ctrl, tool);
    await tester.tap(find.text('新增虚拟屏幕（1/4）'));
    await tester.pumpAndSettle();
    expect(find.text('1920 × 1080 · 60 Hz'), findsOneWidget);
    expect(find.text('3840 × 2160 · 60 Hz'), findsNothing);
    expect(tool.writes, isEmpty);
    await tester.tap(find.text('3840 × 2160 · 120 Hz'));
    await tester.pumpAndSettle();
    expect(tool.writes.single.$2, {
      'op': 'create_virtual_display', 'display_binding': 1, 'mode': [3840, 2160, 120],
    });
    expect(find.text('移除会话虚拟屏幕'), findsOneWidget);
  });

  testWidgets('sparse virtual source and its lifecycle follow host readback', (tester) async {
    final ctrl = _Controller()..show(sources: const [_panel], canCreate: true);
    final tool = _DisplayTool();
    await _mount(tester, ctrl, tool);
    await tester.tap(find.text('创建虚拟屏幕'));
    expect(tool.writes.single.$2, {'op': 'create_virtual_display', 'display_binding': 1});
    expect(find.text('销毁会话虚拟屏幕'), findsNothing);
    ctrl.show(sources: const [_panel], canCreate: true, virtualPending: true);
    await tester.pumpAndSettle();
    expect(find.text('等待确认'), findsOneWidget);
    await tester.tap(find.text('创建虚拟屏幕'), warnIfMissed: false);
    expect(tool.writes, hasLength(1));

    ctrl.show(revision: 2, canCreate: true, owned: 'virtual');
    await tester.pumpAndSettle();
    expect(find.text('显示屏 2'), findsNothing);
    await tester.tap(find.text('Farlink Virtual Display（虚拟）'));
    expect(tool.writes.last.$2, {
      'op': 'select_display_source', 'display_binding': 1, 'display_revision': 2,
      'display_id': 7, 'display_key': 'virtual',
    });
    ctrl.show(revision: 2, canCreate: true, owned: 'virtual', pendingDisplay: 7);
    await tester.pumpAndSettle();
    expect(find.text('切换中'), findsOneWidget);
    ctrl.show(revision: 2, canCreate: true, owned: 'virtual', received: 7);
    await tester.pumpAndSettle();
    expect(find.text('Farlink Virtual Display（虚拟）'), findsWidgets);
    await tester.tap(find.text('移除会话虚拟屏幕'));
    expect(tool.writes.last.$2, {
      'op': 'release_virtual_display', 'display_binding': 1, 'display_key': 'virtual',
    });
    ctrl.show(revision: 2, canCreate: true, owned: 'virtual', received: 7, virtualError: 'virtual_unconfirmed');
    await tester.pumpAndSettle();
    expect(find.text('被控端未确认虚拟屏幕操作'), findsOneWidget);
    expect(find.text('移除会话虚拟屏幕'), findsOneWidget);
    ctrl.show(revision: 3, sources: const [_panel], canCreate: true);
    await tester.pumpAndSettle();
    expect(find.text('Farlink Virtual Display（虚拟）'), findsNothing);
    expect(find.text('创建虚拟屏幕'), findsOneWidget);
  });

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
      final manage = find.text('系统分辨率');
      await tester.ensureVisible(manage);
      await tester.tap(manage);
      await tester.pumpAndSettle();
      expect(find.text('3840 × 2160'), findsNothing);
      expect(tool.calls, isEmpty);
    }
  });

  testWidgets('follow local display and restore host display mode controls', (
    tester,
  ) async {
    final ctrl = _Controller();
    final tool = _DisplayTool()
      ..reply = _snapshot(canFollow: true, canRestore: true);
    await _mount(tester, ctrl, tool);
    await _open(tester);

    expect(_mode('跟随当前显示屏'), findsOneWidget);
    expect(_mode('跟随被控端'), findsOneWidget);

    await tester.tap(_mode('跟随当前显示屏'));
    await tester.pump();
    expect(tool.writes.last.$2, {
      'op': 'follow_display_mode',
      ..._target,
      'local_width': 1200,
      'local_height': 900,
    });

    tool.reply = _snapshot(
      canFollow: true,
      following: true,
      followLocalSize: const [1200, 900],
      canRestore: true,
    );
    await tester.pump(const Duration(milliseconds: 700));
    expect(find.text('跟随尺寸：1200 × 900'), findsOneWidget);

    await tester.tap(_mode('跟随当前显示屏'));
    await tester.pump();
    expect(tool.writes.last.$2, {'op': 'stop_display_follow', ..._target});

    tool.reply = _snapshot(canFollow: true, canRestore: true);
    await tester.pump(const Duration(milliseconds: 700));
    await tester.tap(_mode('跟随被控端'));
    await tester.pump();
    expect(tool.writes.last.$2, {'op': 'follow_host_mode', ..._target});

    tool.reply = _snapshot(
      canFollow: true,
      canRestore: true,
      followingHost: true,
    );
    await tester.pump(const Duration(milliseconds: 700));
    expect(tester.widget<ShadButton>(_mode('跟随被控端')).enabled, isFalse);
  });
}
