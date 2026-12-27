import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_ffi.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/dialogs/file_transfer_dialog.dart';
import 'package:farlink_app/ui/dialogs/more_tools_dialog.dart';
import 'package:farlink_app/ui/split_home/remote_assist_page.dart';
import 'package:fluent_ui/fluent_ui.dart' as fluent;
import 'package:flutter/foundation.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

class _Files extends Fake implements FarlinkFileTransferClient {
  int _id = 0;
  @override
  void open() {}
  @override
  int list(String path, {required bool local}) => ++_id;
  @override
  void cancelList(int id) {}
  @override
  FarlinkFileTransferSnapshot poll() => const FarlinkFileTransferSnapshot(
    connected: true,
    authorized: true,
    browserSupported: true,
    generation: 1,
    tasks: [],
    events: [],
  );
}

class _AssistController extends FarlinkController {
  _AssistController() : super(autoStartCore: false) {
    state = FarlinkAppState(
      snapshot: CoreSnapshot(
        coreLoaded: true,
        local: LocalDeviceState(
          platform: defaultTargetPlatform.name.toLowerCase(),
          deviceId: '123456789',
          password: 'HostPw42',
          allowRemoteAssist: false,
        ),
      ),
    );
  }
}

Future<void> _pump(
  WidgetTester tester,
  Brightness brightness,
  Size size,
  Widget home,
) async {
  tester.view.devicePixelRatio = 1;
  tester.view.physicalSize = size;
  addTearDown(tester.view.reset);
  await tester.pumpWidget(
    ShadApp(theme: buildFarlinkTheme(brightness), home: home),
  );
  await tester.pump();
}

Finder _container(String label) =>
    find.ancestor(of: find.text(label), matching: find.byType(Container)).first;

Color? _fill(WidgetTester tester, String label) =>
    (tester.widget<Container>(_container(label)).decoration as BoxDecoration)
        .color;

void main() {
  const desktop = TargetPlatformVariant({
    TargetPlatform.macOS,
    TargetPlatform.windows,
  });
  final platforms = TargetPlatformVariant({
    ...desktop.values,
    TargetPlatform.android,
  });
  testWidgets(
    'Desktop transfer title never covers tools on resize or with a long device name',
    (tester) async {
      const name = '长设备名称 — Office Workstation in Studio 2 / 2026';
      await _pump(
        tester,
        Brightness.light,
        const Size(1040, 680),
        FileTransferDialog(
          client: _Files(),
          standaloneWindow: true,
          peerName: name,
          defaultQuickDir: '/Users/Demo/Downloads/默认快捷目录名称较长的场景',
        ),
      );
      for (final size in const [
        Size(1040, 680),
        Size(820, 600),
        Size(732, 468),
        Size(731, 840),
        Size(480, 320),
      ]) {
        tester.view.physicalSize = size;
        await tester.pump();
        expect(tester.takeException(), isNull, reason: '$size');
        final title = find.text('文件传输 · $name');
        final bounds = tester.getRect(title);
        if (defaultTargetPlatform == TargetPlatform.macOS) {
          expect(bounds.left, greaterThanOrEqualTo(75));
        } else {
          final close = find.byKey(const ValueKey('ft-window-close'));
          expect(close.hitTestable(), findsOneWidget);
          expect(bounds.right, lessThan(tester.getRect(close).left));
        }
        expect(tester.widget<Text>(title).overflow, TextOverflow.ellipsis);
        expect(tester.getRect(find.text('列表')).overlaps(bounds), isFalse);
        expect(find.text('网格').hitTestable(), findsOneWidget);
        expect(find.text('记住传输路径').hitTestable(), findsOneWidget);
      }
      await tester.pumpWidget(const SizedBox());
    },
    variant: desktop,
  );

  for (final brightness in Brightness.values) {
    final dark = brightness == Brightness.dark;
    final tokens = FarlinkTokens.forPalette(
      brightness,
      FarlinkAccent.glacierBlue,
    );

    testWidgets(
      'Both desktop windows put the title next to their platform toolbar ($brightness)',
      (tester) async {
        final mac = defaultTargetPlatform == TargetPlatform.macOS;
        String? mode;
        bool? remember;
        await _pump(
          tester,
          brightness,
          const Size(1100, 720),
          FileTransferDialog(
            client: _Files(),
            standaloneWindow: true,
            localName: 'Local',
            peerName: 'Peer',
            onViewModeChanged: (value) => mode = value,
            onRememberPathsChanged: (value) => remember = value,
          ),
        );
        final title = find.text('文件传输 · Peer');
        expect(title, findsOneWidget);
        final bounds = tester.getRect(title);
        expect(bounds.left, mac ? greaterThan(75) : lessThan(24));
        expect(bounds.right, lessThan(tester.getRect(find.text('列表')).left));
        expect(bounds.center.dy, closeTo(tester.getCenter(find.text('列表')).dy, 1));
        final quickDir = find.ancestor(
          of: find.text('设置默认快捷目录'),
          matching: find.byType(mac ? ShadButton : fluent.Button),
        );
        if (mac) {
          final button = tester.widget<ShadButton>(quickDir);
          expect(button.variant, ShadButtonVariant.outline);
          expect(button.backgroundColor, tokens.workspaceBg);
        } else {
          expect(find.byType(fluent.TitleBar), findsOneWidget);
          final minimize = find.byKey(const ValueKey('ft-window-minimize'));
          expect(tester.getRect(quickDir).right, lessThan(tester.getRect(minimize).left));
          expect(find.byKey(const ValueKey('ft-window-close')).hitTestable(), findsOneWidget);
        }
        final leading = tester.getRect(find.text('列表')).left;
        final trailing = tester.getRect(find.byType(FileTransferDialog)).right -
            tester.getRect(quickDir).right;
        expect(leading, greaterThan(trailing));

        tester.view.physicalSize = const Size(464, 278);
        await tester.pump();
        expect(title, findsOneWidget);
        await tester.tap(find.text('网格'));
        await tester.tap(find.text('记住传输路径'));
        await tester.pump();
        expect(mode, 'grid');
        expect(remember, isFalse);
        await tester.ensureVisible(quickDir);
        await tester.pump();
        expect(quickDir.hitTestable(), findsOneWidget);
        await tester.pump(const Duration(milliseconds: 110));
        await tester.pumpWidget(const SizedBox());
      },
      variant: desktop,
    );

    testWidgets(
      'More Tools keeps disabled actions inert in a narrow dialog ($brightness)',
      (tester) async {
        final mac = defaultTargetPlatform == TargetPlatform.macOS;
        await _pump(
          tester,
          brightness,
          const Size(800, 640),
          const Text('Home'),
        );
        var copied = false;
        void disabled() => fail('Offline action was invoked');
        showShadDialog<void>(
          context: tester.element(find.text('Home')),
          builder: (_) => MoreToolsDialog(
            device: const DeviceEntry(
              id: 'peer',
              displayName: 'Peer',
              presenceKnown: true,
            ),
            onFileTransfer: disabled,
            onWatchMode: disabled,
            onPortForward: disabled,
            onWake: disabled,
            onCopyEndpoint: () => copied = true,
          ),
        );
        await tester.pumpAndSettle();
        if (mac) {
          expect(tester.getSize(_container('文件传输')).width, 500);
        }
        tester.view.physicalSize = const Size(360, 640);
        await tester.pumpAndSettle();
        expect(find.text('更多工具'), findsOneWidget);
        final close = find.ancestor(
          of: find.text('关闭'),
          matching: find.byType(ShadButton),
        );
        expect(close.hitTestable(), findsOneWidget);
        expect(
          tester.widget<ShadButton>(close).variant,
          mac ? ShadButtonVariant.ghost : ShadButtonVariant.outline,
        );
        expect(tester.getSize(_container('文件传输')).height, mac ? 60 : 48);
        final lightFill = mac
            ? const Color(0xFFE7EAF0)
            : const Color(0xFFF5F6F8);
        expect(
          _fill(tester, '文件传输'),
          dark ? (mac ? tokens.softButtonHoverBg : tokens.cardBg) : lightFill,
        );
        for (final label in ['文件传输', '观看模式', '端口映射', '远程开机']) {
          await tester.tap(find.text(label));
        }
        await tester.pumpAndSettle();
        expect(copied, isFalse);
        await tester.tap(find.text('复制设备地址'));
        await tester.pumpAndSettle();
        expect(copied, isTrue);
        expect(find.byType(MoreToolsDialog), findsNothing);
      },
      variant: platforms,
    );

    testWidgets(
      'Start Assist preserves platform layout and connects by ID ($brightness)',
      (tester) async {
        final mac = defaultTargetPlatform == TargetPlatform.macOS;
        final mobile = defaultTargetPlatform == TargetPlatform.android;
        String? partner;
        await _pump(
          tester,
          brightness,
          Size(mobile ? 360 : 760, 720),
          ProviderScope(
            overrides: [
              farlinkControllerProvider.overrideWith(
                (_) => _AssistController(),
              ),
            ],
            child: RemoteAssistPage(
              onConnectPartner: (id) => partner = id,
              onOpenSecuritySettings: () {},
            ),
          ),
        );
        expect(find.text('本设备'), mobile ? findsNothing : findsOneWidget);
        expect(
          _fill(tester, '远控伙伴设备'),
          mac && !dark ? const Color(0xFFF9F9F9) : tokens.cardBg,
        );
        final input = find.byType(ShadInput);
        final connect = find.text('连接');
        if (!mobile) {
          expect(tester.getSize(input).width, 260);
          expect(find.text('IP 直连'), findsNothing);
          expect(find.text('伙伴的设备 ID 或 IP 地址'), findsOneWidget);
        }
        if (mac) {
          final id = find.text('本设备 ID');
          final password = find.text('访问密码');
          expect(tester.getRect(id).top, tester.getRect(password).top);
          tester.view.physicalSize = const Size(360, 720);
          await tester.pump();
          expect(
            tester.getRect(password).top,
            greaterThan(tester.getRect(id).bottom),
          );
          expect(
            tester.getRect(connect).top,
            greaterThan(tester.getRect(input).bottom),
          );
        } else {
          expect(
            tester.getRect(input).right,
            lessThan(tester.getRect(connect).left),
          );
        }
        await tester.enterText(find.byType(EditableText), '987 654 321');
        await tester.pumpAndSettle();
        await tester.tap(connect);
        expect(partner, '987654321');
      },
      variant: platforms,
    );
  }

  testWidgets(
    'Android file transfer opens the mobile page without the desktop toolbar',
    (tester) async {
      final controller = FarlinkController(
        autoStartCore: false,
        mobilePlatformForTesting: 'android',
      );
      addTearDown(controller.dispose);
      await _pump(
        tester,
        Brightness.light,
        const Size(360, 720),
        const Text('Home'),
      );
      showFileTransferDialog(
        tester.element(find.text('Home')),
        controller: controller,
        session: const RemoteSessionState(
          remoteId: 'peer',
          displayName: 'Peer',
          status: 'connected',
        ),
      );
      await tester.pumpAndSettle();
      expect(find.text('文件传输 · Peer'), findsOneWidget);
      expect(find.text('发送文件到此目录'), findsOneWidget);
      expect(find.text('记住传输路径'), findsNothing);
    },
    variant: TargetPlatformVariant.only(TargetPlatform.android),
  );
}
