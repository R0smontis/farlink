import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/main.dart';
import 'package:farlink_app/ui/split_home/device_home_page.dart';
import 'package:farlink_app/ui/split_home/split_home_sidebar.dart';
import 'package:flutter/gestures.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';

class _Home extends FarlinkController {
  _Home() : super(autoStartCore: false) {
    state = const FarlinkAppState(
      selectedDeviceId: '101001001',
      snapshot: CoreSnapshot(
        coreLoaded: true,
        local: LocalDeviceState(deviceId: 'self', platform: 'macos'),
        devices: [
          DeviceEntry(
            id: '101001001',
            displayName: 'Desktop',
            platform: 'windows',
            online: true,
            autoPaired: true,
          ),
          DeviceEntry(
            id: '101001002',
            displayName: 'Laptop',
            platform: 'macos',
            online: true,
            autoPaired: true,
          ),
          DeviceEntry(
            id: '101001003',
            displayName: 'Guest',
            platform: 'windows',
            online: true,
          ),
        ],
      ),
    );
  }

  final connections = <(String, bool)>[];
  final focused = <String>[];

  @override
  Future<void> connectById({
    required String remoteId,
    required String password,
    bool rememberPassword = false,
    bool viewOnly = false,
  }) async {
    connections.add((remoteId, viewOnly));
  }

  void connected() {
    state = state.copyWith(
      activeSessionId: '101001002',
      sessionViewId: 4,
      snapshot: CoreSnapshot(
        coreLoaded: true,
        local: state.snapshot.local,
        devices: state.snapshot.devices,
        sessions: const [
          RemoteSessionState(
            remoteId: '101001002',
            displayName: 'Laptop',
            status: 'connected',
          ),
        ],
      ),
    );
  }

  @override
  Future<void> showSessionWindow(
    DeviceEntry device, {
    bool disconnect = false,
  }) async {
    focused.add(device.id);
  }
}

Future<_Home> _open(WidgetTester tester) async {
  tester.view.devicePixelRatio = 2;
  tester.view.physicalSize = const Size(1840, 1360);
  addTearDown(tester.view.reset);
  final controller = _Home();
  await tester.pumpWidget(
    ProviderScope(
      overrides: [farlinkControllerProvider.overrideWith((_) => controller)],
      child: const FarlinkApp(popOutSessions: true),
    ),
  );
  await tester.pumpAndSettle();
  return controller;
}

Finder _row(String name) => find.descendant(
  of: find.byType(SplitHomeSidebar),
  matching: find.text(name),
);
Future<void> _click(
  WidgetTester tester,
  String name, {
  int buttons = kPrimaryButton,
}) async {
  await tester.tap(_row(name), kind: PointerDeviceKind.mouse, buttons: buttons);
  await tester.pump();
}

void main() {
  const desktops = TargetPlatformVariant({
    TargetPlatform.macOS,
    TargetPlatform.windows,
  });
  testWidgets(
    'Desktop selects on the first click and connects just once on a double click',
    (tester) async {
      final ctrl = await _open(tester);
      await _click(tester, 'Laptop');
      expect(
        tester.widget<DeviceHomePage>(find.byType(DeviceHomePage)).device.id,
        '101001002',
      );
      expect(ctrl.connections, isEmpty);
      await tester.pump(const Duration(milliseconds: 85));
      await _click(tester, 'Laptop');
      expect(ctrl.connections, [('101001002', false)]);
      await tester.pump(const Duration(milliseconds: 85));
      await _click(tester, 'Laptop');
      expect(ctrl.connections, hasLength(1));
      await tester.pump(kDoubleTapMinTime);
      await tester.pumpWidget(const SizedBox());
    },
    variant: desktops,
  );
  testWidgets(
    'A different row, a pause or secondary clicks cannot start a session',
    (tester) async {
      final ctrl = await _open(tester);
      for (final name in ['Laptop', 'Desktop', 'Laptop']) {
        await _click(tester, name);
        await tester.pump(const Duration(milliseconds: 80));
      }
      await tester.pump(kDoubleTapTimeout);
      await _click(tester, 'Laptop');
      await tester.pump(kDoubleTapTimeout);
      for (var i = 0; i < 2; i++) {
        await _click(tester, 'Desktop', buttons: kSecondaryButton);
        await tester.pump(const Duration(milliseconds: 80));
      }
      expect(ctrl.connections, isEmpty);
      await tester.pumpWidget(const SizedBox());
    },
    variant: desktops,
  );
  testWidgets(
    'Device double click uses the existing session or password prompt',
    (tester) async {
      final ctrl = await _open(tester);
      ctrl.connected();
      await tester.pumpAndSettle();
      for (final name in ['Laptop', 'Guest']) {
        await _click(tester, name);
        await tester.pump(const Duration(milliseconds: 80));
        await _click(tester, name);
        await tester.pumpAndSettle();
      }
      expect(ctrl.focused, ['101001002']);
      expect(ctrl.connections, isEmpty);
      expect(find.text('连接到 101001003'), findsOneWidget);
      await tester.pumpWidget(const SizedBox());
    },
    variant: desktops,
  );
}
