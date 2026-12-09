import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/dialogs/connect_dialogs.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

void main() {
  testWidgets('password prompt does not promise passwordless trust', (
    tester,
  ) async {
    await tester.pumpWidget(
      ShadApp(
        theme: buildFarlinkTheme(Brightness.light),
        home: const ConnectPasswordDialog(targetLabel: '示例设备'),
      ),
    );
    await tester.pump();

    expect(find.text('输入访问密码'), findsOneWidget);
    expect(find.textContaining('可留空'), findsNothing);
    expect(find.text('记住密码'), findsOneWidget);
    expect(find.text('仅观看模式'), findsOneWidget);
    expect(find.text('连接'), findsOneWidget);
  });
}
