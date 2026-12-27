import 'dart:convert';

import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/mcp/desktop_setup.dart';
import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/split_home/settings_page.dart';
import 'package:flutter/foundation.dart' show defaultTargetPlatform;
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

final _windows = McpDesktopSetup.forExecutable(
  r"C:\便携 100%\O'Brien\Farlink\farlink_app.exe",
  windows: true,
);
final _mac = McpDesktopSetup.forExecutable(
  "/Applications/测试 #1/O'Brien.app/Contents/MacOS/farlink_app",
  windows: false,
);
const _desktop = TargetPlatformVariant({
  TargetPlatform.windows,
  TargetPlatform.macOS,
});

Future<void> _mount(
  WidgetTester tester,
  McpDesktopSetup? Function() setup, {
  Brightness brightness = Brightness.light,
}) async {
  tester.view.devicePixelRatio = 1;
  tester.view.physicalSize = const Size(496, 430);
  addTearDown(tester.view.reset);
  await tester.pumpWidget(
    ProviderScope(
      overrides: [
        farlinkControllerProvider.overrideWith(
          (ref) => FarlinkController(
            autoStartCore: false,
            persistLocalUiPrefs: false,
          ),
        ),
        mcpSetupProvider.overrideWith((ref) => setup()),
      ],
      child: ShadApp(
        theme: buildFarlinkTheme(brightness),
        home: const SettingsPage(),
      ),
    ),
  );
  await tester.pumpAndSettle();
}

Future<void> _tap(WidgetTester tester, String label) async {
  final finder = find.text(label);
  await tester.ensureVisible(finder);
  await tester.pumpAndSettle();
  await tester.tap(finder);
  await tester.pumpAndSettle();
}

void main() {
  test('configuration quotes shell arguments but keeps JSON paths literal', () {
    expect(_windows.script, r"C:\便携 100%\O'Brien\Farlink\data\mcp\server.mjs");
    expect(
      _windows.command,
      r"codex mcp add farlink -- node 'C:\便携 100%\O''Brien\Farlink\data\mcp\server.mjs'",
    );
    expect(
      _mac.script,
      "/Applications/测试 #1/O'Brien.app/Contents/Resources/mcp/server.mjs",
    );
    expect(
      _mac.command,
      r"codex mcp add farlink -- node '/Applications/测试 #1/O'\''Brien.app/Contents/Resources/mcp/server.mjs'",
    );
    for (final profile in [_windows, _mac]) {
      expect(jsonDecode(profile.json), {
        'mcpServers': {
          'farlink': {
            'command': 'node',
            'args': [profile.script],
          },
        },
      });
    }
  });

  testWidgets(
    'desktop settings give a three-step guide and copy exactly the selected format',
    (tester) async {
      final profile = defaultTargetPlatform == TargetPlatform.windows
          ? _windows
          : _mac;
      final copied = <String>[];
      tester.binding.defaultBinaryMessenger.setMockMethodCallHandler(
        SystemChannels.platform,
        (call) async {
          if (call.method == 'Clipboard.setData') {
            copied.add(call.arguments['text'] as String);
          }
          return null;
        },
      );
      await _mount(tester, () => profile);
      expect(find.text('连接 AI 助手'), findsNothing);
      await _tap(tester, 'MCP');
      expect(find.text('进入远控窗口'), findsOneWidget);
      expect(find.text('核对配对码并授权'), findsOneWidget);
      expect(
        find.textContaining(profile.windows ? '在 PowerShell 中运行' : '在终端中运行'),
        findsOneWidget,
      );
      expect(find.text(profile.command), findsOneWidget);
      expect(copied, isEmpty);
      await _tap(tester, '复制命令');
      expect(find.text('已复制'), findsOneWidget);
      await _tap(tester, '通用 JSON');
      expect(find.text(profile.json), findsOneWidget);
      await _tap(tester, '复制配置');
      expect(copied, [profile.command, profile.json]);
      await tester.pump(const Duration(seconds: 3));
      expect(find.text('复制配置'), findsOneWidget);
      await tester.ensureVisible(find.text('核对配对码并授权'));
      await tester.pumpAndSettle();
      if (profile.windows) {
        expect(find.text('设置').hitTestable(), findsOneWidget);
        expect(find.text('网络').hitTestable(), findsOneWidget);
      }
      await _tap(tester, '网络');
      expect(find.text('代理设置').hitTestable(), findsOneWidget);
      expect(find.text('连接 AI 助手'), findsNothing);
      expect(tester.takeException(), isNull);
    },
    variant: _desktop,
  );

  testWidgets(
    'missing bundled MCP script can be detected again without granting access',
    (tester) async {
      McpDesktopSetup? setup;
      await _mount(tester, () => setup, brightness: Brightness.dark);
      await _tap(tester, 'MCP');
      expect(find.textContaining('未找到随应用安装的'), findsOneWidget);
      expect(find.byKey(const ValueKey('mcp-copy')), findsNothing);
      setup = _mac;
      await _tap(tester, '重新检测');
      expect(find.text(_mac.command), findsOneWidget);
      expect(find.text('复制命令'), findsOneWidget);
    },
    variant: _desktop,
  );

  testWidgets(
    'unavailable platforms do not expose a desktop integration',
    (tester) async {
      await _mount(tester, () => fail('should not resolve the script'));
      expect(find.text('MCP'), findsNothing);
    },
    variant: const TargetPlatformVariant({
      TargetPlatform.android,
      TargetPlatform.linux,
      TargetPlatform.iOS,
    }),
  );
}
