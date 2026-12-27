import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/main.dart';
import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/dialogs/file_transfer_dialog.dart';
import 'package:farlink_app/ui/session/control_device_view.dart';
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../tool/preview/controller.dart';
import '../tool/preview/desktop.dart';
import '../tool/preview/files.dart';

void main() {
  test(
    'In-memory copy, new folder, pause, resume and cancel on distinct volumes',
    () {
      int clock = 0;
      final files = PreviewFiles(windows: true, milliseconds: () => clock)
        ..open();
      List<String> names(bool local, [String path = '']) {
        final request = files.list(path, local: local);
        final event = files.poll().events.firstWhere((e) => e.id == request);
        return [
          for (final item in event.result['entries']) item['name'] as String,
        ];
      }

      expect(names(false), isNot(contains('图标资源')));
      files.mkdir(files.localStart, '临时', local: true);
      expect(names(true), contains('临时'));
      files.copy(
        ['${files.localStart}/图标资源'],
        files.remoteStart,
        download: false,
      );
      final task = files.poll().tasks.first;
      files.setPaused(task.id, true);
      clock += 1000;
      expect(files.poll().tasks.first.transferred, 0);
      files.setPaused(task.id, false);
      clock += 1000;
      final result = files.poll();
      expect(result.tasks.first.status, 'completed');
      expect(result.events.single.result['path'], files.remoteStart);
      expect(names(false), contains('图标资源'));
      expect(names(false, '${files.remoteStart}\\图标资源'), contains('预览.png'));
      files.copy(
        ['${files.remoteStart}\\项目备份.7z'],
        files.localStart,
        download: true,
      );
      files.cancel(files.poll().tasks.first.id);
      clock += 100000;
      expect(files.poll().tasks.first.status, 'cancelled');
      expect(names(true), isNot(contains('项目备份.7z')));
    },
  );

  testWidgets('Sending in the real dialog refreshes the visible target pane', (
    tester,
  ) async {
    tester.view.physicalSize = const Size(1120, 780);
    tester.view.devicePixelRatio = 1;
    addTearDown(tester.view.reset);
    int ms = 0;
    final files = PreviewFiles(windows: true, milliseconds: () => ms);
    await tester.pumpWidget(
      ShadApp(
        theme: buildFarlinkTheme(Brightness.light),
        home: FileTransferDialog(
          client: files,
          peerName: '983',
          standaloneWindow: true,
        ),
      ),
    );
    Future<void> tick() async {
      ms += 250;
      await tester.pump(const Duration(milliseconds: 250));
    }

    for (var i = 0; i < 3; i++) {
      await tick();
    }
    final file = find.text('测试清单.md');
    expect(file, findsOneWidget);
    final localX = tester.getCenter(file).dx;
    await tester.tap(file);
    await tester.pump();
    await tester.tap(find.byKey(const ValueKey('ft-send-local')));
    for (var i = 0; i < 4; i++) {
      await tick();
    }
    // The queue may repeat the file name. Require the new right-hand cell.
    expect(
      file.evaluate().any(
        (e) => tester.getCenter(find.byWidget(e.widget)).dx > localX + 300,
      ),
      isTrue,
    );
    await tester.pumpWidget(const SizedBox());
  }, variant: TargetPlatformVariant.only(TargetPlatform.macOS));

  testWidgets('Assistance options and wake affect only preview devices', (
    tester,
  ) async {
    final ctrl = PreviewController();
    final container = ProviderContainer(
      overrides: [farlinkControllerProvider.overrideWith((_) => ctrl)],
    );
    addTearDown(container.dispose);
    FarlinkAppState read() => container.read(farlinkControllerProvider);
    final code = read().snapshot.local.password;
    ctrl.setAllowRemoteAssist(false);
    expect(read().configuredRemoteAssist, isFalse);
    ctrl.setAllowRemoteAssist(true);
    expect(read().configuredRemoteAssist, isTrue);
    expect(ctrl.refreshHostPassword(), isTrue);
    expect(read().snapshot.local.password, isNot(code));
    expect(ctrl.setLanPassword('Demo900'), isTrue);
    expect(read().snapshot.local.lanPassword, 'Demo900');
    final oldOnline = read().snapshot.devices.where((d) => d.online).length;
    ctrl.wakeDevice('');
    expect(
      read().snapshot.devices.where((d) => d.online),
      hasLength(oldOnline),
    );
    final target = read().snapshot.devices.firstWhere((d) => !d.online);
    ctrl.wakeDevice(target.wakeMac);
    expect(
      read().snapshot.devices.where((d) => d.online),
      hasLength(oldOnline + 1),
    );
    expect(ctrl.hasLiveCore, isFalse);
    await tester.pump(const Duration(seconds: 4));
  });

  testWidgets(
    'Windows preview uses local demo files and isolated session settings',
    (tester) async {
      final ctrl = PreviewController(windows: true);
      final provider = ProviderContainer(
        overrides: [farlinkControllerProvider.overrideWith((_) => ctrl)],
      );
      addTearDown(provider.dispose);
      FarlinkAppState read() => provider.read(farlinkControllerProvider);
      await tester.pumpWidget(
        UncontrolledProviderScope(
          container: provider,
          child: const FarlinkApp(popOutSessions: true),
        ),
      );
      await tester.pumpAndSettle();
      expect(ctrl.hasLiveCore, isFalse);
      expect(read().snapshot.local.platform, 'windows');
      ctrl.toggleDemoViewer();
      await tester.pump();
      expect(find.text('本机被控中'), findsOneWidget);
      final viewer = read().snapshot.incomingSessions.single;
      expect(
        ctrl.disconnectIncoming(viewer.remoteId, viewer.ticket + 1),
        isFalse,
      );
      expect(ctrl.disconnectIncoming(viewer.remoteId, viewer.ticket), isTrue);
      expect(ctrl.setOpenAtLogin(false), isTrue);
      expect(read().snapshot.local.preferences.openAtLogin, isFalse);
      expect(
        ctrl.fileTransferClient('120010001').localStart,
        r'C:\Users\Demo\Downloads',
      );

      await tester.pumpAndSettle();
      expect(find.text('本机被控中'), findsNothing);
      final remote = ctrl.fileTransferClient('120010002');
      expect(remote.remoteStart, '/Users/Demo/Desktop');
      expect(ctrl.setRemotePreviewSource('screenshot'), isTrue);
      expect(read().configuredRemotePreviewSource, 'screenshot');
      await tester.pump(const Duration(seconds: 4));
    },
    variant: TargetPlatformVariant.only(TargetPlatform.windows),
  );

  testWidgets(
    'Home, control, and transfer reuse the real views independently',
    (tester) async {
      tester.view.physicalSize = const Size(1120, 700);
      tester.view.devicePixelRatio = 1;
      addTearDown(tester.view.reset);
      final calls = <MethodCall>[];
      final messenger = tester.binding.defaultBinaryMessenger;
      const channel = MethodChannel('cn.farlink.app/native');
      messenger.setMockMethodCallHandler(channel, (call) async {
        calls.add(call);
        return switch (call.method) {
          'openSessionWindow' => 12,
          'openFileTransferWindow' => 16,
          'macGlassSupported' => false,
          _ => null,
        };
      });
      addTearDown(() => messenger.setMockMethodCallHandler(channel, null));
      final ctrl = PreviewController();
      final provider = ProviderContainer(
        overrides: [
          farlinkControllerProvider.overrideWith((_) => ctrl),
          desktopFrameProvider.overrideWithValue(PreviewDesktop(ctrl)),
          sessionDisplayToolProvider.overrideWithValue(ctrl.tool),
        ],
      );
      addTearDown(provider.dispose);
      FarlinkAppState read() => provider.read(farlinkControllerProvider);
      Future<void> show(Widget child) async {
        await tester.pumpWidget(
          UncontrolledProviderScope(container: provider, child: child),
        );
        await tester.pump();
        await tester.pump(const Duration(milliseconds: 100));
      }

      const home = FarlinkApp(popOutSessions: true);
      await show(home);
      await tester.tap(find.text('文件传输'));
      await tester.pump();
      expect(read().fileTransferViewId, 16);
      expect(read().activeSession, null);
      expect(calls.any((c) => c.method == 'openSessionWindow'), isFalse);
      await show(const FarlinkFileTransferApp());
      expect(find.byType(FileTransferDialog), findsOneWidget);
      expect(find.text('图标资源'), findsOneWidget);
      expect(find.text('屏幕录像'), findsOneWidget);
      await show(home);
      await tester.tap(find.text('进入桌面'));
      await tester.pump();
      expect(read().activeSession?.status, 'connecting');
      await tester.pump(const Duration(milliseconds: 800));
      expect(read().sessionViewId, 12);
      expect(read().fileTransferViewId, 16);
      expect(read().activeSession?.isConnected, true);
      await show(const FarlinkSessionApp());
      expect(find.byType(PreviewDesktop), findsOneWidget);
      expect(find.text('控制中心'), findsOneWidget);
      final session = read().activeSession!;
      ctrl.selectSessionDisplay(session, session.displays.next!, ctrl.tool);
      await tester.pump();
      expect(read().activeSession?.selectedDisplay, 1);
      ctrl.changeSessionVirtualDisplay(
        read().activeSession!,
        ctrl.tool,
        create: true,
      );
      await tester.pump();
      expect(read().activeSession?.displays.ownedVirtualKeys.length, 1);
      ctrl.setSessionQuality(qualityPreset: 2, targetFps: 144);
      await tester.pump();
      expect(read().activeSession?.targetFps, 144);
      expect(read().activeSession?.network.receiveFps, 144);
      expect(read().activeSession?.network.rasterFps, 144);
      ctrl.setSessionBitrate(20, custom: true);
      expect(read().activeSession?.network.videoBitrateBps, 17000000);
      ctrl.setSessionBitrate(0);
      expect(read().activeSession?.network.videoBitrateBps, 29600000);
      ctrl.setWatchOnly(true);
      await tester.pump();
      expect(read().activeSession?.watchOnly, true);
      expect(
        calls.any(
          (c) =>
              c.method == 'setSystemKeyCapture' &&
              c.arguments['enabled'] == true,
        ),
        isFalse,
      );
      await show(home);
      final close = ctrl.disconnectActiveSession();
      await tester.pump();
      await tester.pump(const Duration(milliseconds: 65));
      await close;
      expect(read().sessionViewId, null);
      expect(read().fileTransferViewId, 16);
      await show(const FarlinkFileTransferApp());
      expect(find.text('图标资源'), findsOneWidget);
      await show(home);
      final closeFiles = ctrl.closeFileTransferWindow();
      await tester.pump(const Duration(milliseconds: 75));
      await closeFiles;
      expect(read().fileTransferViewId, null);
      await tester.tap(find.text('计算器'));
      await tester.pump();
      await tester.pump(const Duration(milliseconds: 760));
      expect(ctrl.app.value, '计算器');
      await show(const FarlinkSessionApp());
      expect(find.text('应用预览'), findsOneWidget);
      await tester.pumpWidget(const SizedBox());
      final end = ctrl.disconnectActiveSession();
      await tester.pump();
      await tester.pump(const Duration(milliseconds: 80));
      await end;
      await tester.pump(const Duration(seconds: 1));
    },
    variant: TargetPlatformVariant.only(TargetPlatform.macOS),
  );
}
