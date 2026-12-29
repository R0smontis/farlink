import 'package:fluent_ui/fluent_ui.dart' as fluent;
import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/main.dart';
import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/split_home/workspace_header.dart';
import 'package:farlink_app/ui/widgets/home_icon.dart';
import 'package:flutter/gestures.dart';
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

class _Controller extends FarlinkController {
  _Controller() : super(autoStartCore: false, persistLocalUiPrefs: false) {
    selectDevice('a');
  }

  int refreshes = 0;
  final renames = <(String, String)>[];
  final commands = <String>[];

  void publish({String name = '983', bool signedIn = true, bool busy = false}) {
    state = state.copyWith(
      snapshot: CoreSnapshot(
        coreLoaded: true,
        devices: [DeviceEntry(id: 'a', displayName: name)],
        account: AccountState(
          signedIn: signedIn,
          busy: busy,
          devices: [
            if (signedIn)
              for (final id in ['a', 'b'])
                AccountDeviceEntry(
                  deviceId: id,
                  name: id == 'a' ? name : 'Mac mini',
                  platform: 'windows',
                  publicKey: id,
                  online: false,
                  lastSeen: 0,
                  wakeMac: id == 'a' ? 'aa:bb:cc:dd:ee:ff' : '',
                ),
          ],
        ),
      ),
    );
  }

  @override
  void accountSync() => refreshes++;

  @override
  void renameDevice(String remoteId, String alias) =>
      renames.add((remoteId, alias));

  @override
  void wakeDevice(String wakeMac, {String deviceId = ''}) =>
      commands.add('wake $deviceId $wakeMac');

  @override
  void toggleFavorite(String deviceId) => commands.add('favorite $deviceId');
}

final _windows = TargetPlatformVariant.only(TargetPlatform.windows);
final _menu = find.byKey(const ValueKey('windows-device-menu'));
final _dialog = find.byKey(const ValueKey('windows-rename-dialog'));
final _field = find.byKey(const ValueKey('windows-rename-field'));
Finder _icon(HomeGlyph glyph) =>
    find.byWidgetPredicate((w) => w is HomeIcon && w.glyph == glyph);

Future<_Controller> _pump(
  WidgetTester tester, {
  bool fullApp = false,
  bool dark = false,
  String name = '983',
}) async {
  tester.view.devicePixelRatio = 1;
  tester.view.physicalSize = const Size(1100, 720);
  addTearDown(tester.view.reset);
  final ctrl = _Controller()..publish(name: name);
  if (dark) ctrl.setThemeMode(FarlinkThemeMode.dark);
  await tester.pumpWidget(
    ProviderScope(
      overrides: [farlinkControllerProvider.overrideWith((_) => ctrl)],
      child: fullApp
          ? const FarlinkApp()
          : ShadApp(
              theme: buildFarlinkTheme(
                dark ? Brightness.dark : Brightness.light,
              ),
              home: Align(
                alignment: Alignment.topLeft,
                child: WorkspaceHeader(
                  onOpenAccount: () {},
                  onRenameDevice: (d) => ctrl.commands.add('rename ${d.id}'),
                  onDeleteDevice: (d) => ctrl.commands.add('delete ${d.id}'),
                  onEditPreferences: (d) =>
                      ctrl.commands.add('preferences ${d.id}'),
                ),
              ),
            ),
    ),
  );
  await tester.pumpAndSettle();
  return ctrl;
}

Future<void> _tap(WidgetTester tester, Finder finder) async {
  await tester.tap(finder, kind: PointerDeviceKind.mouse);
  await tester.pumpAndSettle();
}

Future<void> _open(WidgetTester tester) =>
    _tap(tester, _icon(HomeGlyph.titleMore));

Future<void> _rename(WidgetTester tester) async {
  await _open(tester);
  await _tap(tester, find.text('重命名'));
}

void main() {
  testWidgets('Menu follows the button, highlights on hover and dismisses', (
    tester,
  ) async {
    await _pump(tester);
    await _open(tester);
    final more = tester.getCenter(_icon(HomeGlyph.titleMore));
    final menu = tester.getRect(_menu);
    expect(menu.width, 200);
    expect(menu.center.dx, more.dx);
    expect(tester.getSize(_icon(HomeGlyph.titleMore)), const Size.square(32));
    expect(menu.top, more.dy + 16 + 4);
    expect(
      (tester.widget<fluent.FlyoutContent>(_menu).shape
              as RoundedRectangleBorder)
          .borderRadius,
      BorderRadius.circular(8),
    );
    final icon = tester.getRect(_icon(HomeGlyph.rename));
    expect(icon.size, const Size.square(16));
    expect(icon.left - menu.left, 15);
    final label = find.text('重命名');
    expect(tester.getTopLeft(label).dx - menu.left, 44);
    expect(tester.widget<Text>(label).style?.fontSize, 14);
    expect(
      tester.getCenter(label).dy - tester.getCenter(find.text('刷新')).dy,
      32,
    );
    final row = find.byKey(const ValueKey('rename'));
    expect(tester.getSize(row).height, 32);
    final mouse = TestGesture(
      dispatcher: tester.sendEventToBinding,
      kind: PointerDeviceKind.mouse,
      device: 42,
    );
    await mouse.addPointer(location: Offset.zero);
    addTearDown(mouse.removePointer);
    final tile = find.descendant(
      of: row,
      matching: find.byType(fluent.FlyoutListTile),
    );
    expect(tile, findsOneWidget);
    await mouse.moveTo(tester.getCenter(row));
    await tester.pumpAndSettle();
    expect(
      find.descendant(
        of: row,
        matching: find.byWidgetPredicate(
          (w) =>
              w is DecoratedBox &&
              w.decoration is BoxDecoration &&
              ((w.decoration as BoxDecoration).color?.a ?? 0) > 0,
        ),
      ),
      findsWidgets,
    );
    await tester.tapAt(const Offset(10, 600));
    await tester.pumpAndSettle();
    expect(_menu, findsNothing);
    await _open(tester);
    await tester.sendKeyEvent(LogicalKeyboardKey.escape);
    await tester.pumpAndSettle();
    expect(_menu, findsNothing);
  }, variant: _windows);

  testWidgets('Resize keeps menu on screen and last item reachable', (
    tester,
  ) async {
    await _pump(tester, dark: true, name: '一台非常长名称的测试设备' * 8);
    await _open(tester);
    tester.view.physicalSize = const Size(480, 240);
    await tester.pumpAndSettle();
    final menu = tester.getRect(_menu);
    expect(menu.right, lessThanOrEqualTo(480));
    expect(menu.bottom, lessThanOrEqualTo(240));
    expect(menu.left, greaterThanOrEqualTo(0));
    expect(
      tester.widget<fluent.FlyoutContent>(_menu).color,
      FarlinkTokens.dark.pillBg,
    );
    await tester.drag(_menu, const Offset(0, -150));
    await tester.pumpAndSettle();
    expect(find.text('删除设备').hitTestable(), findsOneWidget);
    expect(tester.takeException(), isNull);
  }, variant: _windows);

  testWidgets('Account refresh respects login and busy state', (tester) async {
    final ctrl = await _pump(tester);
    await _open(tester);
    await _tap(tester, find.text('刷新'));
    expect(ctrl.refreshes, 1);
    expect(_menu, findsNothing);
    await _open(tester);
    ctrl.publish(busy: true);
    await tester.pumpAndSettle();
    expect(
      tester
          .widget<fluent.FlyoutListTile>(
            find.descendant(
              of: find.byKey(const ValueKey('refresh')),
              matching: find.byType(fluent.FlyoutListTile),
            ),
          )
          .isEnabled,
      isFalse,
    );
    await tester.tapAt(tester.getCenter(find.text('刷新')));
    await tester.pumpAndSettle();
    expect(ctrl.refreshes, 1);
    await _open(tester);
    expect(_menu, findsNothing);
    ctrl.publish(signedIn: false);
    await tester.pumpAndSettle();
    await _open(tester);
    expect(find.text('刷新'), findsNothing);
    expect(find.text('重命名'), findsOneWidget);
  }, variant: _windows);

  testWidgets('Commands keep device identity and switching closes stale menu', (
    tester,
  ) async {
    final ctrl = await _pump(tester);
    for (final label in ['添加到收藏', '远程开机', '设备偏好设置']) {
      await _open(tester);
      await _tap(tester, find.text(label));
      expect(_menu, findsNothing);
    }
    await _open(tester);
    ctrl.selectDevice('b');
    await tester.pumpAndSettle();
    expect(_menu, findsNothing);
    await _open(tester);
    expect(find.text('远程开机'), findsNothing);
    await _tap(tester, find.text('重命名'));
    await _open(tester);
    await _tap(tester, find.text('删除设备'));
    expect(ctrl.commands, [
      'favorite a',
      'wake a aa:bb:cc:dd:ee:ff',
      'preferences a',
      'rename b',
      'delete b',
    ]);
  }, variant: _windows);

  testWidgets(
    'Rename layout, clear, Unicode count and save to original account device',
    (tester) async {
      final ctrl = await _pump(tester, fullApp: true);
      await _rename(tester);
      final dialog = tester.getRect(_dialog);
      expect(dialog.size, const Size(448, 218));
      expect(dialog.center, const Offset(550, 360));
      final title = find.text('修改设备名称');
      expect(tester.widget<Text>(title).style?.fontSize, 18);
      expect(tester.getTopLeft(title), dialog.topLeft + const Offset(24, 24));
      expect(tester.getSize(_field), const Size(400, 32));
      final input = find.descendant(
        of: _field,
        matching: find.byType(EditableText),
      );
      final editable = tester.widget<EditableText>(input);
      expect(editable.focusNode.hasFocus, isTrue);
      expect(
        editable.controller.selection,
        const TextSelection(baseOffset: 0, extentOffset: 3),
      );
      final underline =
          tester.widget<Container>(_field).foregroundDecoration
              as BoxDecoration;
      expect(
        (underline.border as Border).bottom.color,
        FarlinkTokens.light.brandBlue,
      );
      Rect button(String label) => tester.getRect(
        find
            .ancestor(of: find.text(label), matching: find.byType(ShadButton))
            .first,
      );
      final save = button('保存更改');
      final cancel = button('取消');
      expect(save.size, const Size(196, 32));
      expect(cancel.size, save.size);
      expect(cancel.left - save.right, 8);
      expect(dialog.bottom - save.bottom, 24);
      await _tap(tester, find.bySemanticsLabel('清空设备名称'));
      expect(editable.controller.text, isEmpty);
      expect(editable.focusNode.hasFocus, isTrue);
      expect(find.text('0/40'), findsOneWidget);
      final name = '${'台' * 39}👨‍💻';
      await tester.enterText(input, '$name超');
      await tester.pumpAndSettle();
      expect(find.text('40/40'), findsOneWidget);
      expect(editable.controller.text, name);
      ctrl.selectDevice('b');
      await tester.pumpAndSettle();
      await _tap(tester, find.text('保存更改'));
      expect(_dialog, findsNothing);
      expect(ctrl.renames, [('a', name)]);
      await tester.pumpWidget(const SizedBox());
    },
    variant: _windows,
  );

  testWidgets('An existing long name stays intact until replaced', (
    tester,
  ) async {
    final name = '工作站' * 15;
    final ctrl = await _pump(tester, fullApp: true, name: name);
    await _rename(tester);
    final input = find.descendant(
      of: _field,
      matching: find.byType(EditableText),
    );
    expect(tester.widget<EditableText>(input).controller.text, name);
    expect(find.text('45/40'), findsOneWidget);
    await tester.tapAt(tester.getCenter(find.text('保存更改')));
    await tester.pumpAndSettle();
    expect(_dialog, findsOneWidget);
    expect(ctrl.renames, isEmpty);
    await tester.enterText(input, '工作站');
    await tester.pumpAndSettle();
    await _tap(tester, find.text('保存更改'));
    expect(ctrl.renames, [('a', '工作站')]);
    await tester.pumpWidget(const SizedBox());
  }, variant: _windows);

  testWidgets('Dark rename supports cancel, Enter and clearing the alias', (
    tester,
  ) async {
    final ctrl = await _pump(tester, fullApp: true, dark: true);
    await _rename(tester);
    expect(
      (tester.widget<Container>(_dialog).decoration as BoxDecoration).color,
      FarlinkTokens.dark.workspaceBg,
    );
    await _tap(tester, find.text('取消'));
    expect(ctrl.renames, isEmpty);
    await _rename(tester);
    await tester.enterText(
      find.descendant(of: _field, matching: find.byType(EditableText)),
      ' 新名称 ',
    );
    await tester.testTextInput.receiveAction(TextInputAction.done);
    await tester.pumpAndSettle();
    expect(ctrl.renames, [('a', '新名称')]);
    await _rename(tester);
    await _tap(tester, find.bySemanticsLabel('清空设备名称'));
    await _tap(tester, find.text('保存更改'));
    expect(ctrl.renames.last, ('a', ''));
    await tester.pumpWidget(const SizedBox());
  }, variant: _windows);

  testWidgets('Linux retains the existing remark menu and dialog', (
    tester,
  ) async {
    final ctrl = await _pump(tester, fullApp: true);
    await _open(tester);
    expect(_menu, findsNothing);
    await _tap(tester, find.text('修改备注'));
    expect(find.text('修改设备备注'), findsOneWidget);
    expect(_dialog, findsNothing);
    await _tap(tester, find.text('取消'));
    expect(ctrl.renames, isEmpty);
    await tester.pumpWidget(const SizedBox());
  }, variant: TargetPlatformVariant.only(TargetPlatform.linux));
}
