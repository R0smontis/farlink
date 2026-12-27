import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/session/control_device_view.dart';
import 'package:farlink_app/ui/session/mobile_control_overlay.dart';
import 'package:flutter/gestures.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

class _TouchRecordingController extends FarlinkController {
  _TouchRecordingController() : super(autoStartCore: false) {
    state = const FarlinkAppState(
      activeSessionId: 'peer-1',
      activeTextureId: 7,
      snapshot: CoreSnapshot(
        coreLoaded: true,
        local: LocalDeviceState(deviceId: 'self-android', platform: 'android'),
      ),
      sessionOverrides: {
        'peer-1': RemoteSessionState(
          remoteId: 'peer-1',
          displayName: 'Host PC',
          status: 'connected',
          width: 1920,
          height: 1080,
        ),
      },
    );
  }

  final events = <({int flag, double x, double y, double wheel})>[];

  @override
  void sendMouse({
    required int actionFlag,
    required double normX,
    required double normY,
    double dx = 0,
    double dy = 0,
    double wheelY = 0,
  }) {
    events.add((flag: actionFlag, x: normX, y: normY, wheel: wheelY));
  }
}

Future<_TouchRecordingController> _mountMobileSession(
  WidgetTester tester,
) async {
  tester.view.physicalSize = const Size(800, 450);
  tester.view.devicePixelRatio = 1.0;
  addTearDown(tester.view.reset);

  final ctrl = _TouchRecordingController();
  await tester.pumpWidget(
    ProviderScope(
      overrides: [farlinkControllerProvider.overrideWith((_) => ctrl)],
      child: ShadApp(
        theme: buildFarlinkTheme(Brightness.light),
        home: const ControlDeviceView(),
      ),
    ),
  );
  await tester.pumpAndSettle();
  return ctrl;
}

MobileRemoteControlOverlay _overlay(WidgetTester tester) =>
    tester.widget(find.byType(MobileRemoteControlOverlay));

Rect _picture(WidgetTester tester) {
  final overlay = _overlay(tester);
  final offset = tester.getTopLeft(find.byType(MobileRemoteControlOverlay));
  final picture = overlay.pictureRect!;
  expect(tester.getTopLeft(find.byType(Texture)), offset + picture.topLeft);
  expect(
    tester.getBottomRight(find.byType(Texture)),
    offset + picture.bottomRight,
  );
  return picture;
}

Future<void> _pinch(WidgetTester tester, Offset center, double factor) async {
  const radius = Offset(60, 0);
  final a = await tester.startGesture(center - radius);
  final b = await tester.startGesture(center + radius);
  await a.moveTo(center - radius * factor);
  await b.moveTo(center + radius * factor);
  await tester.pump();
  await a.up();
  await b.up();
  await tester.pumpAndSettle();
}

Future<void> _pan(WidgetTester tester, Offset start, Offset delta) async {
  final gesture = await tester.startGesture(start);
  await gesture.moveBy(delta);
  await tester.pump();
  await gesture.up();
  await tester.pumpAndSettle();
}

void main() {
  testWidgets('Android rail, drawer and collapsed handle update usable width', (
    tester,
  ) async {
    final ctrl = await _mountMobileSession(tester);
    expect(_overlay(tester).availableRect!.right, 728);
    final original = _picture(tester);
    expect(original, const Rect.fromLTWH(0, 0, 800, 450));
    await tester.tap(find.text('操作'));
    await tester.pumpAndSettle();
    expect(_overlay(tester).availableRect!.right, 728 - 274);
    expect(_picture(tester), original);
    await tester.tapAt(const Offset(150, 210));
    await tester.pumpAndSettle();
    expect(_overlay(tester).availableRect!.right, 728);
    expect(_picture(tester), original);
    await tester.pump(const Duration(seconds: 4));
    await tester.pumpAndSettle();
    expect(_overlay(tester).availableRect!.right, 800);
    expect(_picture(tester), original);
    expect(ctrl.events, isEmpty);
  });

  testWidgets(
    'Android IME and changing keyboard tabs expose both edges at 1x',
    (tester) async {
      final ctrl = await _mountMobileSession(tester);
      tester.view.padding = const FakeViewPadding(bottom: 16);
      await tester.pumpAndSettle();
      final initial = _picture(tester);
      await tester.tap(find.text('键盘'));
      await tester.pumpAndSettle();
      final panel = find.byKey(const ValueKey('mobile-uu-keyboard'));
      void checkPanel() {
        final clear = _overlay(tester).availableRect!;
        expect(clear.right, 800);
        expect(clear.bottom, tester.getTopLeft(panel).dy);
      }

      checkPanel();
      expect(_picture(tester), initial);
      tester.view.padding = const FakeViewPadding();
      tester.view.viewInsets = const FakeViewPadding(bottom: 160);
      await tester.pumpAndSettle();
      checkPanel();
      expect(_overlay(tester).zoomScale, 1);
      final clear = _overlay(tester).availableRect!;
      expect(_picture(tester), initial);
      expect(_picture(tester).height, greaterThan(clear.height));
      await _pan(tester, clear.center, const Offset(0, -600));
      expect(_picture(tester).bottom, closeTo(clear.bottom, .001));
      await _pan(tester, clear.center, const Offset(0, 600));
      final moved = _picture(tester);
      expect(moved.top, closeTo(_overlay(tester).availableRect!.top, .001));
      // A remote click uses the whole picture and leaves the IME attached.
      expect(ctrl.events, isEmpty);
      await tester.tapAt(const Offset(400, 90));
      await tester.pumpAndSettle();
      checkPanel();
      expect(ctrl.events.map((e) => e.flag), [1, 2]);
      expect(ctrl.events.last.y, closeTo((90 - moved.top) / moved.height, 1e-6));
      ctrl.events.clear();
      await tester.tap(find.text('快捷键'));
      tester.view.resetViewInsets();
      tester.view.padding = const FakeViewPadding(bottom: 16);
      await tester.pumpAndSettle();
      checkPanel();
      expect(_overlay(tester).availableRect!.bottom, lessThan(clear.bottom));
      expect(_picture(tester), moved);
      await tester.tap(find.text('电脑键盘'));
      await tester.pumpAndSettle();
      checkPanel();
      expect(_picture(tester), moved);
      await tester.binding.handlePopRoute();
      await tester.pumpAndSettle();
      expect(panel, findsNothing);
      expect(_picture(tester), moved);
      await tester.tap(find.text('点击复位'));
      await tester.pumpAndSettle();
      expect(_picture(tester), initial);
      expect(ctrl.events, isEmpty);
    },
  );

  testWidgets('Android keeps a local pan local when the IME closes mid-drag', (
    tester,
  ) async {
    final ctrl = await _mountMobileSession(tester);
    final initial = _picture(tester);
    tester.view.viewInsets = const FakeViewPadding(bottom: 140);
    await tester.pumpAndSettle();
    final pan = await tester.startGesture(
      _overlay(tester).availableRect!.center,
    );
    await pan.moveBy(const Offset(0, -48));
    await tester.pump();
    tester.view.resetViewInsets();
    await tester.pumpAndSettle();
    await pan.moveBy(const Offset(0, 30));
    await pan.up();
    await tester.pumpAndSettle();
    expect(ctrl.events, isEmpty);
    final moved = _picture(tester);
    expect(moved.size, initial.size);
    expect(moved.top, closeTo(initial.top - 18, .001));
    await tester.tapAt(initial.center);
    expect(ctrl.events.map((event) => event.flag), [1, 2]);
  });

  testWidgets('Rail allows pan at fit and a hold still drags on the host', (
    tester,
  ) async {
    final ctrl = await _mountMobileSession(tester);
    final initial = _picture(tester);
    await _pan(tester, initial.center, const Offset(-140, 0));
    final moved = _picture(tester);
    expect(moved.right, closeTo(728, .001));
    expect(ctrl.events, isEmpty);
    final hold = await tester.startGesture(moved.center);
    await tester.pump(const Duration(milliseconds: 320));
    await hold.moveBy(const Offset(80, 0));
    await hold.up();
    await tester.pumpAndSettle();
    expect(ctrl.events.map((event) => event.flag), [1, 0, 2]);
    expect(ctrl.events.first.x, closeTo(.5, .001));
    expect(ctrl.events.last.x, closeTo(.6, .001));
    expect(_picture(tester), moved);
  });

  testWidgets('Drawer updates drag limits without refitting or leaking input', (
    tester,
  ) async {
    final ctrl = await _mountMobileSession(tester);
    final initial = _picture(tester);
    await tester.tap(find.text('操作'));
    await tester.pumpAndSettle();
    final clear = _overlay(tester).availableRect!;
    expect(_picture(tester), initial);
    await _pan(tester, clear.center, const Offset(-520, 0));
    final moved = _picture(tester);
    expect(moved.right, closeTo(clear.right, 1e-6));
    expect(moved.size, initial.size);
    expect(find.text('操作方式'), findsOneWidget);
    await tester.tapAt(clear.center);
    await tester.pumpAndSettle();
    expect(_picture(tester), moved);
    await tester.pump(const Duration(seconds: 4));
    await tester.pumpAndSettle();
    expect(_picture(tester), moved);
    await _pan(tester, clear.center, const Offset(18, 0));
    expect(_picture(tester).left, closeTo(moved.left + 18, .001));
    expect(ctrl.events, isEmpty);
    await tester.tapAt(clear.center);
    final picture = _picture(tester);
    expect(ctrl.events.last.x, closeTo((clear.center.dx - picture.left) / picture.width, 1e-6));
  });

  testWidgets('Floating IME allows dragging a covered field aside at 1x', (
    tester,
  ) async {
    final ctrl = await _mountMobileSession(tester);
    final initial = _picture(tester);
    await tester.tap(find.text('键盘'));
    await tester.pumpAndSettle();
    expect(_picture(tester), initial);
    await _pan(tester, const Offset(210, 130), const Offset(-260, 0));
    final moved = _picture(tester);
    expect(moved.center.dx, closeTo(initial.center.dx - 260, .001));
    expect(moved.size, initial.size);
    await tester.binding.handlePopRoute();
    await tester.pumpAndSettle();
    expect(_picture(tester), moved);
    await _pan(tester, const Offset(680, 215), const Offset(80, 0));
    expect(_picture(tester).left, closeTo(moved.left + 80, .001));
    expect(ctrl.events, isEmpty);
  });

  testWidgets('Zoomed picture stays put through drawer and keyboard transitions',
      (tester) async {
    final ctrl = await _mountMobileSession(tester);
    await _pinch(tester, const Offset(310, 208), 1.6);
    final zoomed = _picture(tester);
    expect(zoomed.width, greaterThan(800));
    await tester.tap(find.text('操作'));
    await tester.pumpAndSettle();
    expect(_picture(tester), zoomed);
    await tester.tap(find.text('键盘'));
    await tester.pumpAndSettle();
    for (final inset in [56.0, 142.0, 200.0, 0.0]) {
      tester.view.viewInsets = FakeViewPadding(bottom: inset);
      await tester.pumpAndSettle();
      expect(_picture(tester), zoomed);
    }
    expect(ctrl.events, isEmpty);
  });

  testWidgets('Android shrunk picture pans inside clear bounds and maps taps', (
    tester,
  ) async {
    final ctrl = await _mountMobileSession(tester);
    final initial = _picture(tester);
    await _pinch(tester, initial.center, .5);
    expect(_overlay(tester).zoomScale, .5);
    final small = _picture(tester);
    expect(small.width, initial.width / 2);
    await _pan(tester, small.center, const Offset(900, 900));
    final moved = _picture(tester);
    expect(moved.bottomRight, _overlay(tester).availableRect!.bottomRight);
    await tester.tapAt(moved.topLeft - const Offset(12, 12));
    expect(ctrl.events, isEmpty);
    await tester.tapAt(
      moved.topLeft + Offset(moved.width * .3, moved.height * .6),
    );
    expect(ctrl.events.map((e) => e.flag), [1, 2]);
    for (final event in ctrl.events) {
      expect(event.x, closeTo(.3, 1e-6));
      expect(event.y, closeTo(.6, 1e-6));
    }
    await tester.tap(find.text('点击复位'));
    await tester.pumpAndSettle();
    expect(_picture(tester), initial);
  });

  testWidgets(
    'Android zoomed edges and mapping follow IME, rotation and notch',
    (tester) async {
      final ctrl = await _mountMobileSession(tester);
      await _pinch(tester, _picture(tester).center, 2);
      tester.view.viewInsets = const FakeViewPadding(bottom: 155);
      await tester.pumpAndSettle();
      final clear = _overlay(tester).availableRect!;
      expect(clear.bottom, 295);
      await _pan(tester, clear.center, const Offset(-1200, -1200));
      expect(_picture(tester).bottomRight, clear.bottomRight);
      await tester.tapAt(const Offset(320, 330));
      expect(ctrl.events, isEmpty);
      tester.view.physicalSize = const Size(450, 800);
      tester.view.padding = const FakeViewPadding(left: 24, right: 8, top: 16);
      await tester.pumpAndSettle();
      final rotated = _overlay(tester).availableRect!;
      expect(rotated.left, 0);
      expect(rotated.right, 346);
      expect(rotated.bottom, 645);
      expect(
        rotated.top,
        greaterThan(tester.getBottomLeft(find.text('点击复位')).dy),
      );
      final picture = _picture(tester);
      // Rotation refits against the permanent screen, independently of the IME.
      expect(picture.top, greaterThanOrEqualTo(16));
      expect(picture.bottom, lessThanOrEqualTo(800));
      expect(picture.right, greaterThanOrEqualTo(rotated.right));
      expect(picture.left, lessThanOrEqualTo(rotated.left));
      final tap = picture.intersect(rotated).center;
      await tester.tapAt(tap + const Offset(24, 0));
      expect(ctrl.events.map((e) => e.flag), [1, 2]);
      expect(
        ctrl.events.last.x,
        closeTo((tap.dx - picture.left) / picture.width, 1e-6),
      );
      expect(
        ctrl.events.last.y,
        closeTo((tap.dy - picture.top) / picture.height, 1e-6),
      );
    },
  );

  testWidgets(
    'Android trackpad arrow, taps and wheel agree after zoom and IME occlusion',
    (tester) async {
      final ctrl = await _mountMobileSession(tester);
      for (final name in ['操作', '鼠标指针', '操作']) {
        await tester.tap(find.text(name));
        await tester.pumpAndSettle();
      }
      final arrow = find.byKey(const ValueKey('android-mouse-arrow'));
      expect(arrow, findsOneWidget);
      expect(find.byKey(const ValueKey('mobile-mouse-buttons')), findsNothing);
      expect(tester.getTopLeft(arrow), _picture(tester).center);
      // No legacy cursor painted inside the transformed texture Stack.
      final pictureStack = find
          .ancestor(of: find.byType(Texture), matching: find.byType(Stack))
          .first;
      expect(
        find.descendant(of: pictureStack, matching: find.byType(Positioned)),
        findsNothing,
      );

      await _pinch(tester, _picture(tester).center, 2);
      final clear = _overlay(tester).availableRect!;
      final drag = await tester.startGesture(clear.center);
      await drag.moveBy(const Offset(10, 24));
      await drag.moveBy(const Offset(10, 86));
      await drag.up();
      await tester.pumpAndSettle();
      expect(
        tester.getTopLeft(arrow),
        offsetMoreOrLessEquals(_picture(tester).center + const Offset(20, 110)),
      );
      ctrl.events.clear();
      tester.view.viewInsets = const FakeViewPadding(bottom: 300);
      await tester.pumpAndSettle();
      expect(ctrl.events, isEmpty);
      final tip = tester.getTopLeft(arrow);
      expect(tip.dy, _overlay(tester).availableRect!.bottom);
      final picture = _picture(tester);
      const start = Offset(270, 85);
      await tester.tapAt(start);
      final first = await tester.startGesture(start);
      final second = await tester.startGesture(start + const Offset(70, 0));
      await first.moveBy(const Offset(0, 14));
      await second.moveBy(const Offset(0, 14));
      await first.up();
      await second.up();
      final a = await tester.startGesture(start);
      final b = await tester.startGesture(start + const Offset(70, 0));
      await a.up();
      await b.up();
      expect(
        ctrl.events.map((e) => e.flag),
        containsAllInOrder([1, 2, 7, 3, 4]),
      );
      for (final event in ctrl.events) {
        expect(event.x, closeTo((tip.dx - picture.left) / picture.width, 1e-6));
        expect(event.y, closeTo((tip.dy - picture.top) / picture.height, 1e-6));
      }
      await _pan(tester, start, const Offset(0, 32));
      final moved = _picture(tester);
      expect(moved.top, closeTo(picture.top - 32, 1e-6));
      expect(tester.getTopLeft(arrow).dy, closeTo(tip.dy, 1e-6));
      expect(
        ctrl.events.last.y,
        closeTo((tip.dy - moved.top) / moved.height, 1e-6),
      );
    },
  );

  testWidgets('Android touch tap moves cursor before left press and release', (
    tester,
  ) async {
    final ctrl = await _mountMobileSession(tester);
    final surface = find.byType(Texture);
    expect(surface, findsOneWidget);
    final center = tester.getCenter(surface);

    final g = await tester.startGesture(center, kind: PointerDeviceKind.touch);
    await tester.pump();
    await g.up();
    await tester.pump();

    expect(ctrl.events.map((e) => e.flag).toList(), [1, 2]);
  });

  testWidgets('Android two-finger tap sends right-click (flags 3 and 4)', (
    tester,
  ) async {
    final ctrl = await _mountMobileSession(tester);
    final center = tester.getCenter(find.byType(Texture));

    final g1 = await tester.startGesture(
      center - const Offset(20, 0),
      kind: PointerDeviceKind.touch,
    );
    final g2 = await tester.startGesture(
      center + const Offset(20, 0),
      kind: PointerDeviceKind.touch,
    );
    await tester.pump();
    await g1.up();
    await g2.up();
    await tester.pump();

    final flags = ctrl.events.map((e) => e.flag).toList();
    expect(flags, containsAllInOrder([3, 4]));
  });

  testWidgets('Android two-finger drag sends vertical scroll events (flag 7)', (
    tester,
  ) async {
    final ctrl = await _mountMobileSession(tester);
    final center = tester.getCenter(find.byType(Texture));

    final g1 = await tester.startGesture(
      center - const Offset(20, 0),
      kind: PointerDeviceKind.touch,
    );
    final g2 = await tester.startGesture(
      center + const Offset(20, 0),
      kind: PointerDeviceKind.touch,
    );
    await g1.moveBy(const Offset(0, -30));
    await g2.moveBy(const Offset(0, -30));
    await tester.pump();
    await g1.up();
    await g2.up();
    await tester.pump();

    final scrollEvents = ctrl.events.where((e) => e.flag == 7).toList();
    expect(scrollEvents, isNotEmpty);
    // Should not emit right-click after scrolling.
    expect(ctrl.events.where((e) => e.flag == 3), isEmpty);
  });
}
