import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/widgets/macos_dialog_button.dart';
import 'package:flutter/gestures.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

void main() {
  for (final dark in [false, true]) {
    for (final primary in [false, true]) {
      testWidgets(
        'Mac dialog button only changes on press, dark=$dark primary=$primary',
        (tester) async {
          var calls = 0;
          await tester.pumpWidget(
            ShadApp(
              theme: buildFarlinkTheme(
                dark ? Brightness.dark : Brightness.light,
              ),
              home: Center(
                child: MacDialogButton('保存更改', () => calls++, primary: primary),
              ),
            ),
          );
          await tester.pumpAndSettle();
          final button = find.byType(MacDialogButton);
          final face = find.descendant(
            of: button,
            matching: find.byWidgetPredicate(
              (w) => w is Container && w.constraints?.minHeight == 24,
            ),
          );
          Color color() =>
              (tester.widget<Container>(face).decoration! as BoxDecoration)
                  .color!;
          expect(
            tester.widget<Text>(find.text('保存更改')).style?.fontWeight,
            FontWeight.w400,
          );
          final normal = color();
          final rect = tester.getRect(face);
          expect(rect.size, const Size(72, 24));
          expect(tester.getSize(button), const Size(72, 36));
          final mouse = await tester.createGesture(
            kind: PointerDeviceKind.mouse,
          );
          await mouse.addPointer(location: Offset.zero);
          final center = rect.center;
          await mouse.moveTo(center);
          await tester.pump();
          expect(color(), normal);
          await tester.pump(const Duration(milliseconds: 60));
          expect(color(), normal);
          await tester.pumpAndSettle();
          expect(color(), normal);
          expect(tester.getRect(face), rect);
          await mouse.down(center);
          await tester.pump(const Duration(milliseconds: 120));
          expect(color(), isNot(normal));
          expect(tester.getRect(face), rect);
          expect(calls, 0);
          await mouse.up();
          await tester.pump();
          expect(color(), normal);
          await tester.pumpAndSettle();
          expect(color(), normal);
          expect(calls, 1);
          await mouse.down(center);
          await tester.pump(const Duration(milliseconds: 120));
          await mouse.moveTo(Offset.zero);
          await tester.pumpAndSettle();
          expect(color(), normal);
          await mouse.up();
          await mouse.removePointer();
          expect(calls, 1);
        },
        variant: TargetPlatformVariant.only(TargetPlatform.macOS),
      );
    }
  }
  testWidgets('Unavailable add remains neutral on hover and press', (
    tester,
  ) async {
    await tester.pumpWidget(
      ShadApp(
        theme: buildFarlinkTheme(Brightness.light),
        home: const Center(child: MacDialogButton('添加', null, primary: true)),
      ),
    );
    await tester.pumpAndSettle();
    final button = find.byType(MacDialogButton);
    final disabled = tester.widget<ShadButton>(find.byType(ShadButton));
    expect(disabled.enabled, isFalse);
    final mouse = await tester.createGesture(kind: PointerDeviceKind.mouse);
    final pos = tester.getCenter(button);
    await mouse.addPointer(location: pos);
    await mouse.down(pos);
    await tester.pump(const Duration(milliseconds: 140));
    expect(disabled.statesController!.value, {ShadState.disabled});
    await mouse.up();
    await mouse.removePointer();
  });
}
