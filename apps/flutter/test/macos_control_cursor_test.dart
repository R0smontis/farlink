import 'package:farlink_app/ui/widgets/desktop_control_cursor.dart';
import 'package:flutter/gestures.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

void main() {
  testWidgets(
    'Desktop controls keep their hover and click actions without a pointing hand',
    (tester) async {
      var taps = 0;
      var enters = 0;
      var exits = 0;
      Widget item(MouseCursor cursor, String label) => MouseRegion(
        cursor: cursor,
        onEnter: (_) => enters++,
        onExit: (_) => exits++,
        child: SizedBox(width: 200, height: 40, child: Text(label)),
      );
      await tester.pumpWidget(
        ShadApp(
          home: DesktopControlCursor(
            child: Center(
              child: Column(
                children: [
                  ShadButton(
                    onPressed: () => taps++,
                    child: const Text('Button'),
                  ),
                  ShadSwitch(value: true, onChanged: (_) => taps++),
                  item(SystemMouseCursors.click, 'Action'),
                  item(SystemMouseCursors.text, 'Text'),
                  item(SystemMouseCursors.resizeColumn, 'Resize'),
                  item(SystemMouseCursors.grab, 'Handle'),
                  item(SystemMouseCursors.grabbing, 'Drag'),
                  item(SystemMouseCursors.none, 'Hidden'),
                  const RemoteDesktopMouseRegion(
                    cursor: SystemMouseCursors.click,
                    child: Text('Remote'),
                  ),
                ],
              ),
            ),
          ),
        ),
      );
      await tester.pumpAndSettle();
      final mouse = TestPointer(41, PointerDeviceKind.mouse);
      Future<void> check(Finder target, MouseCursor cursor) async {
        await tester.sendEventToBinding(mouse.hover(tester.getCenter(target)));
        await tester.pump();
        expect(
          tester.binding.mouseTracker.debugDeviceActiveCursor(mouse.device),
          cursor,
          reason: target.toString(),
        );
      }

      await check(find.text('Button'), SystemMouseCursors.basic);
      await tester.tap(find.text('Button'));
      await check(find.byType(ShadSwitch), SystemMouseCursors.basic);
      await tester.tap(find.byType(ShadSwitch));
      expect(taps, 2);
      await check(find.text('Action'), SystemMouseCursors.basic);
      expect(enters, 1);
      await check(find.text('Text'), SystemMouseCursors.text);
      expect(exits, 1);
      await check(find.text('Resize'), SystemMouseCursors.resizeColumn);
      await check(find.text('Handle'), SystemMouseCursors.basic);
      await check(find.text('Drag'), SystemMouseCursors.grabbing);
      await check(find.text('Hidden'), SystemMouseCursors.none);
      await check(find.text('Remote'), SystemMouseCursors.click);
      await tester.pumpWidget(const SizedBox());
    },
    variant: const TargetPlatformVariant({
      TargetPlatform.macOS,
      TargetPlatform.windows,
    }),
  );
}
