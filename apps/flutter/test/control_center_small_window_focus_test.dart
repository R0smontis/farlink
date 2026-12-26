import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/main.dart';
import 'package:farlink_app/ui/session/control_center_menu.dart';
import 'package:farlink_app/ui/widgets/macos_surface.dart';
import 'package:farlink_app/ui/widgets/home_icon.dart';
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';

class _LocalWindowController extends FarlinkController {
  _LocalWindowController() : super(autoStartCore: false) {
    const peer = RemoteSessionState(
      remoteId: 'local-test',
      displayName: 'Synthetic host',
      status: 'connected',
      width: 1280,
      height: 720,
    );
    state = const FarlinkAppState(
      activeSessionId: 'local-test',
      snapshot: CoreSnapshot(
        local: LocalDeviceState(platform: 'linux'),
        sessions: [peer],
      ),
    );
  }

  bool get small => state.smallWindowMode;
  double get smallOpacity => state.smallWindowOpacity;

  @override
  Future<void> setSmallWindowMode(bool enabled) async {
    state = state.copyWith(smallWindowMode: enabled);
  }

  @override
  void releaseSessionInput() {}

  @override
  void sendKey({required int keyCode, required bool isDown}) {
    // Escape already closes the overlay and returns focus; as in the shipped
    // controller, an unmatched Escape release carries no remote input.
    if (!isDown && keyCode == 0x1b) return;
    fail('Control Center keyboard traversal must stay local');
  }
}

bool _isInSubtree(Element possibleAncestor, Element descendant) {
  if (identical(possibleAncestor, descendant)) return true;
  var seen = false;
  descendant.visitAncestorElements((ancestor) {
    if (identical(possibleAncestor, ancestor)) seen = true;
    return !seen;
  });
  return seen;
}

bool _backHasPrimaryFocus(Finder back, Finder neighbor) {
  final focus = FocusManager.instance.primaryFocus?.context;
  return focus is Element &&
      _isInSubtree(focus, back.evaluate().single) &&
      !_isInSubtree(focus, neighbor.evaluate().single);
}

void main() {
  testWidgets(
    'Mac fallback keeps all panels at full opacity when changing the small window',
    (tester) async {
      tester.view.physicalSize = const Size(1024, 680);
      tester.view.devicePixelRatio = 1;
      addTearDown(tester.view.reset);
      final ctrl = _LocalWindowController();
      await tester.pumpWidget(
        ProviderScope(
          overrides: [farlinkControllerProvider.overrideWith((_) => ctrl)],
          child: const FarlinkApp(),
        ),
      );
      Future<void> tap(String label) async {
        await tester.tap(find.text(label).first);
        await tester.pump(const Duration(milliseconds: 200));
      }

      await tester.pump(const Duration(milliseconds: 120));
      await tap('控制中心');
      expect(
        find.byWidgetPredicate(
          (w) => w is HomeIcon && w.glyph == HomeGlyph.menuWindow,
        ),
        findsOneWidget,
      );
      await tap('窗口');
      expect(find.text('小窗不透明度'), findsOneWidget);
      expect(find.text('菜单不透明度'), findsNothing);
      await tap('小窗不透明度');
      await tap('50%');
      final panels = tester.widgetList<MacGlassSurface>(
        find.byType(MacGlassSurface),
      );
      expect(panels, hasLength(3));
      expect(panels.map((p) => p.opacity), everyElement(1.0));
      expect(ctrl.smallOpacity, .5);
      expect(ctrl.small, isFalse);
      await tester.pumpWidget(const SizedBox());
    },
    variant: TargetPlatformVariant.only(TargetPlatform.macOS),
  );

  testWidgets(
    'Keyboard can return from the drilled Control Center in a small window',
    variant: const TargetPlatformVariant({TargetPlatform.linux}),
    (tester) async {
      tester.view.physicalSize = const Size(920, 680);
      tester.view.devicePixelRatio = 1;
      addTearDown(tester.view.reset);
      final ctrl = _LocalWindowController();
      await tester.pumpWidget(
        ProviderScope(
          overrides: [farlinkControllerProvider.overrideWith((_) => ctrl)],
          child: const FarlinkApp(),
        ),
      );
      await tester.pump(const Duration(milliseconds: 120));

      // Public widget actions: leaving the normal menu closes it. The fake
      // updates only its state; logical size is supplied by the test view.
      final menu = find.byType(ControlCenterMenu);
      Finder menuText(String text) =>
          find.descendant(of: menu, matching: find.text(text));
      Future<void> openWindowMenu() async {
        await tester.tap(find.text('控制中心'));
        await tester.pump(const Duration(milliseconds: 120));
        await tester.tap(menuText('窗口'));
        await tester.pump(const Duration(milliseconds: 120));
      }

      await openWindowMenu();
      expect(menuText('窗口'), findsOneWidget); // Side-by-side parent.
      await tester.tap(menuText('小窗模式'));
      await tester.pump(const Duration(milliseconds: 120));
      expect(ctrl.small, isTrue);
      expect(menu, findsNothing);

      tester.view.physicalSize = const Size(440, 276);
      await tester.pump(const Duration(milliseconds: 120));
      await openWindowMenu();
      final back = menuText('返回');
      final neighboringAction = menuText('实际大小 1:1');
      expect(back.hitTestable(), findsOneWidget);
      expect(neighboringAction, findsOneWidget);
      expect(menuText('窗口'), findsNothing); // Single drilled panel.

      final menuScope = FocusManager.instance.primaryFocus;
      expect(
        menuScope?.context?.findAncestorWidgetOfExactType<ControlCenterMenu>(),
        isNotNull,
      );

      Future<void> activateBack(Finder neighbor, LogicalKeyboardKey key) async {
        // Demand the action itself, not focus on the outer menu or scroll view.
        // Never activate a background control if the Back row is unreachable.
        final unfocusedSize = tester.getSize(back);
        var reachable = _backHasPrimaryFocus(back, neighbor);
        for (var i = 0; !reachable && i < 12; i++) {
          await tester.sendKeyEvent(LogicalKeyboardKey.tab);
          await tester.pump(const Duration(milliseconds: 120));
          reachable = _backHasPrimaryFocus(back, neighbor);
        }
        expect(
          reachable,
          isTrue,
          reason: 'The visible Back row is not a Tab stop',
        );
        expect(tester.getSize(back), unfocusedSize);
        await tester.sendKeyDownEvent(key);
        await tester.pump(const Duration(milliseconds: 120));
        await tester.sendKeyRepeatEvent(key);
        await tester.sendKeyUpEvent(key);
        await tester.pump(const Duration(milliseconds: 120));
        expect(FocusManager.instance.primaryFocus, same(menuScope));
      }

      // Nested page Back and first-level Back both use the same drill path.
      await tester.tap(menuText('不透明度'));
      await tester.pump(const Duration(milliseconds: 120));
      expect(menuText('小窗不透明度'), findsOneWidget);
      await activateBack(menuText('小窗不透明度'), LogicalKeyboardKey.space);
      expect(neighboringAction, findsOneWidget);
      expect(menuText('小窗不透明度'), findsNothing);

      await activateBack(neighboringAction, LogicalKeyboardKey.enter);
      expect(back, findsNothing);
      expect(menuText('窗口'), findsOneWidget);
      expect(ctrl.small, isTrue);

      await tester.tap(menuText('窗口'));
      await tester.pump(const Duration(milliseconds: 120));
      await tester.tap(back);
      await tester.pump(const Duration(milliseconds: 120));
      expect(menuText('窗口'), findsOneWidget);
      await tester.sendKeyEvent(LogicalKeyboardKey.escape);
      await tester.pump(const Duration(milliseconds: 120));
      expect(menu, findsNothing);
      expect(ctrl.small, isTrue);
      expect(tester.takeException(), isNull);
    },
  );
}
