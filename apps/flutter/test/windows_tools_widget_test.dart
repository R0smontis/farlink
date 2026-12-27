import 'dart:io';

import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/main.dart';
import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/dialogs/more_tools_dialog.dart';
import 'package:farlink_app/ui/split_home/device_home_page.dart';
import 'package:farlink_app/ui/split_home/device_tools.dart';
import 'package:farlink_app/ui/widgets/home_icon.dart';
import 'package:flutter/gestures.dart' show PointerDeviceKind;
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

const _online = DeviceEntry(
  id: 'pc',
  displayName: 'Online PC',
  online: true,
  presenceKnown: true,
);
const _offline = DeviceEntry(
  id: 'sleep',
  displayName: 'Offline PC',
  presenceKnown: true,
  wakeMac: '02:00:00:00:00:01',
);

class _ToolsController extends FarlinkController {
  _ToolsController({File? prefs})
    : super(
        autoStartCore: false,
        persistLocalUiPrefs: prefs != null,
        localUiPrefsForTesting: prefs,
      ) {
    state = const FarlinkAppState(
      selectedDeviceId: 'pc',
      snapshot: CoreSnapshot(
        coreLoaded: true,
        local: LocalDeviceState(deviceId: 'self', platform: 'windows'),
        devices: [_online, _offline],
      ),
    );
  }
}

void _size(WidgetTester tester, [Size size = const Size(920, 680)]) {
  addTearDown(tester.view.reset);
  tester.view.devicePixelRatio = 1;
  tester.view.physicalSize = size;
}

Future<void> _tap(WidgetTester tester, Finder target) async {
  await tester.tap(target);
  await tester.pumpAndSettle();
}

Finder _row(DeviceTool tool) => find.byKey(ValueKey(tool));
Finder _button(String label) => find.widgetWithText(ShadButton, label);
Finder _glyph(HomeGlyph glyph) =>
    find.byWidgetPredicate((w) => w is HomeIcon && w.glyph == glyph);

Future<void> _drag(WidgetTester tester, DeviceTool tool, double dy) async {
  final handle = find.descendant(
    of: _row(tool),
    matching: find.byType(ReorderableDragStartListener),
  );
  final mouse = await tester.startGesture(
    tester.getCenter(handle),
    kind: PointerDeviceKind.mouse,
  );
  for (var i = 0; i < 5; i++) {
    await mouse.moveBy(Offset(0, dy / 5));
    await tester.pump(const Duration(milliseconds: 50));
  }
  await mouse.up();
  await tester.pumpAndSettle();
}

Future<void> _openDialog(
  WidgetTester tester, {
  DeviceEntry device = _online,
  Brightness brightness = Brightness.light,
  bool? online,
  bool powerSupported = true,
  bool? canWake,
  ValueChanged<List<DeviceTool>>? onSave,
  ValueChanged<DeviceTool>? onAction,
}) async {
  await tester.pumpWidget(
    ShadApp(
      theme: buildFarlinkTheme(brightness),
      home: Builder(
        builder: (context) => Center(
          child: ShadButton(
            onPressed: () => showShadDialog<void>(
              context: context,
              builder: (_) => MoreToolsDialog(
                device: device,
                online: online,
                canWakeOverride: canWake,
                powerSupported: powerSupported,
                onSaveOrder: onSave,
                onShutdown: () => onAction?.call(DeviceTool.shutdown),
                onReboot: () => onAction?.call(DeviceTool.reboot),
                onWatchMode: () => onAction?.call(DeviceTool.watch),
                onFileTransfer: () => onAction?.call(DeviceTool.files),
                onPortForward: () => onAction?.call(DeviceTool.ports),
                onWake: () => onAction?.call(DeviceTool.wake),
                onCopyEndpoint: () => onAction?.call(DeviceTool.copy),
              ),
            ),
            child: const Text('Open'),
          ),
        ),
      ),
    ),
  );
  await _tap(tester, find.text('Open'));
}

void main() {
  const windows = TargetPlatformVariant({TargetPlatform.windows});

  test('desktop restarts preserve both orders and restore missing tools', () {
    final dir = Directory.systemTemp.createTempSync('farlink-tool-prefs');
    addTearDown(() => dir.deleteSync(recursive: true));
    final prefs = File('${dir.path}/ui.json');
    final first = _ToolsController(prefs: prefs);
    first.saveWindowsToolOrder(true, 'files,unknown,ports,files');
    first.saveWindowsToolOrder(false, 'copy,wake');
    first.dispose();
    final second = _ToolsController(prefs: prefs);
    addTearDown(second.dispose);
    final online = DeviceTool.restore(true, second.windowsToolOrder(true));
    final offline = DeviceTool.restore(false, second.windowsToolOrder(false));
    expect(online.take(2), [DeviceTool.files, DeviceTool.ports]);
    expect(offline.take(2), [DeviceTool.copy, DeviceTool.wake]);
    for (final order in [online, offline]) {
      expect(order, unorderedEquals(DeviceTool.values));
    }
  });

  testWidgets('920x680 dialog geometry and editing controls', (tester) async {
    _size(tester);
    final calls = <DeviceTool>[];
    await _openDialog(
      tester,
      onSave: (_) => fail('unchanged'),
      onAction: calls.add,
    );
    final list = find.byType(ReorderableList);
    expect(tester.getRect(list), const Rect.fromLTWH(212, 112, 496, 448));
    final dialog = tester.widget<ShadDialog>(find.byType(ShadDialog));
    expect(dialog.backgroundColor, const Color(0xFFFFFFFF));
    expect(dialog.radius, BorderRadius.circular(8));
    final title = find.text('更多工具');
    expect(tester.getTopLeft(title).dx, 236);
    expect(tester.widget<Text>(title).style?.fontSize, 18);
    expect(
      tester.getRect(_button('调整顺序')),
      const Rect.fromLTWH(604, 62, 80, 28),
    );
    expect(
      tester.getRect(_button('关闭')),
      const Rect.fromLTWH(464, 584, 220, 32),
    );
    expect(_glyph(HomeGlyph.right), findsNWidgets(7));
    for (final (index, tool) in DeviceTool.values.indexed) {
      final y = 128.0 + index * 60;
      final label = find.text(tool.label);
      expect(tester.getTopLeft(_row(tool)), Offset(236, y));
      expect(tester.getTopLeft(label).dx, 296);
      expect(tester.widget<Text>(label).style?.fontSize, 14);
      expect(
        tester.getRect(_glyph(tool.listIcon ?? tool.icon)),
        Rect.fromLTWH(256, y + 17, 22, 22),
      );
      if (tool != DeviceTool.wake) {
        final button = _button(tool.label);
        expect(tester.getSize(button), const Size(448, 56));
        expect(
          tester.widget<ShadButton>(button).backgroundColor,
          index < 4 ? FarlinkTokens.light.sidebarBg : const Color(0xFFFFFFFF),
        );
      }
    }

    await _tap(tester, find.text('调整顺序'));
    expect(find.text('调整顺序'), findsNothing);
    expect(find.byType(ReorderableDragStartListener), findsNWidgets(7));
    expect(tester.getTopLeft(find.text('关机')).dx, 340);
    expect(tester.getTopLeft(_glyph(HomeGlyph.shutdown)).dx, 300);
    expect(
      tester.getRect(_button('保存')),
      const Rect.fromLTWH(236, 584, 220, 32),
    );
    expect(
      tester.getRect(_button('取消')),
      const Rect.fromLTWH(464, 584, 220, 32),
    );
    expect(tester.widget<ShadButton>(_button('保存')).enabled, isFalse);
    await tester.tapAt(tester.getCenter(_button('保存')));
    await tester.pumpAndSettle();
    await _tap(tester, find.text('关机'));
    expect(calls, isEmpty);
    await _drag(tester, DeviceTool.wake, -65);
    expect(tester.widget<ShadButton>(_button('保存')).enabled, isTrue);
    await _drag(tester, DeviceTool.wake, 65);
    expect(tester.widget<ShadButton>(_button('保存')).enabled, isFalse);
    await _tap(tester, find.text('取消'));
    await _tap(tester, find.text('关机'));
    expect(calls, [DeviceTool.shutdown]);
    expect(find.byType(MoreToolsDialog), findsNothing);
  }, variant: windows);

  testWidgets(
    'drag, cancel, save and reopen keep online and offline toolbars separate',
    (tester) async {
      _size(tester);
      final directory = Directory.systemTemp.createTempSync('farlink-tools');
      addTearDown(() => directory.deleteSync(recursive: true));
      final prefs = File('${directory.path}/ui.json');
      final ctrl = _ToolsController(prefs: prefs);
      await tester.pumpWidget(
        ProviderScope(
          overrides: [farlinkControllerProvider.overrideWith((_) => ctrl)],
          child: const FarlinkApp(),
        ),
      );
      await tester.pumpAndSettle();
      void checkToolbar(List<DeviceTool> tools) {
        final labels = tester
            .widgetList<Text>(
              find.descendant(
                of: find.byType(DeviceHomePage),
                matching: find.byType(Text),
              ),
            )
            .map((w) => w.data)
            .where(DeviceTool.values.map((t) => t.label).contains);
        expect(labels, tools.take(4).map((t) => t.label));
      }

      Future<void> movePorts() async {
        await _tap(tester, _glyph(HomeGlyph.tools));
        await _tap(tester, find.text('调整顺序'));
        await _drag(tester, DeviceTool.ports, -65);
        expect(tester.getTopLeft(_row(DeviceTool.ports)).dy, 308);
      }

      checkToolbar(DeviceTool.values);
      await movePorts();
      await _tap(tester, find.text('取消'));
      expect(tester.getTopLeft(_row(DeviceTool.ports)).dy, 368);
      expect(ctrl.windowsToolOrder(true), isNull);
      await _tap(tester, find.text('关闭'));
      checkToolbar(DeviceTool.values);
      await movePorts();
      await _tap(tester, find.text('保存'));
      final restart = _ToolsController(prefs: prefs);
      addTearDown(restart.dispose);
      expect(
        restart.windowsToolOrder(true),
        startsWith('shutdown,reboot,watch,ports,'),
      );
      expect(restart.windowsToolOrder(false), isNull);
      checkToolbar([
        DeviceTool.shutdown,
        DeviceTool.reboot,
        DeviceTool.watch,
        DeviceTool.ports,
      ]);
      await _tap(tester, find.text('关闭'));
      ctrl.selectDevice('sleep');
      await tester.pumpAndSettle();
      checkToolbar(DeviceTool.offline);
      await _tap(tester, _glyph(HomeGlyph.tools));
      expect(tester.getTopLeft(_row(DeviceTool.wake)).dy, 128);
      await _tap(tester, find.text('关闭'));
      ctrl.selectDevice('pc');
      await tester.pumpAndSettle();
      await _tap(tester, _glyph(HomeGlyph.tools));
      expect(tester.getTopLeft(_row(DeviceTool.ports)).dy, 308);
    },
    variant: windows,
  );

  testWidgets('session status and permissions gate actions independently', (
    tester,
  ) async {
    _size(tester);
    final calls = <DeviceTool>[];
    await _openDialog(
      tester,
      device: _offline,
      online: true,
      powerSupported: false,
      canWake: false,
      onAction: calls.add,
    );
    expect(find.text('调整顺序'), findsNothing);
    for (final label in ['关机', '重启', '远程开机']) {
      await _tap(tester, find.text(label));
    }
    expect(calls, isEmpty);
    await _tap(tester, find.text('文件传输'));
    expect(calls, [DeviceTool.files]);
    expect(find.byType(MoreToolsDialog), findsNothing);
  }, variant: windows);

  testWidgets(
    'unknown LAN presence permits tools but an empty endpoint cannot be copied',
    (tester) async {
      _size(tester);
      final calls = <DeviceTool>[];
      await _openDialog(
        tester,
        device: const DeviceEntry(
          id: 'lan',
          displayName: 'Local PC',
          lan: true,
        ),
        onAction: calls.add,
      );
      await _tap(tester, find.text('复制设备地址'));
      expect(calls, isEmpty);
      await _tap(tester, find.text('端口映射'));
      expect(calls, [DeviceTool.ports]);
      expect(find.byType(MoreToolsDialog), findsNothing);
    },
    variant: windows,
  );

  testWidgets('short dark dialog scrolls while controls stay visible', (
    tester,
  ) async {
    _size(tester, const Size(320, 360));
    final calls = <DeviceTool>[];
    await _openDialog(
      tester,
      device: _offline,
      brightness: Brightness.dark,
      onSave: (_) {},
      onAction: calls.add,
    );
    expect(
      tester.widget<ShadDialog>(find.byType(ShadDialog)).backgroundColor,
      FarlinkTokens.dark.workspaceBg,
    );
    expect(tester.getSize(_button('远程开机')).height, 48);
    expect(tester.getSize(_button('关闭')), const Size(220, 32));
    await _tap(tester, find.text('文件传输'));
    expect(calls, isEmpty);
    await _tap(tester, find.text('调整顺序'));
    await tester.drag(find.byType(ReorderableList), const Offset(0, -320));
    await tester.pumpAndSettle();
    expect(find.text('重启').hitTestable(), findsOneWidget);
    expect(find.text('更多工具').hitTestable(), findsOneWidget);
    await _tap(tester, find.text('取消'));
    await _tap(tester, find.text('重启'));
    expect(calls, isEmpty);
    await _tap(tester, find.text('复制设备地址'));
    expect(calls, [DeviceTool.copy]);
  }, variant: windows);
}
