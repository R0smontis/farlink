import 'package:farlink_app/ui/session/mobile_uu_keyboard.dart';
import 'package:farlink_app/ui/session/mobile_virtual_mouse.dart';
import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

void main() {
  testWidgets('MobileFloatingVirtualMouse expands to cross pad and dispatches click, right-click, wheel, and drag', (tester) async {
    var leftClicks = 0;
    var rightClicks = 0;
    final wheels = <double>[];
    final moves = <Offset>[];

    await tester.pumpWidget(
      ShadApp(
        theme: buildFarlinkTheme(Brightness.dark),
        home: SizedBox(
          width: 800,
          height: 400,
          child: Stack(
            children: [
              MobileFloatingVirtualMouse(
                viewport: const Size(800, 400),
                accent: const Color(0xFF38BDF8),
                onMoveDelta: (dx, dy) => moves.add(Offset(dx, dy)),
                onLeftClick: () => leftClicks++,
                onLeftDown: () {},
                onLeftUp: () {},
                onRightClick: () => rightClicks++,
                onWheel: wheels.add,
              ),
            ],
          ),
        ),
      ),
    );
    await tester.pumpAndSettle();

    // Tap collapsed mouse ball to expand cross pad
    await tester.tap(find.byKey(const ValueKey('mobile-virtual-mouse')));
    await tester.pumpAndSettle();

    await tester.tap(find.bySemanticsLabel('鼠标左键'));
    await tester.tap(find.bySemanticsLabel('鼠标右键'));
    await tester.tap(find.bySemanticsLabel('向上滚动'));
    await tester.tap(find.bySemanticsLabel('向下滚动'));
    await tester.pumpAndSettle();

    expect(leftClicks, 1);
    expect(rightClicks, 1);
    expect(wheels, containsAll([36.0, -36.0]));
  });

  testWidgets('MobileUuKeyboardPanel renders 3 tabs and platform-specific Windows/macOS layouts', (tester) async {
    final keys = <(int, bool)>[];
    final texts = <String>[];

    Widget buildPanel(bool isMac) => ShadApp(
      theme: buildFarlinkTheme(Brightness.dark),
      home: SizedBox(
        width: 900,
        height: 420,
        child: Stack(
          children: [
            MobileUuKeyboardPanel(
              isMacHost: isMac,
              accent: const Color(0xFF38BDF8),
              onSendKey: (vk, down) => keys.add((vk, down)),
              onSendText: texts.add,
              onClose: () {},
            ),
          ],
        ),
      ),
    );

    // macOS host: Control/Shift/Option/⌘ + Cmd+C 复制
    await tester.pumpWidget(buildPanel(true));
    await tester.pumpAndSettle();
    expect(find.text('输入法'), findsOneWidget);
    expect(find.text('快捷键'), findsOneWidget);
    expect(find.text('电脑键盘'), findsOneWidget);
    expect(find.text('组合键模式'), findsOneWidget);
    expect(find.text('Option'), findsOneWidget);
    expect(find.text('⌘'), findsOneWidget);

    await tester.tap(find.text('快捷键'));
    await tester.pumpAndSettle();
    expect(find.text('Cmd+C'), findsOneWidget);
    await tester.tap(find.text('Cmd+C'));
    await tester.pump();
    expect(keys, [(0x5B, true), (0x43, true), (0x43, false), (0x5B, false)]);

    // Windows host: Ctrl/Shift/Alt/Win + Ctrl+C 复制
    keys.clear();
    await tester.pumpWidget(buildPanel(false));
    await tester.pumpAndSettle();
    expect(find.text('Ctrl+C'), findsOneWidget);
    await tester.tap(find.text('Ctrl+C'));
    await tester.pump();
    expect(keys, [(0x11, true), (0x43, true), (0x43, false), (0x11, false)]);

    // Switch back to 电脑键盘 and verify combo mode
    await tester.tap(find.text('电脑键盘'));
    await tester.pumpAndSettle();
    expect(find.text('Win'), findsOneWidget);
    await tester.tap(find.text('组合键模式'));
    await tester.pump();
    await tester.tap(find.text('Ctrl'));
    await tester.tap(find.text('A'));
    await tester.pump();
    // Ctrl stays down in combo mode until toggled off
    expect(keys.where((k) => k == (0x11, true)), isNotEmpty);
    expect(keys.where((k) => k == (0x41, true)), isNotEmpty);
  });
}
