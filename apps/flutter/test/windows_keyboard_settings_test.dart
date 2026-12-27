import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/core/foreground_shortcuts.dart';
import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/session/keyboard_shortcut_settings.dart';
import 'package:farlink_app/ui/widgets/home_icon.dart';
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

const _windows = TargetPlatformVariant({TargetPlatform.windows});
const _localHelp = '远控时按下以下快捷键，仅在控制端本地响应，不会发送到被控端。';
const _functionHelp = '按下以下快捷键时，仅在本地触发对应功能，不会发送到被控端。';

class _KeyboardController extends FarlinkController {
  _KeyboardController(ForegroundShortcuts profile)
    : super(autoStartCore: false) {
    _report(profile);
  }

  void _report(ForegroundShortcuts profile) {
    state = state.copyWith(
      snapshot: CoreSnapshot(
        local: LocalDeviceState(
          platform: 'windows',
          foregroundShortcuts: profile,
        ),
      ),
    );
  }

  ForegroundShortcuts get profile => state.snapshot.local.foregroundShortcuts!;

  @override
  bool setForegroundShortcuts(
    ForegroundShortcuts shortcuts, {
    required ForegroundShortcuts expected,
  }) {
    if (expected != profile) return false;
    _report(shortcuts);
    return true;
  }

  @override
  void setMacModifierOrder(List<int> order) {
    state = state.copyWith(macModifierOrder: order);
  }
}

Future<_KeyboardController> _mount(
  WidgetTester tester, {
  double width = 760,
  bool home = true,
  Brightness brightness = Brightness.light,
  ForegroundShortcuts profile = ForegroundShortcuts.defaults,
}) async {
  tester.view.physicalSize = const Size(900, 1000);
  tester.view.devicePixelRatio = 1;
  addTearDown(tester.view.reset);
  final controller = _KeyboardController(profile);
  await tester.pumpWidget(
    ProviderScope(
      overrides: [farlinkControllerProvider.overrideWith((_) => controller)],
      child: ShadApp(
        theme: buildFarlinkTheme(brightness),
        home: Align(
          alignment: Alignment.topCenter,
          child: SizedBox(
            width: width,
            child: SingleChildScrollView(
              child: KeyboardShortcutSettings(useHomeIcons: home),
            ),
          ),
        ),
      ),
    ),
  );
  await tester.pumpAndSettle();
  return controller;
}

Finder _card(String title) => find
    .ancestor(of: find.text(title), matching: find.byType(DecoratedBox))
    .first;

Finder _button(String label) => find.widgetWithText(ShadButton, label);

void main() {
  testWidgets('Windows groups match the keyboard page dimensions and keycaps', (
    tester,
  ) async {
    await _mount(tester);
    final local = _card('仅控制端响应的快捷键');
    final actions = _card('功能快捷键');
    final first = tester.getRect(local);
    final second = tester.getRect(actions);
    expect(first.size, const Size(600, 72 + 1 + 56));
    expect(second.top - first.bottom, 4);
    expect(second.height, 72 + 57 * SessionShortcut.values.length);
    final decoration =
        tester.widget<DecoratedBox>(local).decoration as BoxDecoration;
    expect(decoration.color, const Color(0xFFFFFFFF));
    expect(decoration.borderRadius, BorderRadius.circular(4));
    expect(decoration.border, Border.all(color: FarlinkTokens.light.border));

    final icon = find.descendant(of: local, matching: find.byType(HomeIcon));
    expect(tester.getSize(icon), const Size.square(22));
    expect(tester.getTopLeft(icon).dx, first.left + 20);
    expect(tester.getCenter(icon).dy, first.top + 36);
    for (final text in [
      '仅控制端响应的快捷键',
      '功能快捷键',
      '切换全屏显示',
      _localHelp,
      _functionHelp,
    ]) {
      final label = find.text(text);
      expect(tester.getTopLeft(label).dx, first.left + 60);
      expect(
        tester.widget<Text>(label).style!.fontSize,
        text.endsWith('。') ? 12 : 14,
      );
    }
    expect(tester.getSize(_button('添加')), const Size(80, 24));
    expect(tester.getTopRight(_button('添加')).dx, first.right - 20);
    expect(tester.getTopRight(_button('还原默认按键').first).dx, second.right - 20);

    final edit = find.byKey(const ValueKey('编辑切换全屏显示'));
    final pencil = find.descendant(of: edit, matching: find.byType(HomeIcon));
    expect(tester.widget<HomeIcon>(pencil).glyph, HomeGlyph.edit);
    expect(tester.getCenter(edit).dy, second.top + 72 + 1 + 28);
    expect(tester.getTopRight(edit).dx, second.right - 20);
    final chord = find.bySemanticsLabel('Ctrl+Alt+Enter');
    expect(tester.getTopRight(chord).dx, tester.getTopLeft(edit).dx - 6);
    for (final part in ['Ctrl', 'Alt', 'Enter']) {
      final key = find.descendant(of: chord, matching: find.text(part));
      expect(
        tester.widget<Text>(key).style!.color,
        FarlinkTokens.light.keycapText,
      );
      final cap = find
          .ancestor(of: key, matching: find.byType(DecoratedBox))
          .first;
      expect(
        (tester.widget<DecoratedBox>(cap).decoration as BoxDecoration).color,
        FarlinkTokens.light.keycapBg,
      );
    }
  }, variant: _windows);

  testWidgets('editing, local exceptions and restoring respect conflicts', (
    tester,
  ) async {
    final controller = await _mount(tester);
    final restore = _button('还原默认按键').first;
    expect(tester.widget<ShadButton>(restore).enabled, isFalse);

    Future<void> tap(Finder target) async {
      await tester.tap(target);
      await tester.pumpAndSettle();
    }

    Future<void> saveChord(LogicalKeyboardKey main) async {
      await tester.sendKeyDownEvent(LogicalKeyboardKey.controlLeft);
      await tester.sendKeyDownEvent(LogicalKeyboardKey.altLeft);
      await tester.sendKeyEvent(main);
      await tester.sendKeyUpEvent(LogicalKeyboardKey.altLeft);
      await tester.sendKeyUpEvent(LogicalKeyboardKey.controlLeft);
      await tester.pumpAndSettle();
      await tap(find.text('保存'));
    }

    await tap(find.byKey(const ValueKey('编辑切换全屏显示')));
    await saveChord(LogicalKeyboardKey.keyF);
    expect(find.bySemanticsLabel('Ctrl+Alt+F'), findsOneWidget);
    await tap(_button('添加'));
    await saveChord(LogicalKeyboardKey.enter);
    expect(controller.profile.local, [SessionShortcut.fullscreen.defaultChord]);
    await tap(restore);
    expect(find.text('默认组合键已被控制端占用，请先移除冲突项。'), findsOneWidget);
    await tap(find.byKey(const ValueKey('移除 Ctrl+Alt+Enter')));
    expect(find.text('当前暂无配置'), findsOneWidget);
    await tap(restore);
    expect(controller.profile, ForegroundShortcuts.defaults);
    expect(find.bySemanticsLabel('Ctrl+Alt+Enter'), findsOneWidget);
    expect(tester.widget<ShadButton>(restore).enabled, isFalse);
  }, variant: _windows);

  testWidgets('removing a local shortcut re-enables adding at the limit', (
    tester,
  ) async {
    var profile = ForegroundShortcuts.defaults;
    for (var i = 0; i < ForegroundShortcuts.maxLocal; i++) {
      profile = profile.addLocal((modifiers: 1, usage: 0x04 + i));
    }
    final controller = await _mount(tester, profile: profile);
    expect(tester.widget<ShadButton>(_button('添加')).enabled, isFalse);
    final remove = find.byKey(const ValueKey('移除 Ctrl+A'));
    final chord = find.bySemanticsLabel('Ctrl+A');
    expect(
      tester.getTopRight(find.text('A')).dx,
      tester.getTopLeft(remove).dx - 6 - 8,
    );
    expect(tester.getTopRight(chord).dx, tester.getTopLeft(remove).dx - 6);
    await tester.tap(remove);
    await tester.pumpAndSettle();
    expect(controller.profile.local.length, ForegroundShortcuts.maxLocal - 1);
    expect(tester.widget<ShadButton>(_button('添加')).enabled, isTrue);
  }, variant: _windows);

  testWidgets('a narrow dark page wraps keys and keeps Mac mapping usable', (
    tester,
  ) async {
    final controller = await _mount(
      tester,
      width: 280,
      brightness: Brightness.dark,
      profile: ForegroundShortcuts.defaults.bind(SessionShortcut.fullscreen, (
        modifiers: 15,
        usage: 0x2a,
      )),
    );
    final card = _card('功能快捷键');
    expect(tester.getSize(card).width, 280);
    final decoration =
        tester.widget<DecoratedBox>(card).decoration as BoxDecoration;
    expect(decoration.color, FarlinkTokens.dark.cardBg);
    expect(
      find.bySemanticsLabel('Ctrl+Alt+Shift+Win+Backspace'),
      findsOneWidget,
    );
    expect(tester.takeException(), isNull);

    final command = find.text('⌘ Command');
    await tester.ensureVisible(command);
    await tester.tap(command);
    await tester.pumpAndSettle();
    await tester.sendKeyEvent(LogicalKeyboardKey.arrowDown);
    await tester.sendKeyEvent(LogicalKeyboardKey.enter);
    await tester.pumpAndSettle();
    expect(controller.state.macModifierOrder, [1, 0, 2]);
    final reset = _button('还原默认按键').last;
    await tester.ensureVisible(reset);
    await tester.tap(reset);
    await tester.pumpAndSettle();
    expect(controller.state.macModifierOrder, [0, 1, 2]);
    expect(tester.takeException(), isNull);
  }, variant: _windows);

  testWidgets('Windows session menu retains its original layout', (
    tester,
  ) async {
    await _mount(tester, home: false);
    expect(find.text(_localHelp), findsNothing);
    expect(find.text(_functionHelp), findsNothing);
    expect(tester.getSize(_button('添加')).height, 32);
    expect(find.bySemanticsLabel('Ctrl+Alt+Enter'), findsOneWidget);
  }, variant: _windows);

  testWidgets(
    'the new layout stays off on other desktops',
    (tester) async {
      await _mount(tester);
      expect(find.text(_localHelp), findsNothing);
      expect(find.text(_functionHelp), findsNothing);
      expect(tester.getSize(_button('添加')).height, 32);
    },
    variant: const TargetPlatformVariant({
      TargetPlatform.macOS,
      TargetPlatform.linux,
    }),
  );
}
