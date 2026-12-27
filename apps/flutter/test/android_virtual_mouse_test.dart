import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/session/control_device_view.dart';
import 'package:farlink_app/ui/session/mobile_virtual_mouse.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

final _mouse = find.byKey(const ValueKey('mobile-virtual-mouse'));
final _buttons = find.byKey(const ValueKey('mobile-mouse-buttons'));
final _arrow = find.byKey(const ValueKey('android-mouse-arrow'));
final _left = find.bySemanticsLabel('鼠标左键');
final _right = find.bySemanticsLabel('鼠标右键');
final _grip = find.bySemanticsLabel('鼠标中键');
final _palm = find.bySemanticsLabel('移动鼠标');
final _close = find.bySemanticsLabel('收起虚拟鼠标');

class _Controller extends FarlinkController {
  _Controller() : super(autoStartCore: false) {
    state = const FarlinkAppState(
      snapshot: CoreSnapshot(
        coreLoaded: true,
        local: LocalDeviceState(platform: 'android'),
      ),
      activeSessionId: 'pc',
      activeTextureId: 42,
      sessionOverrides: {
        'pc': RemoteSessionState(
          remoteId: 'pc',
          displayName: 'PC',
          platform: 'windows',
          status: 'connected',
          width: 1920,
          height: 1080,
        ),
      },
    );
  }

  final events = <(int, Offset, double)>[];

  void lockViewer() {
    state = state.copyWith(
      sessionOverrides: {'pc': state.activeSession!.copyWith(watchOnly: true)},
    );
  }

  @override
  void sendMouse({
    required int actionFlag,
    required double normX,
    required double normY,
    double dx = 0,
    double dy = 0,
    double wheelY = 0,
  }) {
    events.add((actionFlag, Offset(normX, normY), wheelY));
  }
}

void main() {
  const picture = Rect.fromLTWH(-150, -60, 1120, 630);
  const available = Rect.fromLTRB(0, 20, 740, 470);
  late List<(int, Offset, double)> events;
  setUp(() => events = []);

  Widget mouse({
    Rect area = available,
    bool buttons = false,
    Rect image = picture,
  }) {
    return Directionality(
      textDirection: TextDirection.ltr,
      child: Stack(
        fit: StackFit.expand,
        children: [
          AndroidVirtualMouse(
            trackpadMode: buttons,
            showButtons: buttons,
            availableRect: area,
            pictureRect: image,
            cursorNorm: const Offset(.5, .5),
            onCursorChanged: (_) {},
            sendMouse: (flag, norm, wheel) => events.add((flag, norm, wheel)),
          ),
        ],
      ),
    );
  }

  Future<void> expand(WidgetTester tester) async {
    await tester.tap(_mouse);
    await tester.pump();
    expect(tester.getSize(_mouse), const Size(134, 150));
  }

  testWidgets(
    'ball drag, grip and palm follow the zoomed picture, close reopens nearby',
    (tester) async {
      await tester.pumpWidget(mouse());
      expect(tester.getSize(_mouse), const Size.square(36));
      final start = tester.getCenter(_mouse);
      const delta = Offset(-220, -120);
      await tester.drag(_mouse, delta);
      await tester.pump();
      expect(tester.getCenter(_mouse), start + delta);
      expect(events, isEmpty);
      await expand(tester);
      expect(tester.getCenter(_mouse), start + delta);

      for (final part in [_grip, _palm]) {
        final before = tester.getCenter(_mouse);
        final finger = await tester.startGesture(tester.getCenter(part));
        await finger.moveBy(const Offset(-25, -20));
        await finger.moveBy(const Offset(-17, -15));
        await finger.up();
        await tester.pump();
        final center = before - const Offset(42, 35);
        final tip = center - const Offset(97, 88);
        expect(tester.getCenter(_mouse), center);
        expect(tester.getTopLeft(_arrow), tip);
        expect(
          events.last.$2.dx,
          closeTo((tip.dx - picture.left) / picture.width, 1e-8),
        );
        expect(
          events.last.$2.dy,
          closeTo((tip.dy - picture.top) / picture.height, 1e-8),
        );
      }
      expect(events.every((event) => event.$1 == 0), isTrue);
      final center = tester.getCenter(_mouse);
      await tester.tap(_close);
      await tester.pump();
      expect(_arrow, findsNothing);
      expect(tester.getCenter(_mouse), center);
      await expand(tester);
      expect(tester.getCenter(_mouse), center);
    },
  );

  testWidgets('clicks, wheel and held-button drag use the current hotspot', (
    tester,
  ) async {
    await tester.pumpWidget(mouse());
    await expand(tester);
    events.clear();
    await tester.tap(_left);
    await tester.tap(_right);
    await tester.tap(_grip);
    expect(events.map((event) => event.$1), [0, 1, 2, 0, 3, 4, 0, 5, 6]);
    final wheel = find.bySemanticsLabel('鼠标滚轮');
    await tester.drag(wheel, const Offset(0, -14));
    expect(events.last.$1, 7);
    expect(events.last.$3, greaterThan(0));
    await tester.drag(wheel, const Offset(0, 12));
    expect(events.last.$3, lessThan(0));
    for (final samples in [3, 36, 576]) {
      events.clear();
      final scroll = await tester.startGesture(tester.getCenter(wheel));
      for (var i = 0; i < samples; ++i) {
        await scroll.moveBy(Offset(0, -36 / samples));
      }
      await scroll.up();
      final deltas = events.where((e) => e.$1 == 7).map((e) => e.$3);
      expect(deltas.length, lessThanOrEqualTo(3));
      expect(deltas.reduce((a, b) => a + b), 36);
    }
    events.clear();
    final button = await tester.startGesture(tester.getCenter(_left));
    final drag = await tester.startGesture(tester.getCenter(_palm));
    await drag.moveBy(const Offset(-12, -16));
    await drag.up();
    await button.cancel();
    expect(events.map((event) => event.$1), [0, 1, 0, 2]);
    expect(events.last.$2, events[2].$2);
    expect(events.last.$2, isNot(events.first.$2));
    events.clear();
    final held = await tester.startGesture(tester.getCenter(_right));
    await tester.tap(_close);
    await tester.pump();
    await held.up();
    expect(events.map((event) => event.$1), [0, 3, 4]);
  });

  testWidgets(
    'picture edges, keyboard and unusable areas clamp or hide controls',
    (tester) async {
      const image = Rect.fromLTWH(50, 40, 640, 360);
      await tester.pumpWidget(mouse(image: image));
      await expand(tester);
      await tester.drag(_palm, const Offset(-1000, -800));
      await tester.pump();
      expect(events.last.$2, Offset.zero);
      expect(tester.getTopLeft(_arrow), image.topLeft);
      await tester.drag(_grip, const Offset(1500, 900));
      await tester.pump();
      expect(events.last.$2, const Offset(1, 1));
      expect(tester.getTopLeft(_arrow), image.bottomRight);
      expect(available.contains(tester.getCenter(_close)), isTrue);
      const keyboard = Rect.fromLTRB(0, 20, 740, 246);
      await tester.pumpWidget(mouse(area: keyboard, image: image));
      expect(tester.getRect(_mouse).bottom, lessThanOrEqualTo(keyboard.bottom));
      const strip = Rect.fromLTRB(0, 20, 740, 148);
      await tester.pumpWidget(mouse(area: strip, image: image));
      expect(tester.getBottomRight(_mouse).dy, lessThanOrEqualTo(strip.bottom));
      expect(tester.getTopLeft(_close).dy, greaterThanOrEqualTo(strip.top));
      expect(tester.getTopLeft(_arrow).dy, strip.bottom);
      await tester.tap(_right);
      expect(
        events.last.$2.dy,
        closeTo((strip.bottom - image.top) / image.height, 1e-8),
      );
      await tester.pumpWidget(mouse(area: Rect.zero));
      expect(_mouse, findsNothing);
      expect(_arrow, findsNothing);
      await tester.pumpWidget(mouse(area: keyboard, buttons: true));
      expect(tester.getCenter(_buttons).dx, keyboard.center.dx);
      expect(tester.getRect(_buttons).bottom, lessThan(keyboard.bottom));
      final left = await tester.startGesture(tester.getCenter(_left));
      final right = await tester.startGesture(tester.getCenter(_right));
      await tester.pumpWidget(const SizedBox.shrink());
      await left.up();
      await right.up();
      expect(
        events.map((event) => event.$1).toList().sublist(events.length - 6),
        [0, 1, 0, 3, 2, 4],
      );
    },
  );

  testWidgets('focus loss and shrinking a held control release only once', (
    tester,
  ) async {
    await tester.pumpWidget(mouse());
    await expand(tester);
    final first = await tester.startGesture(tester.getCenter(_left));
    final second = await tester.startGesture(tester.getCenter(_left));
    await second.up();
    expect(events.last.$1, 1);
    tester.binding.handleAppLifecycleStateChanged(AppLifecycleState.inactive);
    await tester.pump();
    tester.binding.handleAppLifecycleStateChanged(AppLifecycleState.resumed);
    await first.up();
    expect(events.where((event) => event.$1 == 2), hasLength(1));
    final right = await tester.startGesture(tester.getCenter(_right));
    await tester.pumpWidget(mouse(area: Rect.zero));
    await right.cancel();
    expect(events.where((event) => event.$1 == 4), hasLength(1));
  });

  testWidgets(
    'Android operations keep touch mouse and pointer buttons independent',
    (tester) async {
      final ctrl = _Controller();
      await tester.pumpWidget(
        ProviderScope(
          overrides: [farlinkControllerProvider.overrideWith((_) => ctrl)],
          child: ShadApp(
            theme: buildFarlinkTheme(Brightness.dark),
            home: const ControlDeviceView(),
          ),
        ),
      );
      await tester.pumpAndSettle();

      Future<void> tap(String label) async {
        final target = find.text(label);
        await tester.ensureVisible(target);
        await tester.pumpAndSettle();
        await tester.tap(target);
        await tester.pumpAndSettle();
      }

      expect(_mouse, findsNothing);
      await tap('操作');
      await tap('虚拟鼠标');
      await expand(tester);
      await tester.tap(_right);
      expect(ctrl.events.map((e) => e.$1), [0, 0, 3, 4]);
      final video = tester.getRect(find.byType(Texture));
      final tip = tester.getTopLeft(_arrow) - video.topLeft;
      expect(ctrl.events.last.$2.dx, closeTo(tip.dx / video.width, 1e-8));
      expect(ctrl.events.last.$2.dy, closeTo(tip.dy / video.height, 1e-8));
      // An ordinary one-finger tap off the mouse still reaches the video.
      ctrl.events.clear();
      await tester.tapAt(video.centerLeft + const Offset(48, 0));
      await tester.pump();
      expect(ctrl.events.map((e) => e.$1), containsAllInOrder([1, 2]));
      await tap('操作');
      await tap('鼠标指针');
      expect(_mouse, findsNothing);
      expect(_buttons, findsNothing);
      expect(find.text('虚拟鼠标'), findsNothing);
      await tap('显示鼠标按键');
      expect(_buttons, findsOneWidget);
      await tester.tap(_right);
      expect(ctrl.events.last.$1, 4);
      final held = await tester.startGesture(tester.getCenter(_left));
      final trackpad = await tester.startGesture(const Offset(330, 255));
      await trackpad.moveBy(const Offset(34, 23));
      await tester.pump();
      await trackpad.up();
      await held.up();
      expect(ctrl.events.last.$1, 2);
      expect(ctrl.events.last.$2, ctrl.events[ctrl.events.length - 2].$2);
      await tap('键盘');
      final keyboard = find.byKey(const ValueKey('mobile-uu-keyboard'));
      expect(
        tester.getBottomRight(_buttons).dy,
        lessThan(tester.getTopLeft(keyboard).dy),
      );
      await tester.tap(find.byIcon(LucideIcons.x));
      await tester.pumpAndSettle();
      await tap('操作');
      await tap('屏幕触控');
      await tap('操作');
      expect(_buttons, findsNothing);
      expect(tester.getSize(_mouse), const Size.square(36));
      await tap('操作');
      await tap('虚拟鼠标');
      expect(_mouse, findsNothing);
      await tap('鼠标指针');
      expect(_buttons, findsOneWidget);
      await tap('操作');
      final pressed = await tester.startGesture(tester.getCenter(_right));
      expect(ctrl.events.last.$1, 3);
      ctrl.lockViewer();
      await tester.pumpAndSettle();
      await pressed.up();
      expect(ctrl.events.last.$1, 4);
      expect(_buttons, findsNothing);
      expect(_arrow, findsNothing);
      await tester.pumpWidget(const SizedBox.shrink());
    },
  );
}
