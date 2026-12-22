import 'package:farlink_app/core/app_access_lock.dart';
import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/main.dart';
import 'package:farlink_app/ui/split_home/settings_page.dart';
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

class _LockController extends FarlinkController {
  _LockController({bool available = true}) : super(autoStartCore: false) {
    state = FarlinkAppState(
      snapshot: CoreSnapshot(coreLoaded: true, appLock: available ? _disabled : null),
      section: HomeSection.settings,
      settingsTab: 1,
    );
  }

  static const _disabled = AppLockState(
    enabled: false,
    locked: false,
    idleMinutes: 15,
    lockOnStart: true,
    storageError: false,
  );
  String? password;
  int activityCount = 0;
  (String, int)? disconnected;

  @override
  bool get supportsAppLock => state.appLock != null;

  void showLock({bool incoming = false}) => _publish(
    enabled: true,
    locked: true,
    incoming: incoming,
  );

  void _publish({
    required bool enabled,
    bool locked = false,
    bool incoming = false,
    int? idleMinutes,
    bool? lockOnStart,
  }) {
    final snapshot = CoreSnapshot.fromJsonString('''{
      "app_lock":{"enabled":$enabled,"locked":$locked,
                  "idle_minutes":${idleMinutes ?? state.appLock!.idleMinutes},
                  "lock_on_start":${lockOnStart ?? state.appLock!.lockOnStart},
                  "storage_error":false},
      "incoming_sessions":${incoming ? '[{"remote_id":"lan/test","ticket":9,"display_name":"已准入设备","started_at_ms":1,"elapsed_seconds":3,"can_disconnect":true}]' : '[]'}
    }''');
    state = state.withDesktopSnapshot(snapshot, userNavigated: true);
  }

  @override
  void recordAppActivity() {
    if (state.appLock?.enabled == true && !state.appLocked) ++activityCount;
  }

  @override
  AppLockResult changeAppLock(
    AppLockAction action, {
    String? currentPassword,
    String? newPassword,
    int idleMinutes = 0,
    bool lockOnStart = false,
  }) {
    switch (action) {
      case AppLockAction.configure:
        if (password != null && currentPassword != password) {
          return AppLockResult.wrongPassword;
        }
        if (newPassword?.isNotEmpty == true) password = newPassword;
        _publish(enabled: true, idleMinutes: idleMinutes, lockOnStart: lockOnStart);
      case AppLockAction.lock:
        showLock();
      case AppLockAction.unlock:
        if (currentPassword != password) return AppLockResult.wrongPassword;
        _publish(enabled: true);
      case AppLockAction.disable:
        if (currentPassword != password) return AppLockResult.wrongPassword;
        _publish(enabled: false);
      case AppLockAction.activity:
        recordAppActivity();
    }
    return AppLockResult.ok;
  }

  @override
  bool disconnectIncoming(String id, int ticket) {
    disconnected = (id, ticket);
    _publish(enabled: true, locked: true);
    return true;
  }
}

Future<void> _pumpApp(WidgetTester tester, _LockController controller) async {
  tester.view.physicalSize = const Size(1000, 860);
  tester.view.devicePixelRatio = 1;
  addTearDown(tester.view.reset);
  await tester.pumpWidget(
    ProviderScope(
      overrides: [farlinkControllerProvider.overrideWith((_) => controller)],
      child: const FarlinkApp(),
    ),
  );
  await tester.pumpAndSettle();
  await tester.tap(find.text('安全'));
  await tester.pumpAndSettle();
  await tester.ensureVisible(find.text('客户端锁定'));
  await tester.pumpAndSettle();
}

void main() {
  testWidgets('normal settings enable lock and require the local password', (tester) async {
    final controller = _LockController();
    await _pumpApp(tester, controller);
    final lockSwitch = find.widgetWithText(Row, '客户端锁定').first;
    await tester.tap(find.descendant(of: lockSwitch, matching: find.byType(ShadSwitch)));
    await tester.pumpAndSettle();
    final inputs = find.byType(EditableText);
    await tester.enterText(inputs.at(0), '123456');
    await tester.enterText(inputs.at(1), 'different');
    await tester.pump();
    expect(tester.widget<ShadButton>(find.widgetWithText(ShadButton, '保存')).enabled, isFalse);
    await tester.pumpAndSettle();
    expect(find.text('两次输入的新口令不一致。'), findsOneWidget);
    await tester.enterText(inputs.at(1), '123456');
    await tester.pump();
    await tester.tap(find.text('保存'));
    await tester.pumpAndSettle();
    expect(find.text('空闲 15 分钟后锁定 · 启动时锁定'), findsOneWidget);
    final before = controller.activityCount;
    await tester.sendKeyEvent(LogicalKeyboardKey.tab);
    expect(controller.activityCount, greaterThan(before));
    final afterKey = controller.activityCount;
    await tester.tap(find.text('客户端锁定'));
    expect(controller.activityCount, greaterThan(afterKey));

    await tester.tap(find.text('修改锁定设置'));
    await tester.pumpAndSettle();
    expect(find.text('当前本机应用口令'), findsOneWidget);
    // Auto-lock while a sensitive dialog is open removes the entire route.
    controller.showLock(incoming: true);
    await tester.pumpAndSettle();
    expect(find.byType(SettingsPage), findsNothing);
    expect(find.text('当前本机应用口令'), findsNothing);
    expect(find.text('Farlink 已锁定'), findsOneWidget);
    final whileLocked = controller.activityCount;
    await tester.sendKeyEvent(LogicalKeyboardKey.tab);
    expect(controller.activityCount, whileLocked);
    await tester.tap(find.text('断开'));
    await tester.pumpAndSettle();
    expect(controller.disconnected, ('lan/test', 9));
    expect(find.text('已准入设备'), findsNothing);

    await tester.enterText(inputs, 'wrong');
    await tester.tap(find.text('解锁'));
    await tester.pumpAndSettle();
    expect(find.text('口令不正确，请重试。'), findsOneWidget);
    expect(find.byType(SettingsPage), findsNothing);
    await tester.enterText(inputs, '123456');
    await tester.tap(find.text('解锁'));
    await tester.pumpAndSettle();
    expect(find.text('Farlink 已锁定'), findsNothing);
    expect(find.byType(SettingsPage), findsOneWidget);
    expect(find.text('当前本机应用口令'), findsNothing);
    await tester.ensureVisible(find.text('修改锁定设置'));
    await tester.tap(find.text('修改锁定设置'));
    await tester.pumpAndSettle();
    await tester.enterText(inputs.at(0), 'wrong');
    await tester.enterText(inputs.at(1), 'new-password');
    await tester.enterText(inputs.at(2), 'new-password');
    await tester.pump();
    await tester.tap(find.text('保存'));
    await tester.pumpAndSettle();
    expect(find.text('口令不正确，请重试。'), findsOneWidget);
    await tester.enterText(inputs.at(0), '123456');
    await tester.tap(find.text('15 分钟'));
    await tester.pumpAndSettle();
    await tester.tap(find.text('5 分钟'));
    await tester.pumpAndSettle();
    await tester.tap(find.descendant(
      of: find.widgetWithText(Row, '启动时锁定').first,
      matching: find.byType(ShadSwitch),
    ));
    await tester.pump();
    await tester.tap(find.text('保存'));
    await tester.pumpAndSettle();
    expect(find.text('空闲 5 分钟后锁定 · 启动时保持解锁'), findsOneWidget);
    await tester.ensureVisible(find.text('立即锁定'));
    await tester.tap(find.text('立即锁定'));
    await tester.pumpAndSettle();
    expect(find.text('Farlink 已锁定'), findsOneWidget);
    await tester.enterText(inputs, 'new-password');
    await tester.tap(find.text('解锁'));
    await tester.pumpAndSettle();
    await tester.ensureVisible(find.text('客户端锁定'));
    await tester.tap(find.descendant(of: lockSwitch, matching: find.byType(ShadSwitch)));
    await tester.pumpAndSettle();
    await tester.enterText(inputs, 'new-password');
    await tester.pump();
    await tester.tap(find.text('确认关闭'));
    await tester.pumpAndSettle();
    expect(find.text('立即锁定'), findsNothing);
    expect(find.text('使用本机应用口令保护客户端。'), findsOneWidget);
  });

  testWidgets('old core exposes an unavailable lock setting', (tester) async {
    await _pumpApp(tester, _LockController(available: false));
    expect(find.text('当前桌面核心不支持客户端锁定。'), findsOneWidget);
    expect(find.text('立即锁定'), findsNothing);
    expect(find.text('Farlink 已锁定'), findsNothing);
  });
}
