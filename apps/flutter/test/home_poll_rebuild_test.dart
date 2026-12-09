import 'dart:convert';

import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/main.dart';
import 'package:farlink_app/ui/dialogs/connect_error_dialog.dart';
import 'package:farlink_app/ui/dialogs/connect_dialogs.dart';
import 'package:farlink_app/ui/split_home/all_devices_page.dart';
import 'package:farlink_app/ui/split_home/device_home_page.dart';
import 'package:farlink_app/ui/split_home/favorites_page.dart';
import 'package:farlink_app/ui/split_home/split_home_shell.dart';
import 'package:farlink_app/ui/split_home/split_home_sidebar.dart';
import 'package:farlink_app/ui/split_home/workspace_header.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

class _CountedSnapshot extends CoreSnapshot {
  _CountedSnapshot(CoreSnapshot data, this.onMerge)
    : super(
        coreLoaded: data.coreLoaded,
        stateVersion: data.stateVersion,
        local: data.local,
        devices: data.devices,
        account: data.account,
        sessions: data.sessions,
      );

  final VoidCallback onMerge;

  @override
  List<DeviceEntry> get unifiedDevices {
    onMerge();
    return super.unifiedDevices;
  }
}

class _HomeSnapshotController extends FarlinkController {
  _HomeSnapshotController() : super(autoStartCore: false);

  int version = 0;
  int merges = 0;
  final retries = <(String, String)>[];

  void failConnection() {
    state = state.copyWith(
      pendingError: const ConnectErrorReport(
        targetId: 'peer-0',
        title: 'Test connection failure',
        summary: 'Test connection summary',
        reasons: ['Test reason'],
        isLan: false,
      ),
    );
  }

  @override
  Future<void> connectById({
    required String remoteId,
    required String password,
    bool rememberPassword = false,
    bool viewOnly = false,
  }) async {
    retries.add((remoteId, password));
  }

  void publish({bool online = false, String alias = 'Saved peer 0'}) {
    final snapshot = CoreSnapshot.fromJsonString(
      jsonEncode({
        'state_version': ++version,
        'local': {'device_id': 'self', 'platform': 'windows'},
        'devices': [
          for (var i = 0; i < 100; i++)
            {
              'id': 'peer-$i',
              'display_name': i == 0 ? alias : 'Saved peer $i',
              'platform': 'windows',
              'presence_known': true,
              'online': false,
            },
        ],
        'account': {
          'devices': [
            {
              'device_id': 'peer-0',
              'name': 'Same peer on account',
              'platform': 'macos',
              'online': online,
              'last_seen': version, // Does not affect merged device UI.
            },
          ],
        },
        'sessions': [
          {
            'remote_id': 'another-session',
            'status': 'connected',
            'rtt_ms': version + 0.5,
          },
        ],
      }),
    );
    state = state.copyWith(
      snapshot: _CountedSnapshot(snapshot, () => merges++),
    );
  }
}

void main() {
  testWidgets('home keeps error dismissal and retry behavior', (tester) async {
    tester.view.physicalSize = const Size(1100, 750);
    tester.view.devicePixelRatio = 1;
    addTearDown(tester.view.reset);
    final controller = _HomeSnapshotController()..publish();
    await tester.pumpWidget(
      ProviderScope(
        overrides: [farlinkControllerProvider.overrideWith((_) => controller)],
        child: const FarlinkApp(),
      ),
    );
    await tester.pumpAndSettle();

    controller.failConnection();
    await tester.pumpAndSettle();
    expect(find.text('Test reason'), findsOneWidget);

    // A barrier dismissal leaves the pending report intact. As before, the
    // next snapshot can re-open that report without showing duplicate dialogs.
    await tester.tapAt(const Offset(4, 4));
    await tester.pumpAndSettle();
    expect(find.byType(ConnectErrorDialog), findsNothing);
    controller.publish();
    await tester.pumpAndSettle();
    expect(find.byType(ConnectErrorDialog), findsOneWidget);
    controller.publish();
    await tester.pumpAndSettle();
    expect(find.byType(ConnectErrorDialog), findsOneWidget);

    await tester.tap(find.text('重新输入密码'));
    await tester.pumpAndSettle();
    expect(find.byType(ConnectPasswordDialog), findsOneWidget);
    expect(find.byType(ConnectErrorDialog), findsNothing);
    expect(controller.retries, isEmpty);
    await tester.tap(find.text('取消'));
    await tester.pumpAndSettle();

    controller.failConnection();
    await tester.pumpAndSettle();
    await tester.tap(find.text('重试连接'));
    await tester.pumpAndSettle();
    expect(controller.retries, [('peer-0', '')]);

    controller.failConnection();
    await tester.pumpAndSettle();
    await tester.tap(find.text('关闭'));
    await tester.pumpAndSettle();
    controller.publish();
    await tester.pumpAndSettle();
    expect(find.byType(ConnectErrorDialog), findsNothing);
  });

  testWidgets('idle updates do not rebuild device lists across home sections', (
    tester,
  ) async {
    tester.view.physicalSize = const Size(1100, 750);
    tester.view.devicePixelRatio = 1;
    addTearDown(tester.view.reset);
    final controller = _HomeSnapshotController()..publish();
    await tester.pumpWidget(
      ProviderScope(
        overrides: [farlinkControllerProvider.overrideWith((_) => controller)],
        child: const FarlinkApp(),
      ),
    );
    await tester.pumpAndSettle();

    final counts = <Type, int>{};
    final oldHook = debugOnRebuildDirtyWidget;
    debugOnRebuildDirtyWidget = (element, builtOnce) {
      oldHook?.call(element, builtOnce);
      final type = element.widget.runtimeType;
      counts[type] = (counts[type] ?? 0) + 1;
    };
    addTearDown(() => debugOnRebuildDirtyWidget = oldHook);

    final idleMerges = <int>[];
    Future<List<int>> idle(HomeSection section, Type page) async {
      controller.selectSection(section);
      await tester.pumpAndSettle();
      expect(find.byType(page), findsOneWidget);
      counts.clear();
      final before = controller.merges;
      for (var i = 0; i < 6; i++) {
        controller.publish();
        await tester.pump();
      }
      idleMerges.add(controller.merges - before);
      return [
        for (final type in [
          SplitHomeShell,
          SplitHomeSidebar,
          WorkspaceHeader,
          page,
        ])
          counts[type] ?? 0,
      ];
    }

    final detail = await idle(HomeSection.deviceDetail, DeviceHomePage);
    final all = await idle(HomeSection.allDevices, AllDevicesPage);
    final favorites = await idle(HomeSection.favorites, FavoritesPage);
    expect(find.text('暂无收藏'), findsOneWidget);
    controller.toggleFavorite('peer-0');
    await tester.pumpAndSettle();
    expect(find.text('暂无收藏'), findsNothing);
    expect(
      find.descendant(
        of: find.byType(FavoritesPage),
        matching: find.text('Saved peer 0'),
      ),
      findsOneWidget,
    );

    controller.selectDevice('peer-0');
    await tester.pumpAndSettle();
    expect(find.text('离线'), findsOneWidget);
    final beforePresence = controller.merges;
    controller.publish(online: true);
    await tester.pumpAndSettle();
    expect(find.text('在线'), findsOneWidget);
    final presenceMerges = controller.merges - beforePresence;
    controller.publish(online: true, alias: 'Renamed peer');
    await tester.pumpAndSettle();
    controller.addQuickLaunch('peer-0', 'Pinned command', 'true');
    await tester.pumpAndSettle();
    expect(find.text('Pinned command'), findsOneWidget);
    expect(
      find.descendant(
        of: find.byType(WorkspaceHeader),
        matching: find.text('Renamed peer'),
      ),
      findsOneWidget,
    );

    controller.cycleThemeMode();
    await tester.pumpAndSettle();
    expect(
      ShadTheme.of(tester.element(find.byType(SplitHomeSidebar))).brightness,
      Brightness.dark,
    );

    controller.toggleMyDevicesExpanded();
    await tester.pumpAndSettle();
    expect(
      find.descendant(
        of: find.byType(SplitHomeSidebar),
        matching: find.text('Renamed peer'),
      ),
      findsNothing,
    );
    controller.publish(online: true, alias: 'Renamed again');
    await tester.pumpAndSettle();
    controller.toggleMyDevicesExpanded();
    await tester.pumpAndSettle();
    expect(
      find.descendant(
        of: find.byType(SplitHomeSidebar),
        matching: find.text('Renamed again'),
      ),
      findsOneWidget,
    );

    expect([detail, all, favorites], List.generate(3, (_) => [0, 0, 0, 0]));
    expect(idleMerges, [0, 0, 0]);
    expect(presenceMerges, 1);
  });
}
