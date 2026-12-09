import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/main.dart';
import 'package:farlink_app/ui/session/control_device_view.dart';
import 'package:farlink_app/ui/session/view_mode_toolbar.dart';
import 'package:flutter/gestures.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

class _WatchSessionController extends FarlinkController {
  _WatchSessionController() : super(autoStartCore: false) {
    show(watch: true);
  }

  void show({required bool watch}) {
    const remoteId = 'watch-zoom-test';
    state = FarlinkAppState(
      activeSessionId: remoteId,
      activeTextureId: 1,
      snapshot: CoreSnapshot(
        local: const LocalDeviceState(platform: 'windows'),
        sessions: [
          RemoteSessionState(
            remoteId: remoteId,
            displayName: 'Synthetic screen',
            status: 'connected',
            width: 1920,
            height: 1080,
            watchOnly: watch,
          ),
        ],
      ),
    );
  }
}

void main() {
  testWidgets('Watch zoom invalidates only a changed percentage label', (
    tester,
  ) async {
    final ctrl = _WatchSessionController();
    final viewer = find.byType(InteractiveViewer);
    final toolbar = find.byType(ViewModeToolbar);
    final texture = find.byType(Texture);
    tester.view.devicePixelRatio = 1;
    tester.view.physicalSize = const Size(1060, 780);
    addTearDown(tester.view.reset);
    await tester.pumpWidget(
      ProviderScope(
        overrides: [farlinkControllerProvider.overrideWith((_) => ctrl)],
        child: const FarlinkApp(),
      ),
    );
    await tester.pumpAndSettle();

    final transform = tester
        .widget<InteractiveViewer>(viewer)
        .transformationController!;
    final fitWidth = tester.getRect(texture).width;
    final picture = tester.renderObject(texture);
    final trackpad = TestPointer(27, PointerDeviceKind.trackpad);
    await tester.sendEventToBinding(trackpad.hover(tester.getCenter(viewer)));
    await tester.sendEventToBinding(trackpad.scale(2));
    await tester.pump();
    expect(find.text('200%'), findsOneWidget);
    expect(tester.getRect(texture).width, closeTo(fitWidth * 2, .001));

    var parentBuilds = 0;
    var toolbarBuilds = 0;
    var labelBuilds = 0;
    final prior = debugOnRebuildDirtyWidget;
    debugOnRebuildDirtyWidget = (element, _) {
      final widget = element.widget;
      if (widget is ControlDeviceView) parentBuilds++;
      if (widget is ViewModeToolbar) toolbarBuilds++;
      if (widget is Text && (widget.data ?? '').endsWith('%')) labelBuilds++;
    };
    try {
      final beforePan = transform.value.getTranslation().x;
      await tester.sendEventToBinding(trackpad.scroll(const Offset(6, 0)));
      await tester.pump();
      expect(transform.value.getTranslation().x, beforePan - 6);

      await tester.sendEventToBinding(trackpad.scale(2.003 / 2));
      await tester.pump();
      expect(find.text('200%'), findsOneWidget);
      expect(labelBuilds, 0);
      expect(transform.value.storage[0], closeTo(2.003, 1e-9));

      await tester.sendEventToBinding(trackpad.scale(2.01 / 2.003));
      await tester.pump();
      expect(find.text('201%'), findsOneWidget);
      expect(labelBuilds, 1);
      expect([parentBuilds, toolbarBuilds], [0, 0]);
      expect(tester.renderObject(texture), same(picture));
    } finally {
      debugOnRebuildDirtyWidget = prior;
    }

    await tester.sendEventToBinding(trackpad.scale(2.012 / 2.01));
    // The toolbar action must see the unrounded scale before a build.
    await tester.tap(
      find.descendant(of: toolbar, matching: find.byIcon(LucideIcons.zoomIn)),
    );
    expect(transform.value.storage[0], closeTo(2.262, 1e-9));
    await tester.pump();
    expect(find.text('226%'), findsOneWidget);

    ctrl.show(watch: false);
    await tester.pumpAndSettle();
    expect(viewer, findsNothing);
    expect(toolbar, findsNothing);
    expect(tester.getRect(texture).width, closeTo(fitWidth, .001));
    ctrl.show(watch: true);
    await tester.pumpAndSettle();
    expect(find.text('226%'), findsOneWidget);
    await tester.tap(find.text('226%')); // Reset retains the same texture.
    await tester.pumpAndSettle();
    expect(find.text('100%'), findsOneWidget);
    expect(tester.getRect(texture).width, closeTo(fitWidth, .001));

    // Detach with a dirty percentage label before its next frame.
    await tester.sendEventToBinding(trackpad.scale(1.25));
    await tester.pumpWidget(const SizedBox.shrink());
    await tester.pumpAndSettle();
    expect(tester.takeException(), isNull);
  });
}
