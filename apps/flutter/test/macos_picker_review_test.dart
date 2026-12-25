import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/dialogs/quick_launch_picker_dialog.dart';
import 'package:flutter/foundation.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

typedef _Item = ({String title, String command, String iconBase64});

void _pickerTest(
  String name,
  Future<void> Function(WidgetTester) interact, {
  List<_Item>? expected,
  Size size = const Size(440, 360),
}) {
  for (final brightness in Brightness.values) {
    testWidgets('$name ($brightness)', (tester) async {
      addTearDown(tester.view.reset);
      tester.view.devicePixelRatio = 1;
      tester.view.physicalSize = size;
      await tester.pumpWidget(
        ShadApp(theme: buildFarlinkTheme(brightness), home: const Text('Home')),
      );
      final result = showShadDialog<List<_Item>>(
        context: tester.element(find.text('Home')),
        builder: (_) => QuickLaunchPickerDialog(
          device: const DeviceEntry(id: 'test', displayName: 'Test'),
          existingCommands: const {'/apps/mail'},
          loadApps: () => Stream.value(const [
            RemoteInstalledApp(name: 'Mail', path: '/Apps/Mail'),
            RemoteInstalledApp(name: 'Notes', path: '/Apps/Notes'),
            RemoteInstalledApp(name: 'Maps', path: '/Apps/Maps'),
          ]),
        ),
      );
      await tester.pumpAndSettle();
      final tokens = FarlinkTokens.forPalette(
        brightness,
        FarlinkAccent.glacierBlue,
      );
      expect(
        tester.widget<ShadDialog>(find.byType(ShadDialog)).backgroundColor,
        brightness == Brightness.dark ? tokens.cardBg : tokens.workspaceBg,
      );
      await interact(tester);
      await tester.pumpAndSettle();
      expect(find.byType(QuickLaunchPickerDialog), findsNothing);
      expect(await result, expected);
    }, variant: TargetPlatformVariant.only(TargetPlatform.macOS));
  }
}

void main() {
  final fields = find.byType(EditableText);
  _pickerTest(
    'Search keeps selections and excludes existing apps',
    (tester) async {
      expect(tester.widget<EditableText>(fields).focusNode.hasFocus, isTrue);
      expect(find.text('已添加'), findsOneWidget);
      await tester.tap(find.text('Mail'));
      await tester.pump();
      expect(find.text('添加 (1)'), findsNothing);
      await tester.tap(find.text('Notes'));
      await tester.pump();
      expect(find.text('添加 (1)'), findsOneWidget);
      await tester.enterText(fields, 'MAP');
      await tester.pumpAndSettle();
      expect(find.text('Notes'), findsNothing);
      await tester.tap(find.text('Maps'));
      await tester.pump();
      await tester.tap(find.text('添加 (2)'));
    },
    size: const Size(800, 640),
    expected: const [
      (title: 'Notes', command: '/Apps/Notes', iconBase64: ''),
      (title: 'Maps', command: '/Apps/Maps', iconBase64: ''),
    ],
  );

  _pickerTest(
    'Manual entry fits 440×360',
    (tester) async {
      await tester.tap(find.text('手动添加'));
      await tester.pumpAndSettle();
      await tester.enterText(fields.first, '  Editor  ');
      await tester.ensureVisible(fields.last);
      await tester.pumpAndSettle();
      expect(fields.last.hitTestable(), findsOneWidget);
      await tester.enterText(fields.last, ' /Apps/Editor ');
      await tester.pumpAndSettle();
      await tester.tap(find.text('添加'));
    },
    expected: const [
      (title: 'Editor', command: '/Apps/Editor', iconBase64: ''),
    ],
  );

  _pickerTest('Cancel discards selection at 440×360', (tester) async {
    await tester.tap(find.text('Notes'));
    await tester.pump();
    expect(find.text('添加 (1)'), findsOneWidget);
    await tester.tap(find.text('取消'));
  });
}
