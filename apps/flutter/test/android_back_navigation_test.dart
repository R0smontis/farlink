import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/main.dart';
import 'package:farlink_app/ui/session/control_device_view.dart';
import 'package:farlink_app/ui/split_home/all_devices_page.dart';
import 'package:farlink_app/ui/split_home/mobile_home_shell.dart';
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart' show UniqueKey;
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';

class _BackTestController extends FarlinkController {
  _BackTestController(FarlinkAppState initial) : super(autoStartCore: false) {
    state = initial;
  }

  int disconnectCalls = 0;
  bool? lastKeepVirtualDisplay;

  @override
  Future<void> disconnectActiveSession({bool keepVirtualDisplay = false}) async {
    disconnectCalls++;
    lastKeepVirtualDisplay = keepVirtualDisplay;
    state = state.copyWith(clearActiveSession: true, clearTextureId: true);
  }
}

void main() {
  testWidgets(
    'MobileHomeShell back pops sub-view stack, switches to home tab, and requires double back to exit',
    (tester) async {
      tester.view.physicalSize = const Size(390, 844);
      tester.view.devicePixelRatio = 1.0;
      addTearDown(tester.view.reset);

      var exitCalls = 0;
      tester.binding.defaultBinaryMessenger.setMockMethodCallHandler(
        SystemChannels.platform,
        (call) async {
          if (call.method == 'SystemNavigator.pop') {
            exitCalls++;
          }
          return null;
        },
      );
      addTearDown(
        () => tester.binding.defaultBinaryMessenger.setMockMethodCallHandler(
          SystemChannels.platform,
          null,
        ),
      );

      final ctrl = _BackTestController(
        const FarlinkAppState(
          snapshot: CoreSnapshot(
            coreLoaded: true,
            local: LocalDeviceState(deviceId: 'self-mobile', platform: 'android'),
            devices: [
              DeviceEntry(
                id: 'pc-1',
                displayName: 'Desktop Alpha',
                online: true,
                presenceKnown: true,
                platform: 'windows',
              ),
            ],
          ),
        ),
      );

      await tester.pumpWidget(
        ProviderScope(
          overrides: [farlinkControllerProvider.overrideWith((_) => ctrl)],
          child: const FarlinkApp(),
        ),
      );
      await tester.pumpAndSettle();

      expect(find.byType(MobileHomeShell), findsOneWidget);
      expect(find.text('可控设备'), findsOneWidget);

      // Navigate My Devices -> All Devices -> Device Detail.
      await tester.tap(find.text('全部设备'));
      await tester.pumpAndSettle();
      expect(find.byType(AllDevicesPage), findsOneWidget);

      await tester.tap(find.text('Desktop Alpha'));
      await tester.pumpAndSettle();
      expect(find.text('快速启动'), findsOneWidget);
      expect(find.byType(AllDevicesPage), findsNothing);

      // First back returns to All Devices instead of exiting.
      expect(await tester.binding.handlePopRoute(), isTrue);
      await tester.pumpAndSettle();
      expect(find.byType(AllDevicesPage), findsOneWidget);
      expect(exitCalls, 0);

      // Second back returns to primary home tab.
      expect(await tester.binding.handlePopRoute(), isTrue);
      await tester.pumpAndSettle();
      expect(find.byType(AllDevicesPage), findsNothing);
      expect(find.text('可控设备'), findsOneWidget);
      expect(exitCalls, 0);

      // Switch to Remote Assist tab, then press back -> returns to tab 0.
      await tester.tap(find.text('远程协助').last);
      await tester.pumpAndSettle();
      expect(await tester.binding.handlePopRoute(), isTrue);
      await tester.pumpAndSettle();
      expect(find.text('可控设备'), findsOneWidget);
      expect(exitCalls, 0);

      // Root first back arms exit and shows confirmation toast.
      expect(await tester.binding.handlePopRoute(), isTrue);
      await tester.pump();
      expect(ctrl.state.latestToast?.title, '再按一次返回退出应用');
      expect(exitCalls, 0);

      // Waiting past timeout disarms exit so back arms again instead of exiting.
      await tester.pump(const Duration(seconds: 3));
      expect(await tester.binding.handlePopRoute(), isTrue);
      await tester.pump();
      expect(exitCalls, 0);

      // Second back within 2s exits the app.
      await tester.binding.handlePopRoute();
      await tester.pump();
      expect(exitCalls, 1);

      // Cancel pending timer cleanly on teardown.
      await tester.pump(const Duration(seconds: 3));
    },
  );

  testWidgets(
    'Mobile ControlDeviceView back disconnects while connecting and prompts when connected',
    (tester) async {
      tester.view.physicalSize = const Size(390, 844);
      tester.view.devicePixelRatio = 1.0;
      addTearDown(tester.view.reset);

      var exitCalls = 0;
      tester.binding.defaultBinaryMessenger.setMockMethodCallHandler(
        SystemChannels.platform,
        (call) async {
          if (call.method == 'SystemNavigator.pop') {
            exitCalls++;
          }
          return null;
        },
      );
      addTearDown(
        () => tester.binding.defaultBinaryMessenger.setMockMethodCallHandler(
          SystemChannels.platform,
          null,
        ),
      );

      final connectingCtrl = _BackTestController(
        const FarlinkAppState(
          snapshot: CoreSnapshot(
            coreLoaded: true,
            local: LocalDeviceState(deviceId: 'self-mobile', platform: 'android'),
          ),
          activeSessionId: 'peer-1',
          sessionOverrides: {
            'peer-1': RemoteSessionState(
              remoteId: 'peer-1',
              displayName: 'Remote Workstation',
              status: 'connecting',
            ),
          },
        ),
      );

      await tester.pumpWidget(
        ProviderScope(
          key: UniqueKey(),
          overrides: [farlinkControllerProvider.overrideWith((_) => connectingCtrl)],
          child: const FarlinkApp(),
        ),
      );
      await tester.pump(const Duration(milliseconds: 120));
      expect(find.byType(ControlDeviceView), findsOneWidget);

      expect(await tester.binding.handlePopRoute(), isTrue);
      await tester.pump(const Duration(milliseconds: 120));
      expect(connectingCtrl.disconnectCalls, 1);
      expect(find.byType(MobileHomeShell), findsOneWidget);
      expect(exitCalls, 0);

      final connectedCtrl = _BackTestController(
        const FarlinkAppState(
          snapshot: CoreSnapshot(
            coreLoaded: true,
            local: LocalDeviceState(deviceId: 'self-mobile', platform: 'android'),
          ),
          activeSessionId: 'peer-2',
          sessionOverrides: {
            'peer-2': RemoteSessionState(
              remoteId: 'peer-2',
              displayName: 'Remote Studio',
              status: 'connected',
            ),
          },
        ),
      );

      await tester.pumpWidget(
        ProviderScope(
          key: UniqueKey(),
          overrides: [farlinkControllerProvider.overrideWith((_) => connectedCtrl)],
          child: const FarlinkApp(),
        ),
      );
      await tester.pump(const Duration(milliseconds: 120));
      expect(find.byType(ControlDeviceView), findsOneWidget);

      expect(await tester.binding.handlePopRoute(), isTrue);
      await tester.pump(const Duration(milliseconds: 200));
      expect(find.text('断开远程连接？'), findsOneWidget);
      expect(connectedCtrl.disconnectCalls, 0);

      await tester.tap(find.text('取消'));
      await tester.pump(const Duration(milliseconds: 200));
      expect(find.text('断开远程连接？'), findsNothing);
      expect(connectedCtrl.disconnectCalls, 0);

      expect(await tester.binding.handlePopRoute(), isTrue);
      await tester.pump(const Duration(milliseconds: 200));
      await tester.tap(find.text('断开'));
      await tester.pump(const Duration(milliseconds: 200));
      expect(connectedCtrl.disconnectCalls, 1);
      expect(exitCalls, 0);
    },
  );
}
