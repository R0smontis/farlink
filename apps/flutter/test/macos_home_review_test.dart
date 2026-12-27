import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/main.dart';
import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/dialogs/macos_device_info_dialog.dart';
import 'package:farlink_app/ui/split_home/all_devices_page.dart';
import 'package:farlink_app/ui/split_home/device_home_page.dart';
import 'package:farlink_app/ui/split_home/split_home_sidebar.dart';
import 'package:farlink_app/ui/split_home/workspace_header.dart';
import 'package:farlink_app/ui/widgets/home_icon.dart';
import 'package:flutter/foundation.dart';
import 'package:flutter/gestures.dart' show PointerDeviceKind;
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart' show ShadApp;

class _ReviewController extends FarlinkController {
  _ReviewController(FarlinkThemeMode mode) : super(autoStartCore: false) {
    state = FarlinkAppState(
      themeMode: mode,
      selectedDeviceId: 'pc',
      snapshot: CoreSnapshot(
        coreLoaded: true,
        local: LocalDeviceState(
          deviceId: 'self',
          platform: defaultTargetPlatform.name.toLowerCase(),
        ),
        devices: const [
          DeviceEntry(
            id: 'pc',
            displayName: 'Workstation',
            platform: 'windows',
            online: true,
            presenceKnown: true,
            thumbnailPath: 'assets/app_icon.png',
            deviceInfoJson:
                '{"os_version":"Windows 11","cpu":"CPU model",'
                '"memory_gb":48,"gpu":"GPU A | USB virtual display | GPU B"}',
          ),
          DeviceEntry(id: 'phone', displayName: 'Phone', platform: 'ios'),
        ],
      ),
      quickLaunchByDevice: {
        'pc': [
          for (var i = 0; i < 5; i++)
            QuickLaunchItem(id: 'app-$i', title: 'App $i', command: ''),
        ],
      },
    );
  }
}

Future<void> _open(
  WidgetTester tester, [
  FarlinkThemeMode mode = FarlinkThemeMode.light,
]) async {
  addTearDown(tester.view.reset);
  tester.view.devicePixelRatio = 2;
  tester.view.physicalSize = const Size(1840, 1360);
  await tester.pumpWidget(
    ProviderScope(
      overrides: [
        farlinkControllerProvider.overrideWith((_) => _ReviewController(mode)),
      ],
      child: const FarlinkApp(),
    ),
  );
  await tester.pumpAndSettle();
}

Finder _inside(Type region, Finder target) =>
    find.descendant(of: find.byType(region), matching: target);

Finder _title(String text) => _inside(WorkspaceHeader, find.text(text));
Finder _app(int i) => find.byKey(ValueKey('app-$i'));
Finder _previewPart(Type type) => _inside(
  DeviceHomePage,
  find.ancestor(of: find.text('进入桌面'), matching: find.byType(type)),
);

Future<void> _tap(WidgetTester tester, Finder target) async {
  await tester.tap(target);
  await tester.pumpAndSettle();
}

void main() {
  const mac = TargetPlatformVariant({TargetPlatform.macOS});
  const desktops = TargetPlatformVariant({TargetPlatform.macOS, TargetPlatform.windows});

  testWidgets(
    'Assist routes default ports, full-width punctuation and device IDs through authentication',
    (tester) async {
      await _open(tester);
      await _tap(tester, _inside(SplitHomeSidebar, find.text('开始协助')));
      expect(find.text('IP 直连'), findsNothing);
      for (final (input, endpoint) in [
        ('192.0.2.8', '192.0.2.8:52888'),
        ('192.0.2.8：50000', '192.0.2.8:50000'),
        ('[2001:db8::1]:99', '[2001:db8::1]:99'),
        ('123 456 789', '123456789'),
      ]) {
        await tester.enterText(find.byType(EditableText), input);
        await tester.pump();
        if (input.contains('：')) {
          await tester.testTextInput.receiveAction(TextInputAction.done);
          await tester.pumpAndSettle();
        } else {
          await _tap(tester, find.text('连接'));
        }
        expect(find.text('连接到 $endpoint'), findsOneWidget);
        expect(find.text('仅观看模式'), findsOneWidget);
        await _tap(tester, find.text('取消'));
      }
    },
    variant: const TargetPlatformVariant({
      TargetPlatform.windows, TargetPlatform.macOS, TargetPlatform.linux,
    }),
  );

  testWidgets('Tool order is staged until done, and updates the Mac toolbar', (
    tester,
  ) async {
    await _open(tester);
    final tools = find.byWidgetPredicate(
      (w) => w is HomeIcon && w.glyph == HomeGlyph.tools,
    );
    await _tap(tester, tools.first);
    await _tap(tester, find.text('调整顺序'));
    await _tap(tester, find.bySemanticsLabel('上移端口映射'));
    await _tap(tester, find.text('取消'));
    await _tap(tester, find.text('关闭'));
    expect(_inside(DeviceHomePage, find.text('文件传输')), findsOneWidget);
    await _tap(tester, tools.first);
    await _tap(tester, find.text('调整顺序'));
    await _tap(tester, find.bySemanticsLabel('上移端口映射'));
    await _tap(tester, find.text('完成'));
    await _tap(tester, find.text('关闭'));
    expect(_inside(DeviceHomePage, find.text('文件传输')), findsNothing);
    expect(_inside(DeviceHomePage, find.text('端口映射')), findsOneWidget);
  }, variant: mac);

  for (final mode in [FarlinkThemeMode.light, FarlinkThemeMode.dark]) {
    testWidgets('sidebar and workspace titles in ${mode.name} mode', (
      tester,
    ) async {
      await _open(tester, mode);
      final dark = mode == FarlinkThemeMode.dark;
      final tokens = dark ? FarlinkTokens.dark : FarlinkTokens.light;
      expect(tester.getSize(find.byType(SplitHomeSidebar)).width, 240);
      expect(tester.getSize(find.byType(WorkspaceHeader)).height, 52);
      final device = tester.widget<Text>(_title('Workstation'));
      expect(device.style?.fontSize, 15);
      expect(device.style?.color, tokens.textPrimary);
      expect(device.maxLines, 1);
      expect(device.overflow, TextOverflow.ellipsis);
      expect(_title('在线'), findsOneWidget);
      expect(
        tester.widget<Text>(find.text('快速启动')).style?.color,
        tokens.textPrimary,
      );

      await _tap(tester, _inside(SplitHomeSidebar, find.text('全部设备')));
      final title = tester.widget<Text>(_title('全部设备'));
      expect(title.style?.fontSize, 15);
      expect(title.style?.color, tokens.textPrimary);
      final group = tester.widget<Text>(
        _inside(AllDevicesPage, find.text('电脑')),
      );
      expect(
        group.style?.color,
        dark ? tokens.textPrimary : const Color(0xFF1A1A1A),
      );
    }, variant: mac);
  }

  testWidgets(
    'Desktop zooms and blurs only the wallpaper, moving label and arrow apart and back',
    (tester) async {
      await _open(tester);
      final label = find.text('进入桌面');
      final arrow = find.byWidgetPredicate(
        (w) => w is HomeIcon && w.glyph == HomeGlyph.enterDesktop,
      );
      final preview = find
          .ancestor(of: label, matching: find.byType(Stack))
          .first;
      final blur = find.descendant(
        of: preview,
        matching: find.byType(ImageFiltered),
      );
      final image = find.descendant(of: blur, matching: find.byType(Image));
      final before = tester.getCenter(label),
          arrowBefore = tester.getCenter(arrow);
      final width = tester.getRect(image).width;
      expect(tester.widget<ImageFiltered>(blur).enabled, false);
      final mouse = TestPointer(5, PointerDeviceKind.mouse);
      Future<void> move(Offset point) async {
        await tester.sendEventToBinding(mouse.hover(point));
        await tester.pump();
      }

      await move(tester.getCenter(preview));
      expect(tester.binding.mouseTracker.debugDeviceActiveCursor(mouse.device),
          SystemMouseCursors.basic);
      await tester.pump(const Duration(milliseconds: 70));
      expect(
        tester.getCenter(label).dy,
        inExclusiveRange(before.dy - 10, before.dy),
      );
      await tester.pumpAndSettle();
      expect(tester.widget<ImageFiltered>(blur).enabled, true);
      expect(tester.getRect(image).width, closeTo(width * 1.045, .01));
      expect(find.descendant(of: blur, matching: label), findsNothing);
      expect(tester.getCenter(label) - before, const Offset(-5, -10));
      expect(tester.getCenter(arrow) - arrowBefore, const Offset(5, -10));
      expect(
        find.descendant(of: preview, matching: find.text('pc')),
        findsNothing,
      );
      await move(tester.getCenter(_inside(SplitHomeSidebar, find.text('Workstation'))));
      await tester.pumpAndSettle();
      expect(tester.getCenter(label), before);
      expect(tester.getCenter(arrow), arrowBefore);
      expect(tester.widget<ImageFiltered>(blur).enabled, false);
      await tester.pumpWidget(const SizedBox());
    },
    variant: desktops,
  );

  testWidgets('desktop preview and toolbar share a centered card', (
    tester,
  ) async {
    await _open(tester);
    final preview = tester.getRect(_previewPart(Stack));
    final card = tester.getRect(_previewPart(ClipRRect));
    expect(preview.size, const Size(600, 240));
    expect(preview.center.dx, tester.getCenter(find.byType(DeviceHomePage)).dx);
    expect(card.bottom - preview.bottom, 52);
    expect(
      tester.getCenter(find.text('文件传输')).dy,
      inExclusiveRange(preview.bottom, card.bottom),
    );
  }, variant: mac);

  testWidgets('Desktop toolbar tracks hover, press, exit and cancel on the first frame', (tester) async {
    addTearDown(tester.view.reset);
    tester.view.devicePixelRatio = 2;
    tester.view.physicalSize = const Size(1840, 1360);
    var opens = 0;
    await tester.pumpWidget(
      ProviderScope(
        overrides: [
          farlinkControllerProvider.overrideWith((_) => _ReviewController(FarlinkThemeMode.light)),
        ],
        child: ShadApp(
          theme: buildFarlinkTheme(Brightness.light),
          home: DeviceHomePage(
            device: const DeviceEntry(id: 'pc', displayName: 'Workstation', online: true),
            onEnterDesktop: () {},
            onWatchMode: () {},
            onFileTransfer: () => opens++,
            onPortForward: () {},
            onOpenMoreTools: () {},
            onAddQuickLaunch: () {},
          ),
        ),
      ),
    );
    await tester.pumpAndSettle();
    final win = defaultTargetPlatform == TargetPlatform.windows;
    final prefix = win ? 'windows' : 'mac';
    final files = find.byKey(ValueKey('$prefix-tool-fileTransfer'));
    final disabled = find.byKey(ValueKey('$prefix-tool-shutdown'));
    final center = tester.getCenter(files);
    final text = find.descendant(of: files, matching: find.text('文件传输'));
    final icon = find.descendant(of: files, matching: find.byType(HomeIcon));
    expect(tester.getCenter(icon).dy, tester.getCenter(text).dy);
    expect(tester.getRect(text).left - tester.getRect(icon).right, 8);
    expect(tester.widget<Text>(text).style?.fontSize, win ? 14 : 15);
    Color? face(Finder button) {
      final decoration = tester.widget<Container>(button).decoration as BoxDecoration;
      return (decoration.gradient as LinearGradient?)?.colors.first;
    }
    const over = Color(0xFFE9E8E8);
    const pressed = Color(0xFFE1E0E0);
    final mouse = await tester.createGesture(kind: PointerDeviceKind.mouse);
    await mouse.addPointer();
    addTearDown(mouse.removePointer);
    expect(face(files), isNull);
    await mouse.moveTo(center);
    await tester.pump();
    expect(face(files), over);
    await mouse.down(center);
    await tester.pump();
    expect(face(files), pressed);
    await mouse.up();
    await tester.pump();
    expect(face(files), over);
    expect(opens, 1);
    await mouse.down(center);
    await mouse.moveTo(tester.getCenter(disabled));
    await tester.pump();
    expect(face(files), isNull);
    await mouse.up();
    await mouse.down(tester.getCenter(disabled));
    await tester.pump();
    expect(face(disabled), isNull);
    await mouse.up();
    await mouse.moveTo(center);
    await mouse.down(center);
    await mouse.cancel();
    await tester.pump();
    expect(face(files), isNot(pressed));
    expect(opens, 1);
    await tester.pumpWidget(const SizedBox());
  }, variant: desktops);

  testWidgets('five launch tiles span the row at regular and uneven widths', (
    tester,
  ) async {
    await _open(tester);
    final icon = find.descendant(of: _app(0), matching: find.byType(HomeIcon));
    expect(tester.getSize(icon), const Size.square(64));
    // At 2x, an odd physical width also exercises fractional logical pixels.
    for (final width in [1840.0, 1874.0, 1827.0]) {
      tester.view.physicalSize = Size(width, 1360);
      await tester.pumpAndSettle();
      final bounds = tester.getRect(_previewPart(ClipRRect));
      final first = tester.getRect(_app(0));
      expect(first.width, 84);
      for (var i = 0; i < 5; i++) {
        final tile = tester.getRect(_app(i));
        expect(
          tile.top,
          closeTo(first.top, 0.01),
          reason: 'tile $i at $width px',
        );
        expect(
          tile.left,
          closeTo(bounds.left + i * (bounds.width - first.width) / 4, 0.01),
        );
      }
      final add = tester.getCenter(find.text('添加'));
      expect(add.dy, greaterThan(first.bottom));
      expect(add.dx, closeTo(first.center.dx, 0.01));
    }
  }, variant: mac);

  testWidgets(
    'Desktop launch icons and captions zoom together without moving the grid',
    (tester) async {
      await _open(tester);
      final pointer = await tester.createGesture(kind: PointerDeviceKind.mouse);
      await pointer.addPointer();
      addTearDown(pointer.removePointer);
      Finder icons(HomeGlyph glyph) => _inside(
        DeviceHomePage,
        find.byWidgetPredicate((w) => w is HomeIcon && w.glyph == glyph),
      );
      final appIcon = icons(HomeGlyph.defaultApp).first;
      final plus = icons(HomeGlyph.addApp);
      final grid = [for (var i = 0; i < 5; i++) tester.getRect(_app(i))];
      for (final (icon, label) in [
        (appIcon, find.text('App 0')),
        (plus, find.text('添加')),
      ]) {
        final initial = tester.getRect(icon);
        final caption = tester.getRect(label);
        final tint = tester.widget<HomeIcon>(icon).color;
        await pointer.moveTo(initial.center);
        await tester.pump();
        await tester.pump(const Duration(milliseconds: 55));
        expect(
          tester.getRect(icon).width / initial.width,
          inExclusiveRange(1, 1.08),
        );
        await tester.pumpAndSettle();
        expect(tester.getRect(icon).width, closeTo(initial.width * 1.08, .01));
        expect(tester.getRect(label).width, closeTo(caption.width * 1.08, .01));
        expect(tester.getCenter(icon).dy - initial.center.dy, closeTo(-1.85, .2));
        expect(tester.getCenter(label).dy - caption.center.dy, closeTo(2, .2));
        expect(tester.widget<HomeIcon>(icon).color, tint);
        for (var i = 0; i < 5; i++) {
          expect(tester.getRect(_app(i)), grid[i]);
        }
        await pointer.moveTo(const Offset(5, 5));
        await tester.pumpAndSettle();
        expect(tester.getRect(icon), initial);
        expect(tester.getRect(label), caption);
      }
      await _tap(tester, find.text('应用管理'));
      expect(plus, findsNothing);
      final edit = tester.getRect(appIcon);
      await pointer.moveTo(edit.center);
      await tester.pumpAndSettle();
      expect(tester.getRect(appIcon), edit);
      expect(icons(HomeGlyph.removeApp), findsNWidgets(5));
      await tester.pumpWidget(const SizedBox());
    },
    variant: desktops,
  );

  testWidgets(
    'Desktop launch tiles stay still when the system disables animations',
    (tester) async {
      final dispatcher = tester.binding.platformDispatcher;
      dispatcher.accessibilityFeaturesTestValue =
          const FakeAccessibilityFeatures(disableAnimations: true);
      addTearDown(dispatcher.clearAccessibilityFeaturesTestValue);
      await _open(tester);
      final pointer = await tester.createGesture(kind: PointerDeviceKind.mouse);
      await pointer.addPointer();
      addTearDown(pointer.removePointer);
      for (final label in [find.text('App 0'), find.text('添加')]) {
        final initial = tester.getRect(label);
        await pointer.moveTo(initial.center);
        await tester.pumpAndSettle();
        expect(tester.getRect(label), initial);
      }
      await tester.pumpWidget(const SizedBox());
    },
    variant: desktops,
  );

  testWidgets('All Devices groups collapse and reopen independently', (
    tester,
  ) async {
    await _open(tester);
    await _tap(tester, _inside(SplitHomeSidebar, find.text('全部设备')));
    Finder row(String name) => _inside(AllDevicesPage, find.text(name));
    final local = tester.getRect(find.widgetWithText(AllDevicesCardRow, '本机'));
    final pc = tester.getRect(
      find.widgetWithText(AllDevicesCardRow, 'Workstation'),
    );
    expect(local.size, const Size(600, 56));
    expect(pc.top - local.bottom, 8);
    await _tap(tester, row('电脑'));
    expect(row('本机'), findsNothing);
    expect(row('Workstation'), findsNothing);
    expect(row('Phone'), findsOneWidget);
    await _tap(tester, row('手机/平板'));
    expect(find.byType(AllDevicesCardRow), findsNothing);
    await _tap(tester, row('电脑'));
    expect(row('Workstation'), findsOneWidget);
    expect(row('Phone'), findsNothing);
    await _tap(tester, row('手机/平板'));
    expect(row('Phone'), findsOneWidget);
    expect(find.byType(AllDevicesCardRow), findsNWidgets(3));
  }, variant: mac);

  testWidgets(
    'Local details are read-only and remote details preserve actions',
    (tester) async {
      await _open(tester, FarlinkThemeMode.dark);
      await _tap(tester, _inside(SplitHomeSidebar, find.text('全部设备')));
      final details = find.byKey(const ValueKey('device-info-button'));
      await _tap(tester, details.first);
      expect(find.byType(MacDeviceInfoDialog), findsOneWidget);
      expect(find.text('修改备注'), findsNothing);
      expect(find.text('删除设备'), findsNothing);
      await _tap(tester, find.text('完成'));
      await _tap(tester, details.at(1));
      expect(find.text('CPU model'), findsOneWidget);
      expect(find.text('48 GB'), findsOneWidget);
      expect(find.textContaining('USB virtual display'), findsOneWidget);
      expect(find.text('删除设备').hitTestable(), findsOneWidget);
      await _tap(tester, find.text('修改备注'));
      final editable = tester.widget<EditableText>(find.byType(EditableText));
      expect(
        editable.controller.selection.textInside(editable.controller.text),
        'Workstation',
      );
      await tester.enterText(find.byType(EditableText), '新名称');
      await tester.pump();
      expect(find.textContaining('个字符'), findsNothing);
      await _tap(tester, find.text('取消'));
      expect(_inside(AllDevicesPage, find.text('Workstation')), findsOneWidget);
      await _tap(tester, details.last);
      expect(find.text('处理器'), findsNothing);
      expect(find.text('设备 ID'), findsOneWidget);
      await _tap(tester, find.text('完成'));
    },
    variant: mac,
  );

  testWidgets(
    'Favorites can filter by identifier and toggle the chosen device',
    (tester) async {
      await _open(tester);
      await _tap(tester, _inside(SplitHomeSidebar, find.text('收藏设备')));
      await _tap(tester, find.text('添加收藏设备'));
      await tester.enterText(find.byType(EditableText), 'unknown');
      await tester.pumpAndSettle();
      expect(find.text('未找到匹配的设备'), findsOneWidget);
      await tester.enterText(find.byType(EditableText), 'PC');
      await tester.pumpAndSettle();
      await _tap(tester, find.text('收藏'));
      expect(
        find.widgetWithText(AllDevicesCardRow, 'Workstation'),
        findsOneWidget,
      );
      await _tap(tester, find.text('添加收藏设备'));
      await _tap(tester, find.text('取消收藏'));
      expect(find.text('暂无收藏'), findsOneWidget);
    },
    variant: mac,
  );

  testWidgets('Linux retains its desktop layout', (tester) async {
    await _open(tester);
    expect(tester.getSize(find.byType(SplitHomeSidebar)).width, 224);
    expect(tester.getSize(find.byType(WorkspaceHeader)).height, 54);
    expect(tester.widget<Text>(_title('Workstation')).style?.fontSize, 16);
    expect(tester.getSize(_previewPart(Stack)), const Size(620, 268));
    expect(tester.getSize(_app(0)).width, 104);
    expect(tester.getCenter(_app(1)).dx - tester.getCenter(_app(0)).dx, 126);
    await _tap(tester, _inside(SplitHomeSidebar, find.text('全部设备')));
    expect(
      tester.getSize(find.widgetWithText(AllDevicesCardRow, '本机')),
      const Size(620, 62),
    );
  }, variant: const TargetPlatformVariant({TargetPlatform.linux}));

  testWidgets('Windows keeps the caption, page title and device grid aligned', (
    tester,
  ) async {
    await _open(tester);
    expect(tester.getSize(find.byType(SplitHomeSidebar)).width, 240);
    expect(
      tester.getSize(find.byKey(const ValueKey('windows-caption'))).height,
      48,
    );
    expect(tester.getSize(find.byType(WorkspaceHeader)).height, 124);
    expect(tester.widget<Text>(_title('Workstation')).style?.fontSize, 24);
    expect(
      tester.getRect(find.byKey(const ValueKey('windows-desktop-preview'))),
      const Rect.fromLTWH(280, 124, 600, 240),
    );
    expect(tester.getSize(_app(0)).width, 88);
    expect(tester.getCenter(_app(1)).dx - tester.getCenter(_app(0)).dx, 128);
    await _tap(tester, _inside(SplitHomeSidebar, find.text('全部设备')));
    final local = find.widgetWithText(AllDevicesCardRow, '本机');
    expect(tester.getSize(local), const Size(600, 56));
    expect(tester.getTopLeft(local).dx, 280);
    await _tap(tester, find.text('如何添加设备'));
    expect(find.text('收起说明'), findsOneWidget);
    await _tap(tester, find.bySemanticsLabel('关闭添加设备提示'));
    expect(find.text('添加你的其他设备'), findsNothing);
    await _tap(tester, _inside(SplitHomeSidebar, find.text('收藏设备')));
    expect(find.text('添加收藏设备'), findsOneWidget);
    expect(_title('添加收藏设备'), findsOneWidget);
    expect(find.text('暂无收藏'), findsOneWidget);
  }, variant: const TargetPlatformVariant({TargetPlatform.windows}));

  testWidgets('Windows minimum window keeps controls in view in dark mode', (
    tester,
  ) async {
    await _open(tester, FarlinkThemeMode.dark);
    tester.view.physicalSize = const Size(1560, 1120);
    await tester.pumpAndSettle();
    for (final text in ['进入桌面', '文件传输', '关机', '快速启动']) {
      expect(find.text(text).hitTestable(), findsOneWidget);
    }
    await _tap(tester, _inside(SplitHomeSidebar, find.text('收藏设备')));
    expect(find.text('添加收藏设备').hitTestable(), findsOneWidget);
    await _tap(tester, _inside(SplitHomeSidebar, find.text('全部设备')));
    expect(find.text('如何添加设备').hitTestable(), findsOneWidget);
    expect(tester.takeException(), isNull);
  }, variant: const TargetPlatformVariant({TargetPlatform.windows}));
}
