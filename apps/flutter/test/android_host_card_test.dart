import 'dart:async';

import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/split_home/split_home_shell.dart';
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

const _channel = MethodChannel('cn.farlink.app/host');
const _id = '123456789';
const _endpoint = '[2001:db8:abcd:1234:5678:90ab:cdef:1234]:52888';

class _Controller extends FarlinkController {
  _Controller(String platform)
    : super(autoStartCore: false, persistLocalUiPrefs: false) {
    state = FarlinkAppState(
      snapshot: CoreSnapshot(
        coreLoaded: true,
        local: LocalDeviceState(platform: platform),
      ),
    );
  }
}

Map<String, dynamic> _state(String phase) => {
  'phase': phase,
  'enabled': phase != 'off',
  'inputAvailable': false,
  'deviceId': _id,
  'signalConnected': true,
  'lanEndpoint': _endpoint,
  'peer': 'Partner',
  'error': '',
};

Future<void> _open(
  WidgetTester tester, {
  String platform = 'android',
  Size size = const Size(800, 1200),
  Future<Object?> Function(MethodCall)? handler,
}) async {
  tester.view.devicePixelRatio = 1;
  tester.view.physicalSize = size;
  addTearDown(tester.view.reset);
  final messenger = tester.binding.defaultBinaryMessenger;
  messenger.setMockMethodCallHandler(_channel, handler);
  addTearDown(() => messenger.setMockMethodCallHandler(_channel, null));
  await tester.pumpWidget(
    ProviderScope(
      overrides: [
        farlinkControllerProvider.overrideWith((_) => _Controller(platform)),
      ],
      child: ShadApp(
        theme: buildFarlinkTheme(Brightness.light),
        home: const SplitHomeShell(),
      ),
    ),
  );
  await tester.pumpAndSettle();
  await tester.tap(find.text('远程协助').last);
  await tester.pumpAndSettle();
}

Future<void> _changed(WidgetTester tester, Map<String, dynamic> state) async {
  await tester.binding.defaultBinaryMessenger.handlePlatformMessage(
    _channel.name,
    _channel.codec.encodeMethodCall(MethodCall('changed', state)),
    null,
  );
  await tester.pumpAndSettle();
}

Future<void> _tap(WidgetTester tester, String text) async {
  final target = find.text(text).last;
  await tester.ensureVisible(target);
  await tester.pumpAndSettle();
  await tester.tap(target);
  await tester.pumpAndSettle();
}

void main() {
  testWidgets('resume needs an interrupted local grant and explicit approval', (
    tester,
  ) async {
    final calls = <String>[];
    final paused = {
      ..._state('viewing'),
      'canResume': true,
      'inputAvailable': true,
    };
    await _open(
      tester,
      handler: (call) async {
        calls.add(call.method);
        return paused;
      },
    );
    expect(find.text('重新允许控制'), findsOneWidget);
    expect(find.textContaining('重新连接并勾选'), findsNothing);
    await _tap(tester, '重新允许控制');
    expect(calls, ['status', 'resumeControl']);
    expect(find.text('对方正在观看'), findsOneWidget);
    for (final extra in [
      {'watchRequested': true},
      {'inputAvailable': false},
      {'canResume': false},
      {'phase': 'controlling'},
    ]) {
      await _changed(tester, {...paused, ...extra});
      expect(find.text('重新允许控制'), findsNothing);
    }
    expect(find.text('停止被控'), findsOneWidget);
  });

  testWidgets('an input permission change cannot upgrade an active viewer', (
    tester,
  ) async {
    const service = 'Farlink 测试版远程输入 / Preview input';
    final calls = <String>[];
    await _open(
      tester,
      size: const Size(360, 760),
      handler: (call) async {
        calls.add(call.method);
        return {..._state('off'), 'inputLabel': service};
      },
    );
    expect(find.textContaining(service), findsOneWidget);
    await _changed(tester, {..._state('viewing'), 'inputLabel': service});
    expect(find.textContaining(service), findsOneWidget);
    expect(find.textContaining('请停止被控'), findsOneWidget);
    await _changed(tester, {..._state('viewing'), 'inputAvailable': true});
    expect(find.text('对方正在观看'), findsOneWidget);
    expect(find.textContaining('重新连接并勾选'), findsOneWidget);
    expect(find.text('对方正在控制'), findsNothing);
    await _changed(tester, {..._state('viewing'), 'watchRequested': true});
    expect(find.textContaining('选择了观看模式'), findsOneWidget);
    expect(find.textContaining('请停止被控'), findsNothing);
    expect(calls, ['status']);
  });

  testWidgets(
    'AVC override is scoped to the next invitation and status shows negotiated codec',
    (tester) async {
      final calls = <MethodCall>[];
      await _open(
        tester,
        handler: (call) async {
          calls.add(call);
          return _state(call.method == 'enable' ? 'waiting' : 'off');
        },
      );
      final codec = find.byKey(const ValueKey('host-hevc'));
      expect(tester.widget<ShadSwitch>(codec).value, isTrue);
      await tester.ensureVisible(codec);
      await tester.pumpAndSettle();
      await tester.tap(codec);
      await tester.pumpAndSettle();
      await _tap(tester, '开启本次被控');
      expect(calls.last.arguments, {'hevc': false});
      expect(codec, findsNothing);
      await _changed(tester, {..._state('viewing'), 'hevc': false});
      expect(find.text('H.264'), findsOneWidget);
      await _changed(tester, {
        ..._state('controlling'),
        'hevc': true,
        'audio': true,
      });
      expect(find.text('H.265 硬编 · 正在共享设备声音'), findsOneWidget);
      await _changed(tester, {..._state('off'), 'hevcFailed': true});
      expect(tester.widget<ShadSwitch>(codec).value, isFalse);
    },
  );

  testWidgets('Shizuku is opt-in and locked for the current invitation', (
    tester,
  ) async {
    final calls = <String>[];
    await _open(
      tester,
      size: const Size(370, 780),
      handler: (call) async {
        calls.add(call.method);
        final enabled = call.method == 'enableEnhanced';
        return {
          ..._state(enabled ? 'waiting' : 'off'),
          'enhanced': enabled,
          'canEnhance': true,
          'shizukuReady': true,
        };
      },
    );
    final toggle = find.byKey(const ValueKey('host-enhancement'));
    expect(tester.widget<ShadSwitch>(toggle).value, isFalse);
    await tester.ensureVisible(toggle);
    await tester.pumpAndSettle();
    await tester.tap(toggle);
    await tester.pumpAndSettle();
    expect(find.textContaining('最高 120 帧'), findsOneWidget);
    await _tap(tester, '开启本次被控');
    expect(calls.last, 'enableEnhanced');
    expect(toggle, findsNothing);
    expect(find.text('已选择 Shizuku 增强模式'), findsOneWidget);
    await _tap(tester, '停止被控');
    expect(tester.widget<ShadSwitch>(toggle).value, isFalse);
  });

  testWidgets('unavailable Shizuku never silently starts a different mode', (
    tester,
  ) async {
    final calls = <String>[];
    await _open(
      tester,
      handler: (call) async {
        calls.add(call.method);
        return {..._state('off'), 'canEnhance': true, 'shizukuReady': false};
      },
    );
    final toggle = find.byKey(const ValueKey('host-enhancement'));
    await tester.ensureVisible(toggle);
    await tester.pumpAndSettle();
    await tester.tap(toggle);
    await tester.pumpAndSettle();
    expect(find.textContaining('无线调试'), findsOneWidget);
    final start = find.ancestor(
      of: find.text('开启本次被控'),
      matching: find.byType(ShadButton),
    );
    expect(tester.widget<ShadButton>(start).enabled, isFalse);
    expect(calls, ['status']);
  });

  testWidgets(
    'Android tablet enables once and reveals only the requested password',
    (tester) async {
      final calls = <MethodCall>[];
      final copied = <String>[];
      final messenger = tester.binding.defaultBinaryMessenger;
      messenger.setMockMethodCallHandler(SystemChannels.platform, (call) async {
        if (call.method == 'Clipboard.setData') {
          copied.add(call.arguments['text']);
        }
        return null;
      });
      addTearDown(
        () => messenger.setMockMethodCallHandler(SystemChannels.platform, null),
      );
      await _open(
        tester,
        handler: (call) async {
          calls.add(call);
          if (call.method == 'credential') {
            return call.arguments['lan'] ? 'lan-secret' : 'id-secret';
          }
          if (call.method == 'enable') {
            expect(call.arguments, {'hevc': true});
          } else {
            expect(call.arguments, isNull);
          }
          return _state(call.method == 'enable' ? 'waiting' : 'off');
        },
      );
      expect(calls.map((call) => call.method), ['status']);
      expect(
        tester.getTopLeft(find.text('本机被控')).dy,
        greaterThan(tester.getBottomLeft(find.text('开始远控')).dy),
      );
      expect(find.text('仅等待本次连接，需在此设备确认和授权屏幕共享，默认仅观看'), findsOneWidget);
      expect(find.text('查看 ID 密码'), findsNothing);
      await _tap(tester, '设置辅助功能（可选）');
      await _tap(tester, '开启本次被控');
      expect(find.text('等待连接'), findsOneWidget);
      expect(find.text('等待期间请保持 Farlink 在前台'), findsOneWidget);
      expect(find.text('••••••••'), findsNWidgets(2));
      await _tap(tester, _id);
      await _tap(tester, _endpoint);
      expect(copied, [_id, _endpoint]);
      expect(calls.map((call) => call.method), [
        'status',
        'inputSettings',
        'enable',
      ]);

      await _tap(tester, '查看 ID 密码');
      expect(calls.last.arguments, {'lan': false});
      expect(find.text('id-secret'), findsOneWidget);
      await _tap(tester, '查看直连密码');
      expect(calls.last.arguments, {'lan': true});
      expect(find.text('id-secret'), findsNothing);
      expect(find.text('lan-secret'), findsOneWidget);
      await tester.pump(const Duration(seconds: 15));
      expect(find.text('lan-secret'), findsNothing);
      await _tap(tester, '查看 ID 密码');
      await _tap(tester, '隐藏 ID 密码');
      expect(find.text('id-secret'), findsNothing);
      await _tap(tester, '停止被控');
      expect(calls.last.method, 'stop');
      expect(find.text('未开启'), findsOneWidget);
      expect(find.text(_endpoint), findsNothing);
      expect(copied, [_id, _endpoint]);
    },
  );

  testWidgets(
    'changed wins over stale replies and hides secrets throughout a session',
    (tester) async {
      final status = Completer<Object?>();
      final password = Completer<Object?>();
      var reads = 0;
      await _open(
        tester,
        handler: (call) async {
          if (call.method == 'status') return status.future;
          if (call.method == 'credential') {
            reads++;
            return password.future;
          }
          if (call.method == 'stop') return _state('off');
          fail('Unexpected method ${call.method}');
        },
      );
      await _changed(tester, _state('waiting'));
      status.complete(_state('off'));
      await tester.pumpAndSettle();
      await _tap(tester, '查看直连密码');
      expect(reads, 1);
      await _changed(tester, _state('prompt'));
      password.complete('late-secret');
      await tester.pumpAndSettle();
      expect(find.text('等待本机确认'), findsOneWidget);
      expect(find.textContaining('Partner'), findsOneWidget);
      for (final phase in {
        'authorizing': '等待屏幕共享授权',
        'viewing': '对方正在观看',
        'controlling': '对方正在控制',
      }.entries) {
        await _changed(tester, _state(phase.key));
        expect(find.text(phase.value), findsOneWidget);
        expect(
          find.textContaining('此页面不接受远程操作'),
          phase.key == 'controlling' ? findsOneWidget : findsNothing,
        );
        expect(
          find.textContaining('本次仅共享画面'),
          phase.key == 'viewing' ? findsOneWidget : findsNothing,
        );
        expect(find.text('停止被控'), findsOneWidget);
        expect(find.text('查看直连密码'), findsNothing);
      }
      await _changed(tester, _state('waiting'));
      expect(find.text('late-secret'), findsNothing);
      await _changed(tester, _state('viewing'));
      await _tap(tester, '停止被控');
      expect(find.text('未开启'), findsOneWidget);
    },
  );

  testWidgets(
    'background and tab exit forget credentials, resume refreshes status',
    (tester) async {
      var refreshes = 0;
      await _open(
        tester,
        handler: (call) async {
          if (call.method == 'credential') return 'temporary';
          expect(call.method, 'status');
          return _state('waiting')..['inputAvailable'] = ++refreshes > 1;
        },
      );
      await _tap(tester, '查看 ID 密码');
      expect(find.text('temporary'), findsOneWidget);
      tester.binding.handleAppLifecycleStateChanged(AppLifecycleState.inactive);
      await tester.pump();
      expect(find.text('temporary'), findsNothing);
      tester.binding.handleAppLifecycleStateChanged(AppLifecycleState.resumed);
      await tester.pumpAndSettle();
      expect(refreshes, 2);
      expect(find.textContaining('辅助功能已开启'), findsOneWidget);
      await _tap(tester, '查看直连密码');
      await _tap(tester, '我的');
      await _tap(tester, '远程协助');
      expect(find.text('temporary'), findsNothing);
      expect(find.text('查看直连密码'), findsOneWidget);
    },
  );

  testWidgets(
    'narrow phone can scroll past the keyboard and stop after a null password',
    (tester) async {
      await _open(
        tester,
        size: const Size(320, 640),
        handler: (call) async {
          if (call.method == 'credential') return null;
          if (call.method == 'stop') return _state('off')..['error'] = '连接已结束';
          return _state('waiting')..['signalConnected'] = false;
        },
      );
      await tester.enterText(find.byType(EditableText), '123');
      tester.view.viewInsets = const FakeViewPadding(bottom: 270);
      await tester.pumpAndSettle();
      await tester.drag(find.text('开始远控'), const Offset(0, -340));
      await tester.pumpAndSettle();
      expect(tester.testTextInput.isVisible, isFalse);
      expect(find.textContaining('信令未连接'), findsOneWidget);
      await _tap(tester, '查看直连密码');
      expect(find.text('••••••••'), findsNWidgets(2));
      await _tap(tester, '停止被控');
      expect(find.text('连接已结束'), findsOneWidget);
      expect(tester.takeException(), isNull);
    },
  );

  testWidgets(
    'failed stop hides the password and leaves stop available for retry',
    (tester) async {
      var stops = 0;
      await _open(
        tester,
        handler: (call) async {
          if (call.method == 'credential') return 'temporary';
          if (call.method == 'stop') {
            if (++stops == 1) throw PlatformException(code: 'failed');
            return _state('off');
          }
          return _state('waiting');
        },
      );
      await _tap(tester, '查看 ID 密码');
      expect(find.text('temporary'), findsOneWidget);
      await _tap(tester, '停止被控');
      expect(find.text('temporary'), findsNothing);
      expect(find.text('本机被控操作失败，请重试'), findsOneWidget);
      await _tap(tester, '停止被控');
      expect(stops, 2);
      expect(find.text('未开启'), findsOneWidget);
    },
  );

  testWidgets('missing Android bridge leaves the partner form usable', (
    tester,
  ) async {
    await _open(tester);
    expect(find.text('本机被控'), findsNothing);
    await tester.enterText(find.byType(EditableText), _id);
    await tester.pumpAndSettle();
    expect(find.text(_id), findsOneWidget);
    expect(tester.takeException(), isNull);
  });

  testWidgets('iOS never calls the Android host channel', (tester) async {
    final calls = <MethodCall>[];
    await _open(
      tester,
      platform: 'ios',
      handler: (call) async {
        calls.add(call);
        return _state('waiting');
      },
    );
    expect(find.text('远控伙伴设备'), findsOneWidget);
    expect(find.text('本机被控'), findsNothing);
    expect(calls, isEmpty);
  });
}
