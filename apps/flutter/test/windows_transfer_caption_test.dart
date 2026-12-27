import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/dialogs/windows_transfer_window.dart';
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

void main() {
  testWidgets('Only the transfer view receives caption actions and drags', (
    tester,
  ) async {
    const channel = MethodChannel('cn.farlink.app/native');
    final messenger = tester.binding.defaultBinaryMessenger;
    final actions = <String>[];
    messenger.setMockMethodCallHandler(channel, (call) async {
      expect(call.method, 'fileTransferWindowAction');
      final args = call.arguments as Map;
      expect(args['viewId'], tester.view.viewId);
      if (args['action'] == 'maximized') return false;
      actions.add(args['action'] as String);
      return null;
    });
    addTearDown(() => messenger.setMockMethodCallHandler(channel, null));
    var clicks = 0;
    await tester.pumpWidget(
      ShadApp(
        theme: buildFarlinkTheme(Brightness.light),
        home: WindowsTransferWindow(
          peerName: 'Desk',
          tools: GestureDetector(
            onTap: () => clicks++,
            child: const Text('Tool'),
          ),
          child: const SizedBox(),
        ),
      ),
    );
    await tester.pumpAndSettle();
    for (final label in ['Tool', '文件传输 · Desk']) {
      await tester.tap(find.text(label));
      await tester.pump(const Duration(milliseconds: 80));
      await tester.tap(find.text(label));
      await tester.pumpAndSettle();
    }
    expect(clicks, 2);
    expect(actions, ['zoom']);
    await tester.drag(find.text('文件传输 · Desk'), const Offset(50, 0));
    for (final action in ['minimize', 'zoom', 'close']) {
      await tester.tap(find.byKey(ValueKey('ft-window-$action')));
      await tester.pump(const Duration(milliseconds: 110));
    }
    expect(actions, ['zoom', 'drag', 'minimize', 'zoom', 'close']);
  }, variant: TargetPlatformVariant.only(TargetPlatform.windows));
}
