import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/ui/widgets/settings_dropdown.dart';
import 'package:farlink_app/ui/session/remote_key_code.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/core/foreground_shortcuts.dart';
import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/split_home/settings_page.dart';
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

class _SettingsFixture extends FarlinkController {
  _SettingsFixture(this.reportedLocal, {ForegroundShortcuts? shortcuts})
    : super(autoStartCore: false) {
    _report(shortcuts);
  }

  final String reportedLocal;
  bool refuse = false;

  void _report(ForegroundShortcuts? shortcuts) {
    state = state.copyWith(
      snapshot: CoreSnapshot(local: LocalDeviceState(
        platform: reportedLocal,
        foregroundShortcuts: shortcuts,
      )),
    );
  }

  @override
  bool setForegroundShortcuts(ForegroundShortcuts shortcuts, {required ForegroundShortcuts expected}) {
    if (refuse || state.snapshot.local.foregroundShortcuts != expected) return false;
    _report(ForegroundShortcuts.fromCore(shortcuts.toJson()));
    return true;
  }
}

Future<void> _mount(
  WidgetTester tester, {
  String reportedLocal = 'windows',
  _SettingsFixture? fixture,
}) async {
  tester.view.physicalSize = const Size(760, 700);
  tester.view.devicePixelRatio = 1;
  addTearDown(tester.view.reset);
  await tester.pumpWidget(
    ProviderScope(
      overrides: [
        farlinkControllerProvider.overrideWith(
          (_) => fixture ?? _SettingsFixture(reportedLocal),
        ),
      ],
      child: ShadApp(
        theme: buildFarlinkTheme(Brightness.light),
        home: const SettingsPage(initialTab: 2),
      ),
    ),
  );
  await tester.pumpAndSettle();
}

Finder _shortcut(String action, String hint) => find.descendant(
  of: find.ancestor(of: find.text(action), matching: find.byType(Row)).first,
  matching: find.bySemanticsLabel(hint),
);

void _noFakes({bool desktop = true}) {
  for (final label in [
    '使用被控端鼠标 / 解锁鼠标',
    '切换上一个屏幕',
    '被控时解除防窥模式',
    '显示 / 隐藏悬浮球',
    '静音 / 取消静音',
    '老板键（隐藏 / 显示所有客户端窗口）',
    '发送 Ctrl+Alt+Delete 组合键',
    '添加控制端快捷键',
    '编辑',
  ]) {
    expect(find.text(label), findsNothing);
  }
  expect(find.text('当前桌面核心不支持保存快捷键设置。'), desktop ? findsOneWidget : findsNothing);
}

void main() {
  test('Mac modifier order retains handedness and the per-device swap', () {
    const layout = [1, 2, 0];
    expect(remoteKeyCode(PhysicalKeyboardKey.metaLeft, macModifierOrder: layout), 0xa4);
    expect(remoteKeyCode(PhysicalKeyboardKey.altRight, macModifierOrder: layout), 0xa3);
    expect(remoteKeyCode(PhysicalKeyboardKey.controlRight, macModifierOrder: layout), 0x5c);
    expect(remoteKeyCode(PhysicalKeyboardKey.controlRight, macModifierOrder: layout, swapCtrlCommand: true), 0xa3);
    expect(remoteKeyCode(PhysicalKeyboardKey.shiftLeft, macModifierOrder: layout), 0xa0);
  });

  testWidgets('Dropdown keyboard navigation, escape and outside dismissal', (tester) async {
    int? selected;
    await tester.pumpWidget(ShadApp(
      theme: buildFarlinkTheme(Brightness.light),
      home: Center(child: SettingsDropdown(items: const ['first', 'second', 'third'],
          selectedIndex: 0, onSelected: (index) => selected = index)),
    ));
    await tester.tap(find.text('first'));
    await tester.pumpAndSettle();
    expect(find.text('third'), findsOneWidget);
    await tester.sendKeyEvent(LogicalKeyboardKey.arrowDown);
    await tester.sendKeyEvent(LogicalKeyboardKey.enter);
    await tester.pumpAndSettle();
    expect(selected, 1);
    expect(find.text('third'), findsNothing);
    for (final outside in [false, true]) {
      await tester.tap(find.text('first'));
      await tester.pumpAndSettle();
      expect(find.text('third'), findsOneWidget);
      if (outside) {
        await tester.tapAt(const Offset(10, 10));
      } else {
        await tester.sendKeyEvent(LogicalKeyboardKey.escape);
      }
      await tester.pumpAndSettle();
      expect(find.text('third'), findsNothing);
      expect(selected, 1);
    }
  });

  testWidgets('Windows lists implemented shortcuts with their conditions', (
    tester,
  ) async {
    await _mount(tester, reportedLocal: 'macos');
    expect(_shortcut('切换全屏显示', 'Ctrl+Alt+Enter'), findsOneWidget);
    expect(_shortcut('切换下一个屏幕', 'Ctrl+Alt+N'), findsOneWidget);
    expect(_shortcut('切换观看 / 操作模式', 'Ctrl+Alt+V'), findsOneWidget);
    expect(_shortcut('进入或退出小窗模式', 'Ctrl+Alt+U'), findsOneWidget);
    expect(_shortcut('固定或取消固定全屏工具栏', r'Ctrl+\'), findsOneWidget);
    _noFakes();
  }, variant: const TargetPlatformVariant({TargetPlatform.windows}));

  testWidgets('macOS uses local modifiers, not the reported platform', (
    tester,
  ) async {
    await _mount(tester);
    expect(_shortcut('切换全屏显示', '⌃⌥↵'), findsOneWidget);
    expect(_shortcut('切换下一个屏幕', '⌃⌥N'), findsOneWidget);
    expect(_shortcut('切换观看 / 操作模式', '⌃⌥V'), findsOneWidget);
    expect(_shortcut('进入或退出小窗模式', '⌃⌥U'), findsOneWidget);
    expect(_shortcut('固定或取消固定全屏工具栏', r'⌃\'), findsOneWidget);
    _noFakes();
  }, variant: const TargetPlatformVariant({TargetPlatform.macOS}));

  testWidgets('Linux omits Windows/macOS-only conditional combinations', (
    tester,
  ) async {
    await _mount(tester);
    expect(_shortcut('切换全屏显示', 'Ctrl+Alt+Enter'), findsOneWidget);
    expect(_shortcut('切换下一个屏幕', 'Ctrl+Alt+N'), findsOneWidget);
    expect(_shortcut('切换观看 / 操作模式', 'Ctrl+Alt+V'), findsOneWidget);
    expect(find.text('进入或退出小窗模式'), findsNothing);
    expect(find.text('固定或取消固定全屏工具栏'), findsNothing);
    _noFakes();
  }, variant: const TargetPlatformVariant({TargetPlatform.linux}));

  testWidgets('a mobile viewer does not advertise desktop keys', (
    tester,
  ) async {
    await _mount(tester, reportedLocal: 'android');
    expect(find.text('键盘'), findsNothing);
    expect(find.text('切换全屏显示'), findsNothing);
    expect(find.text('切换下一个屏幕'), findsNothing);
    expect(find.text('切换观看 / 操作模式'), findsNothing);
    expect(find.text('进入或退出小窗模式'), findsNothing);
    expect(find.text('固定或取消固定全屏工具栏'), findsNothing);
    _noFakes(desktop: false);
  }, variant: const TargetPlatformVariant({TargetPlatform.windows}));

  testWidgets('editor rejects a duplicate chord and updates only on saved readback', (
    tester,
  ) async {
    final fixture = _SettingsFixture('windows', shortcuts: ForegroundShortcuts.defaults);
    await _mount(tester, fixture: fixture);
    final action = find.ancestor(
      of: find.text('切换全屏显示'), matching: find.byType(Row),
    ).first;
    final edit = find.descendant(of: action, matching: find.byKey(const ValueKey('编辑切换全屏显示')));
    const control = LogicalKeyboardKey.controlLeft;
    const alt = LogicalKeyboardKey.altLeft;
    const shift = LogicalKeyboardKey.shiftLeft;

    await tester.tap(edit);
    await tester.pumpAndSettle();
    await tester.sendKeyDownEvent(control);
    await tester.sendKeyDownEvent(alt);
    await tester.sendKeyEvent(LogicalKeyboardKey.keyN);
    await tester.sendKeyUpEvent(alt);
    await tester.sendKeyUpEvent(control);
    await tester.pumpAndSettle();
    expect(find.text('此组合键已分配给其他功能或本机例外。'), findsOneWidget);

    Future<void> choose(LogicalKeyboardKey key) async {
      await tester.sendKeyDownEvent(control);
      await tester.sendKeyDownEvent(shift);
      await tester.sendKeyEvent(key);
      await tester.sendKeyUpEvent(shift);
      await tester.sendKeyUpEvent(control);
      await tester.pumpAndSettle();
      await tester.tap(find.text('保存'));
      await tester.pumpAndSettle();
    }

    await choose(LogicalKeyboardKey.keyF);
    expect(_shortcut('切换全屏显示', 'Ctrl+Shift+F'), findsOneWidget);
    expect(_shortcut('切换全屏显示', 'Ctrl+Alt+Enter'), findsNothing);

    fixture.refuse = true;
    await tester.tap(edit);
    await tester.pumpAndSettle();
    await choose(LogicalKeyboardKey.keyJ);
    expect(_shortcut('切换全屏显示', 'Ctrl+Shift+F'), findsOneWidget);
    expect(_shortcut('切换全屏显示', 'Ctrl+Shift+J'), findsNothing);
  }, variant: const TargetPlatformVariant({TargetPlatform.windows}));
}
