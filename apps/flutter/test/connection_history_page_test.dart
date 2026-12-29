import 'dart:async';

import 'package:farlink_app/core/android_host_events.dart';
import 'package:farlink_app/core/connection_history.dart';
import 'package:farlink_app/core/connection_history_store.dart';
import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart' show DeviceEntry;
import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/connection_history_page.dart';
import 'package:farlink_app/ui/split_home/device_sessions.dart'
    show SessionElapsed;
import 'package:farlink_app/ui/widgets/windows_fluent.dart';
import 'package:flutter/foundation.dart';
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import 'connection_history_test.dart' show state, inbound;

const _channel = MethodChannel('cn.farlink.app/connection-history');
const _now = 1796000000000;
const _first = ConnectionHistoryEntry(
  id: '123456789',
  name: 'Office PC',
  incoming: true,
  kind: 'watch',
  start: _now - 3612000,
  end: _now,
);
const _second = ConnectionHistoryEntry(
  id: '987654321',
  name: '书房电脑',
  incoming: false,
  kind: 'files',
  start: _now - 6000,
  end: _now - 5000,
);

class _Controller extends FarlinkController {
  _Controller() : super(autoStartCore: false, persistLocalUiPrefs: false);
  bool live = false;
  @override
  bool get hasLiveCore => live;
  void publish(FarlinkAppState next) => this.state = next;
}

void _screen(WidgetTester tester, TargetPlatform platform) {
  debugDefaultTargetPlatformOverride = platform;
  addTearDown(() => debugDefaultTargetPlatformOverride = null);
  tester.view.devicePixelRatio = 1;
  tester.view.physicalSize = switch (platform) {
    TargetPlatform.windows => const Size(920, 600),
    TargetPlatform.linux => const Size(780, 560),
    TargetPlatform.iOS => const Size(390, 844),
    _ => const Size(320, 640),
  };
  addTearDown(tester.view.reset);
}

Future<BuildContext> _root(
  WidgetTester tester,
  TargetPlatform platform,
  _Controller controller,
) async {
  _screen(tester, platform);
  final container = ProviderContainer(
    overrides: [farlinkControllerProvider.overrideWith((_) => controller)],
  );
  addTearDown(container.dispose);
  addTearDown(ConnectionHistory.dispose);
  await tester.pumpWidget(
    UncontrolledProviderScope(
      container: container,
      child: Consumer(
        builder: (context, ref, _) {
          ConnectionHistory.attach(ref, platform: platform);
          return ShadApp(
            theme: buildFarlinkTheme(Brightness.light),
            home: ValueListenableBuilder<int?>(
              valueListenable: ConnectionHistory.viewId,
              builder: (_, id, _) =>
                  id == null ? const Text('首页') : ConnectionHistory.window(id),
            ),
          );
        },
      ),
    ),
  );
  return tester.element(find.text('首页'));
}

void main() {
  for (final platform in [
    TargetPlatform.windows,
    TargetPlatform.linux,
    TargetPlatform.android,
    TargetPlatform.iOS,
  ]) {
    testWidgets(
      '$platform search, direction, delete, cancel, clear and online duration',
      (tester) async {
        _screen(tester, platform);
        final store = ConnectionHistoryStore(scope: 'preview', preview: true);
        final now = DateTime.now().millisecondsSinceEpoch;
        final live = ConnectionHistoryEntry(
          id: 'online',
          name: '在线的设备',
          incoming: true,
          kind: 'display',
          start: now - 30000,
        );
        await store.update(live: [live], finished: [_first, _second], now: now);
        await tester.pumpWidget(
          ShadApp(
            theme: buildFarlinkTheme(
              platform == TargetPlatform.iOS
                  ? Brightness.dark
                  : Brightness.light,
            ),
            home: ConnectionHistoryPage(store: store, onClose: () {}),
          ),
        );
        await tester.pumpAndSettle();
        expect(
          find.byType(WindowsFluent),
          platform == TargetPlatform.windows ? findsOneWidget : findsNothing,
        );
        expect(find.text('连接记录'), findsOneWidget);
        expect(find.text('仅观看'), findsOneWidget);
        expect(find.text('无线副屏'), findsOneWidget);
        expect(find.text('01:00:12'), findsOneWidget);
        expect(
          tester.widget<SessionElapsed>(find.byType(SessionElapsed)).seconds,
          greaterThanOrEqualTo(30),
        );
        await tester.enterText(find.byType(EditableText), '123');
        await tester.pumpAndSettle();
        expect(tester.testTextInput.isVisible, isTrue);
        tester.testTextInput.enterText('123 456');
        await tester.pumpAndSettle();
        expect(find.text('Office PC'), findsOneWidget);
        expect(find.text('书房电脑'), findsNothing);
        await tester.tap(find.text('主控').first);
        await tester.pumpAndSettle();
        expect(find.text('没有匹配的连接'), findsOneWidget);
        await tester.tap(find.text('重置筛选'));
        await tester.pumpAndSettle();
        expect(find.text('文件传输'), findsOneWidget);
        await tester.tap(find.bySemanticsLabel('删除记录').first);
        await tester.pumpAndSettle();
        await tester.tap(find.text('确认删除'));
        await tester.pumpAndSettle();
        expect(store.rows, [live, _second]);
        await tester.tap(find.text('清空记录'));
        await tester.pumpAndSettle();
        await tester.tap(find.text('取消'));
        await tester.pumpAndSettle();
        expect(store.rows, hasLength(2));
        await tester.tap(find.text('清空记录'));
        await tester.pumpAndSettle();
        await tester.tap(find.text('确认清空'));
        await tester.pumpAndSettle();
        expect(store.rows, [live]);
        await store.update(live: [], finished: [], now: now);
        await tester.pumpAndSettle();
        expect(find.text('暂无连接记录'), findsOneWidget);
        expect(tester.takeException(), isNull);
      },
    );
  }

  testWidgets(
    'mobile show is single-instance and account switch removes confirmation and data',
    (tester) async {
      final controller = _Controller();
      final context = await _root(tester, TargetPlatform.android, controller);
      expect(await ConnectionHistory.show(context), isFalse);
      controller.publish(state(incoming: [inbound()]));
      controller.publish(state());
      expect(await ConnectionHistory.show(context), isTrue);
      expect(await ConnectionHistory.show(context), isTrue);
      await tester.pumpAndSettle();
      expect(
        find.byType(ConnectionHistoryPage, skipOffstage: false),
        findsOneWidget,
      );
      expect(find.text('书房电脑'), findsOneWidget);
      await tester.tap(find.text('清空记录'));
      await tester.pumpAndSettle();
      expect(find.text('确认清空'), findsOneWidget);
      controller.publish(state(account: 'bob'));
      await tester.pumpAndSettle();
      expect(find.text('首页'), findsOneWidget);
      expect(
        find.byType(ConnectionHistoryPage, skipOffstage: false),
        findsNothing,
      );
      expect(await ConnectionHistory.show(context), isTrue);
      await tester.pumpAndSettle();
      expect(find.text('暂无连接记录'), findsOneWidget);
      controller.publish(state(locked: true));
      await tester.pumpAndSettle();
      expect(find.text('首页'), findsOneWidget);
      expect(await ConnectionHistory.show(context), isFalse);
    },
  );

  for (final platform in [TargetPlatform.windows, TargetPlatform.linux]) {
    testWidgets(
      '$platform renders an in-app history if the runner has no view API',
      (tester) async {
        final controller = _Controller();
        final messenger = tester.binding.defaultBinaryMessenger;
        messenger.setMockMethodCallHandler(_channel, (_) async {
          throw MissingPluginException();
        });
        addTearDown(() => messenger.setMockMethodCallHandler(_channel, null));
        final context = await _root(tester, platform, controller);
        controller.publish(state(incoming: [inbound()]));
        expect(await ConnectionHistory.show(context), isTrue);
        await tester.pumpAndSettle();
        expect(ConnectionHistory.viewId.value, isNull);
        expect(find.byType(ConnectionHistoryPage), findsOneWidget);
        expect(find.text('书房电脑'), findsOneWidget);
        expect(find.text('连接记录'), findsOneWidget);
        controller.publish(state(locked: true));
        await tester.pumpAndSettle();
        expect(find.byType(ConnectionHistoryPage), findsNothing);
      },
    );
  }

  testWidgets('desktop stale open closes only its view after a lock', (
    tester,
  ) async {
    final messenger =
        TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger;
    final opening = Completer<int>();
    final calls = <MethodCall>[];
    messenger.setMockMethodCallHandler(_channel, (call) async {
      calls.add(call);
      if (call.method == 'open') return opening.future;
      return null;
    });
    addTearDown(() => messenger.setMockMethodCallHandler(_channel, null));
    final controller = _Controller();
    final context = await _root(tester, TargetPlatform.windows, controller);
    controller.publish(state());
    final pending = ConnectionHistory.show(context);
    final duplicate = ConnectionHistory.show(context);
    await tester.pump();
    expect(calls.single.method, 'open');
    controller.publish(state(locked: true));
    opening.complete(37);
    await tester.pump();
    expect(await pending, isFalse);
    expect(await duplicate, isFalse);
    expect(calls.last.method, 'close');
    expect(calls.last.arguments, {'viewId': 37});
    expect(ConnectionHistory.viewId.value, isNull);
    controller.publish(state());
    expect(await ConnectionHistory.show(context), isTrue);
    expect(ConnectionHistory.viewId.value, 37);
    controller.publish(state(account: 'bob'));
    expect(ConnectionHistory.viewId.value, isNull);
    expect(calls.last.method, 'close');
  });

  testWidgets('Linux older runner falls back to an in-app route', (
    tester,
  ) async {
    final controller = _Controller();
    final messenger =
        TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger;
    messenger.setMockMethodCallHandler(
      _channel,
      (_) async => throw MissingPluginException(),
    );
    addTearDown(() => messenger.setMockMethodCallHandler(_channel, null));
    final context = await _root(tester, TargetPlatform.linux, controller);
    controller.publish(state());
    expect(await ConnectionHistory.show(context), isTrue);
    await tester.pumpAndSettle();
    expect(find.text('连接记录'), findsOneWidget);
    await tester.sendKeyEvent(LogicalKeyboardKey.escape);
    await tester.pumpAndSettle();
    expect(find.text('首页'), findsOneWidget);
  });

  testWidgets(
    'delayed core readiness chooses live storage only when the first loaded snapshot arrives',
    (tester) async {
      final messenger = tester.binding.defaultBinaryMessenger;
      final calls = <MethodCall>[];
      messenger.setMockMethodCallHandler(_channel, (call) async {
        calls.add(call);
        return true;
      });
      addTearDown(() => messenger.setMockMethodCallHandler(_channel, null));
      final controller = _Controller();
      await _root(tester, TargetPlatform.macOS, controller);
      expect(await ConnectionHistory.show(), isFalse);
      controller.live = true;
      controller.publish(state());
      expect(await ConnectionHistory.show(), isTrue);
      expect(calls.single.arguments['preview'], isFalse);
    },
  );

  testWidgets(
    'Android checks only public status and ignores an outstanding reply after locking',
    (tester) async {
      const host = MethodChannel('cn.farlink.app/host');
      final messenger = tester.binding.defaultBinaryMessenger;
      final calls = <MethodCall>[];
      final reply = Completer<Map<String, Object>>();
      messenger.setMockMethodCallHandler(host, (call) async {
        calls.add(call);
        return reply.future;
      });
      addTearDown(() => messenger.setMockMethodCallHandler(host, null));
      final controller = _Controller();
      final context = await _root(tester, TargetPlatform.android, controller);
      controller.live = true;
      controller.publish(state(platform: 'android'));
      await tester.pump();
      expect(calls.single.method, 'status');
      controller.publish(state(platform: 'android', locked: true));
      reply.complete({
        'enabled': true,
        'phase': 'viewing',
        'peer': 'C-123456789',
      });
      await tester.pump(const Duration(seconds: 10));
      expect(await ConnectionHistory.show(context), isFalse);
      expect(calls, hasLength(1));
    },
  );

  testWidgets('Android records short shares from the shared event channel', (
    tester,
  ) async {
    final messenger = tester.binding.defaultBinaryMessenger;
    const host = AndroidHostEvents.channel;
    final initial = Completer<Map<String, Object>>();
    final calls = <String>[];
    messenger.setMockMethodCallHandler(host, (call) async {
      calls.add(call.method);
      return initial.future;
    });
    addTearDown(() => messenger.setMockMethodCallHandler(host, null));
    // No real support directory or existing account should be accessible.
    const files = MethodChannel('plugins.flutter.io/path_provider');
    messenger.setMockMethodCallHandler(files, (_) async => null);
    addTearDown(() => messenger.setMockMethodCallHandler(files, null));
    final ctrl = _Controller()..live = true;
    final context = await _root(tester, TargetPlatform.android, ctrl);
    ctrl.publish(state(platform: 'android'));
    await tester.pump();
    final card = <String>[];
    final subscription = AndroidHostEvents.changes.listen(
      (value) => card.add(value['phase'] as String),
    );
    Future<void> emit(String phase) async {
      await messenger.handlePlatformMessage(
        host.name,
        host.codec.encodeMethodCall(
          MethodCall('changed', {
            'enabled': phase != 'off',
            'phase': phase,
            'peer': 'C-123456789',
            'deviceId': '999999999',
          }),
        ),
        null,
      );
      await tester.pump();
    }

    await emit('prompt');
    await emit('controlling');
    unawaited(subscription.cancel());
    await emit('off');
    initial.complete({
      'enabled': true,
      'phase': 'viewing',
      'peer': 'C-888888888',
    });
    expect(await ConnectionHistory.show(context), isTrue);
    await tester.pumpAndSettle();
    final page = tester.widget<ConnectionHistoryPage>(
      find.byType(ConnectionHistoryPage),
    );
    final row = page.store.rows.single;
    expect(row.id, '123456789');
    expect(row.kind, 'control');
    expect(row.incoming, isTrue);
    expect(row.end, isNotNull);
    expect(card, ['prompt', 'controlling']);
    await tester.pump(const Duration(seconds: 8));
    expect(calls, ['status']);
  });

  testWidgets(
    'Android preview file hook ends its own link once and never opens a second page',
    (tester) async {
      final controller = _Controller();
      final context = await _root(tester, TargetPlatform.android, controller);
      controller.publish(state(platform: 'android'));
      final close = ConnectionHistory.androidFilesOpened(
        const DeviceEntry(id: '123456789', displayName: '文件主机'),
      );
      expect(await ConnectionHistory.show(context), isTrue);
      await tester.pumpAndSettle();
      expect(find.text('在线'), findsOneWidget);
      close();
      close();
      await tester.pumpAndSettle();
      expect(find.text('文件主机'), findsOneWidget);
      expect(find.text('已结束'), findsOneWidget);
      expect(find.text('预览数据 · 不写入本机'), findsOneWidget);
    },
  );

  testWidgets(
    'desktop native close before open reply never revives a closed view',
    (tester) async {
      final messenger = tester.binding.defaultBinaryMessenger;
      final reply = Completer<int>();
      messenger.setMockMethodCallHandler(
        _channel,
        (call) async => reply.future,
      );
      addTearDown(() => messenger.setMockMethodCallHandler(_channel, null));
      final controller = _Controller();
      final context = await _root(tester, TargetPlatform.linux, controller);
      controller.publish(state());
      final pending = ConnectionHistory.show(context);
      await tester.pump();
      await messenger.handlePlatformMessage(
        _channel.name,
        _channel.codec.encodeMethodCall(const MethodCall('closed', 123)),
        null,
      );
      reply.complete(123);
      await tester.pump();
      expect(await pending, isFalse);
      expect(ConnectionHistory.viewId.value, isNull);
      expect(find.text('首页'), findsOneWidget);
    },
  );

  for (final platform in [TargetPlatform.windows, TargetPlatform.linux]) {
    testWidgets(
      '$platform independent history uses one system caption and targets closes by view ID',
      (tester) async {
        final messenger = tester.binding.defaultBinaryMessenger;
        var id = 51;
        final calls = <MethodCall>[];
        messenger.setMockMethodCallHandler(_channel, (call) async {
          calls.add(call);
          return call.method == 'open' ? id : null;
        });
        addTearDown(() => messenger.setMockMethodCallHandler(_channel, null));
        Future<void> nativeClosed(int closed) async {
          await messenger.handlePlatformMessage(
            _channel.name,
            _channel.codec.encodeMethodCall(MethodCall('closed', closed)),
            null,
          );
          await tester.pumpAndSettle();
        }

        final controller = _Controller();
        final context = await _root(tester, platform, controller);
        controller.publish(state(incoming: [inbound()]));
        controller.publish(state());
        expect(await ConnectionHistory.show(context), isTrue);
        await tester.pumpAndSettle();
        expect(calls.single.method, 'open');
        final args = calls.single.arguments as Map;
        expect(args['title'], '连接记录');
        expect(args['width'], 920.0);
        expect(args['height'], 600.0);
        expect(
          args.keys,
          everyElement(isIn(['width', 'height', 'title', 'engineId'])),
        );
        expect(find.text('连接记录'), findsNothing);
        expect(find.text('清空记录'), findsOneWidget);
        expect(find.text('书房电脑'), findsOneWidget);
        expect(find.text('开始时间'), findsOneWidget);
        expect(find.bySemanticsLabel('关闭'), findsNothing);
        await tester.enterText(find.byType(EditableText), '书房');
        await tester.pumpAndSettle();
        expect(await ConnectionHistory.show(), isTrue);
        await tester.pumpAndSettle();
        expect(ConnectionHistory.viewId.value, id);
        expect(find.byType(ConnectionHistoryPage), findsOneWidget);
        expect(
          tester
              .widget<EditableText>(find.byType(EditableText))
              .controller
              .text,
          '书房',
        );
        await nativeClosed(id);
        expect(ConnectionHistory.viewId.value, isNull);
        expect(calls.map((c) => c.method), ['open', 'open']);
        id++;
        expect(await ConnectionHistory.show(), isTrue);
        await tester.pumpAndSettle();
        await nativeClosed(id - 1);
        expect(ConnectionHistory.viewId.value, id);
        expect(
          tester
              .widget<EditableText>(find.byType(EditableText))
              .controller
              .text,
          isEmpty,
        );
        tester.view.physicalSize = const Size(480, 320);
        await tester.pumpAndSettle();
        expect(find.text('开始时间'), findsNothing);
        expect(find.text('清空记录'), findsOneWidget);
        await tester.sendKeyEvent(LogicalKeyboardKey.escape);
        await tester.pumpAndSettle();
        expect(ConnectionHistory.viewId.value, isNull);
        expect(calls.last.method, 'close');
        expect(calls.last.arguments, {'viewId': id});
        expect(tester.takeException(), isNull);
      },
    );
  }

  testWidgets(
    'account switch waits for a stale open to close before reusing the native slot',
    (tester) async {
      final messenger = tester.binding.defaultBinaryMessenger;
      final open = Completer<int>();
      final close = Completer<void>();
      final calls = <MethodCall>[];
      messenger.setMockMethodCallHandler(_channel, (call) async {
        calls.add(call);
        if (call.method == 'close') {
          await close.future;
          return null;
        }
        return calls.length == 1 ? await open.future : 71;
      });
      addTearDown(() => messenger.setMockMethodCallHandler(_channel, null));
      final controller = _Controller();
      final context = await _root(tester, TargetPlatform.windows, controller);
      controller.publish(state());
      final pending = ConnectionHistory.show(context);
      controller.publish(state(account: 'bob'));
      final replacement = ConnectionHistory.show(context);
      await tester.pump();
      expect(calls.single.method, 'open');
      open.complete(70);
      await tester.pump();
      expect(calls.map((c) => c.method), ['open', 'close']);
      expect(calls.last.arguments, {'viewId': 70});
      expect(ConnectionHistory.viewId.value, isNull);
      close.complete();
      await tester.pumpAndSettle();
      expect(await pending, isFalse);
      expect(await replacement, isTrue);
      expect(calls.map((c) => c.method), ['open', 'close', 'open']);
      expect(ConnectionHistory.viewId.value, 71);
      controller.publish(state(account: 'bob', locked: true));
      await tester.pumpAndSettle();
      expect(ConnectionHistory.viewId.value, isNull);
      expect(calls.last.arguments, {'viewId': 71});
      expect(find.byType(ConnectionHistoryPage), findsNothing);
    },
  );
}
