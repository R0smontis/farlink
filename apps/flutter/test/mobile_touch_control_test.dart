import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/session/control_device_view.dart';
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

void main() {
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
