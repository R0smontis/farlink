import 'dart:async';
import 'dart:convert';

import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/core/incoming_session.dart';
import 'package:farlink_app/core/local_preferences.dart';
import 'package:farlink_app/main.dart';
import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/split_home/host_file_drop_prompt.dart';
import 'package:farlink_app/ui/split_home/remote_assist_page.dart';
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

class _PreferencesController extends FarlinkController {
  _PreferencesController() : super(autoStartCore: false);
  final saved = <String, Object?>{};
  List<Map<String, Object?>> hosted = [];
  bool acceptWrite = true;
  final windows = <(String, int)>[];
  final sends = <(String, int, int)>[];

  void publish() {
    final next = CoreSnapshot.fromJsonString(jsonEncode({
      'local': {'platform': 'macos', 'device_id': '111111111', 'preferences': saved},
      'incoming_sessions': hosted,
    }));
    state = state.withDesktopSnapshot(next, userNavigated: true);
  }

  @override
  int? sendLocalPreference(Map<String, Object?> patch) {
    if (!acceptWrite) return -1;
    for (final entry in patch.entries) {
      saved[entry.key == 'network_proxy' ? 'proxy' : entry.key] = entry.value;
    }
    publish();
    return 0;
  }

  @override
  Future<bool> hostDropWindow(String op, int token, {int? id}) async {
    windows.add((op, token));
    return true;
  }

  @override
  void confirmHostDrop(IncomingSession target, HostFileDropOffer offer) =>
      sends.add((target.remoteId, target.ticket, offer.id));
}

Map<String, Object?> _recipient(String id, int ticket, {bool canSend = true}) => {
  'remote_id': id, 'ticket': ticket, 'can_send_files': canSend,
  'started_at_ms': 100, 'elapsed_seconds': 0,
};

Future<void> _show(WidgetTester tester, _PreferencesController ctrl, Widget body) async {
  tester.view.physicalSize = const Size(1000, 800);
  tester.view.devicePixelRatio = 1;
  addTearDown(tester.view.reset);
  await tester.pumpWidget(ProviderScope(
    overrides: [farlinkControllerProvider.overrideWith((_) => ctrl)],
    child: ShadApp(theme: buildFarlinkTheme(Brightness.light), home: body),
  ));
  await tester.pumpAndSettle();
}

void main() {
  test('preferences reflect a confirmed native write and retain prior state on failure', () {
    final ctrl = _PreferencesController();
    addTearDown(ctrl.dispose);
    ctrl.saved.addAll({'theme_mode': 'dark', 'show_network_overlay': true,
      'proxy': const NetworkProxy(NetworkProxyMode.direct).toJson()});
    ctrl.publish();
    expect(ctrl.state.themeMode, FarlinkThemeMode.dark);
    expect(ctrl.state.showStatsOverlay, isTrue);
    ctrl.toggleStatsOverlay();
    ctrl.publish();
    expect(ctrl.state.showStatsOverlay, isFalse);
    const proxy = NetworkProxy(NetworkProxyMode.http, host: 'proxy.example', port: 8118);
    ctrl.acceptWrite = false;
    expect(ctrl.setNetworkProxy(proxy), isFalse);
    expect(ctrl.state.snapshot.local.preferences.proxy?.mode, NetworkProxyMode.direct);
    ctrl.acceptWrite = true;
    expect(ctrl.setNetworkProxy(proxy), isTrue);
    expect(ctrl.state.snapshot.local.preferences.proxy, proxy);
    expect(ctrl.setClipboardAssistDetect(true), isFalse);
    expect(ctrl.saved.containsKey('clipboard_assist_detect'), isFalse);
  });

  testWidgets('system appearance responds to OS brightness while the app is open', (tester) async {
    final ctrl = _PreferencesController();
    ctrl.saved['theme_mode'] = 'system';
    ctrl.publish();
    tester.platformDispatcher.platformBrightnessTestValue = Brightness.light;
    addTearDown(tester.platformDispatcher.clearPlatformBrightnessTestValue);
    tester.view.physicalSize = const Size(1000, 800);
    tester.view.devicePixelRatio = 1;
    addTearDown(tester.view.reset);
    await tester.pumpWidget(ProviderScope(overrides: [farlinkControllerProvider.overrideWith((_) => ctrl)],
        child: const FarlinkApp()));
    Brightness appearance() => ShadTheme.of(tester.element(find.byType(RemoteAssistPage))).brightness;
    expect(appearance(), Brightness.light);
    tester.platformDispatcher.platformBrightnessTestValue = Brightness.dark;
    await tester.pumpAndSettle();
    expect(appearance(), Brightness.dark);
  });

  testWidgets('edit tier names and caps independently of quality and retain invalid edits', (tester) async {
    final ctrl = _PreferencesController();
    ctrl.saved['bitrate_tiers'] = defaultBitrateTiers.map((e) => e.toJson()).toList();
    ctrl.publish();
    ctrl.state = ctrl.state.copyWith(activeSessionId: 'viewer', sessionOverrides: const {
      'viewer': RemoteSessionState(remoteId: 'viewer', displayName: 'Studio', status: 'connected'),
    });
    tester.view.physicalSize = const Size(1000, 800);
    tester.view.devicePixelRatio = 1;
    addTearDown(tester.view.reset);
    await tester.pumpWidget(ProviderScope(overrides: [farlinkControllerProvider.overrideWith((_) => ctrl)],
        child: const FarlinkApp()));
    await tester.tap(find.text('控制中心'));
    await tester.pumpAndSettle();
    await tester.tap(find.text('画质'));
    await tester.pumpAndSettle();
    await tester.tap(find.text('编辑档位码率'));
    await tester.pumpAndSettle();
    final inputs = find.byType(EditableText);
    await tester.enterText(inputs.at(0), 'Studio');
    await tester.enterText(inputs.at(1), '501');
    await tester.tap(find.text('保存'));
    await tester.pumpAndSettle();
    expect(find.textContaining('1–500 Mbps'), findsOneWidget);
    expect(ctrl.state.bitrateTiers[1], const BitrateTier('高', 30));
    await tester.enterText(inputs.at(1), '320');
    ctrl.acceptWrite = false;
    await tester.tap(find.text('保存'));
    await tester.pumpAndSettle();
    expect(find.text('码率档位未保存。'), findsOneWidget);
    ctrl.acceptWrite = true;
    await tester.tap(find.text('保存'));
    await tester.pumpAndSettle();
    expect(ctrl.state.bitrateTiers[1], const BitrateTier('Studio', 320));
    expect(find.text('编辑档位码率（Mbps）'), findsNothing);
  });

  testWidgets('assist clipboard is opt-in, foreground-only and never connects automatically', (tester) async {
    final ctrl = _PreferencesController();
    ctrl.saved['clipboard_assist_detect'] = false;
    ctrl.publish();
    int reads = 0, connections = 0;
    final clipboard = Completer<Map<String, String>>();
    final messenger = tester.binding.defaultBinaryMessenger;
    messenger.setMockMethodCallHandler(SystemChannels.platform, (call) async {
      if (call.method != 'Clipboard.getData') return null;
      ++reads;
      return clipboard.future;
    });
    addTearDown(() => messenger.setMockMethodCallHandler(SystemChannels.platform, null));
    tester.binding.handleAppLifecycleStateChanged(AppLifecycleState.resumed);
    await _show(tester, ctrl, RemoteAssistPage(onConnectPartner: (_) => ++connections,
        onOpenSecuritySettings: () {}, onOpenLanConnect: () {}));
    expect(reads, 0);
    tester.binding.handleAppLifecycleStateChanged(AppLifecycleState.inactive);
    ctrl.setClipboardAssistDetect(true);
    await tester.pump();
    expect(reads, 0);
    tester.binding.handleAppLifecycleStateChanged(AppLifecycleState.resumed);
    await tester.pump();
    expect(reads, 1);
    ctrl.setClipboardAssistDetect(false);
    await tester.pump();
    clipboard.complete({'text': '设备 ID: 123 456 789\n访问密码: fixture-only'});
    await tester.pumpAndSettle();
    expect(find.textContaining('使用剪贴板中的设备 ID'), findsNothing);
    ctrl.setClipboardAssistDetect(true);
    await tester.pumpAndSettle();
    await tester.tap(find.text('使用剪贴板中的设备 ID 123 456 789'));
    await tester.pumpAndSettle();
    expect(tester.widget<EditableText>(find.byType(EditableText)).controller.text, '123456789');
    expect(connections, 0);
    expect(find.text('fixture-only'), findsNothing);
  });

  testWidgets('host drop requires confirmation for the same authorized session incarnation', (tester) async {
    final ctrl = _PreferencesController();
    ctrl.saved['drag_drop_prompt'] = false;
    ctrl.hosted = [_recipient('A', 1), _recipient('B', 2, canSend: false)];
    ctrl.publish();
    await _show(tester, ctrl, const HostFileDropPrompt(child: SizedBox.expand()));
    expect(ctrl.windows, isEmpty);
    ctrl.setDragDropPrompt(true);
    await tester.pumpAndSettle();
    final token = ctrl.windows.single.$2;
    void offer(int id, int bound) {
      ctrl.saved['host_file_drop'] = {'id': id, 'token': bound, 'count': 1, 'names': ['sample.txt']};
      ctrl.publish();
    }
    offer(1, token);
    await tester.pumpAndSettle();
    expect(find.text('sample.txt'), findsOneWidget);
    expect(find.text('发送给 B'), findsNothing);
    expect(ctrl.sends, isEmpty);
    await tester.tap(find.text('取消'));
    await tester.pumpAndSettle();
    expect(ctrl.windows.last, ('dismiss_host_drop', token));
    expect(ctrl.sends, isEmpty);
    offer(2, token);
    ctrl.hosted = [_recipient('A', 3)];
    ctrl.publish();
    await tester.pumpAndSettle();
    expect(find.text('发送给 A'), findsNothing);
    final replacement = ctrl.windows.last.$2;
    expect(replacement, isNot(token));
    offer(3, replacement);
    await tester.pumpAndSettle();
    await tester.tap(find.text('发送给 A'));
    await tester.pumpAndSettle();
    expect(ctrl.sends, [('A', 3, 3)]);
    ctrl.setDragDropPrompt(false);
    await tester.pumpAndSettle();
    expect(ctrl.windows.last, ('clear', replacement));
  });
}
