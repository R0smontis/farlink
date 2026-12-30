import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_ffi.dart';
import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/split_home/desktop_core_gate.dart';
import 'package:farlink_app/ui/widgets/home_spinner.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart' show ShadApp;
import 'package:window_manager/window_manager.dart' show WindowCaption;

const _windows = TargetPlatformVariant({TargetPlatform.windows});
const _busy = FarlinkCoreFfi.startProfileBusy;

class _Core extends Fake implements FarlinkCoreFfi {
  _Core(this.result, {this.empty = false});

  final int result;
  final bool empty;
  int disposed = 0;
  int ticks = 0;
  int reads = 0;

  @override
  int start() => result;

  @override
  void dispose() => disposed++;

  @override
  int stateVersion() => 1;

  @override
  void tick({bool lanVisible = false}) => ticks++;

  @override
  String snapshotJson() {
    reads++;
    return empty ? '{}' : '{"state_version":1,"account":{"signed_in":true}}';
  }
}

class _Startup {
  _Startup(this.queue);

  final List<_Core> queue;
  final attempts = <_Core>[];

  FarlinkCoreFfi load() {
    final core = queue.removeAt(0);
    attempts.add(core);
    return core;
  }
}

Future<ProviderContainer> _mount(
  WidgetTester tester,
  FarlinkCoreFfi Function() load,
) async {
  final container = ProviderContainer(
    overrides: [
      farlinkControllerProvider.overrideWith(
        (_) => FarlinkController(
          persistLocalUiPrefs: false,
          desktopCoreForTesting: load,
        ),
      ),
    ],
  );
  addTearDown(container.dispose);
  await tester.pumpWidget(
    UncontrolledProviderScope(
      container: container,
      child: ShadApp(
        theme: buildFarlinkTheme(Brightness.light),
        home: const DesktopCoreGate(child: Text('HOME')),
      ),
    ),
  );
  return container;
}

void main() {
  testWidgets('busy profile recovers without exposing a signed-out home', (
    tester,
  ) async {
    final busy = _Core(_busy);
    final ready = _Core(0);
    final start = _Startup([busy, ready]);
    final container = await _mount(tester, start.load);
    expect(busy.disposed, 1);
    expect(busy.reads, 0);
    expect(find.byType(HomeSpinner), findsOneWidget);
    expect(find.byType(WindowCaption), findsOneWidget);
    expect(find.text('HOME'), findsNothing);
    expect(find.text('重新加载'), findsNothing);
    container.read(farlinkControllerProvider.notifier).retryDesktopCore();
    await tester.pump(const Duration(milliseconds: 199));
    expect(start.attempts.length, 1);
    await tester.pump(const Duration(milliseconds: 1));
    expect(find.text('HOME'), findsOneWidget);
    final snapshot = container.read(farlinkControllerProvider).snapshot;
    expect(snapshot.coreLoaded && snapshot.account.signedIn, isTrue);
    expect(snapshot.coreError, isEmpty);
    expect(snapshot.coreRetryPending, isFalse);
    await tester.pump(const Duration(milliseconds: 120));
    expect(ready.ticks, 2);
    expect(busy.ticks, 0);
    expect(ready.disposed, 0);
  }, variant: _windows);

  testWidgets('bounded retries, manual retry, and no duplicate startup', (
    tester,
  ) async {
    final blocked = List.generate(5, (_) => _Core(_busy));
    final start = _Startup([...blocked, _Core(0)]);
    final container = await _mount(tester, start.load);
    await tester.pump(const Duration(seconds: 15));
    expect(start.attempts.length, 5);
    expect(blocked.every((c) => c.disposed == 1 && c.reads == 0), isTrue);
    expect(find.byType(HomeSpinner), findsNothing);
    expect(find.text('HOME'), findsNothing);
    expect(find.textContaining('设备配置仍被占用'), findsOneWidget);
    await tester.tap(find.text('重新加载'));
    await tester.pump();
    expect(find.text('HOME'), findsOneWidget);
    container.read(farlinkControllerProvider.notifier).retryDesktopCore();
    await tester.pump(const Duration(seconds: 1));
    expect(start.attempts.length, 6);
    expect(
      container.read(farlinkControllerProvider).snapshot.coreLoaded,
      isTrue,
    );
  }, variant: _windows);

  testWidgets('permanent identity errors never loop or fall back to defaults', (
    tester,
  ) async {
    final start = _Startup([
      _Core(FarlinkCoreFfi.startProfileUnavailable),
      _Core(0),
    ]);
    await _mount(tester, start.load);
    await tester.pump(const Duration(seconds: 15));
    expect(find.text('HOME'), findsNothing);
    expect(find.textContaining('配置文件和访问权限'), findsOneWidget);
    expect(start.attempts.length, 1);
    await tester.tap(find.text('重新加载'));
    await tester.pump();
    expect(find.text('HOME'), findsOneWidget);
  }, variant: _windows);

  testWidgets(
    'a loader exception and missing first snapshot stay recoverable',
    (tester) async {
      final empty = _Core(0, empty: true);
      var calls = 0;
      await _mount(tester, () {
        calls++;
        if (calls == 1) throw StateError('sensitive local path');
        return calls == 2 ? empty : _Core(0);
      });
      expect(find.textContaining('sensitive'), findsNothing);
      expect(find.textContaining('无法启动'), findsOneWidget);
      await tester.tap(find.text('重新加载'));
      await tester.pump();
      expect(empty.disposed, 1);
      expect(find.text('HOME'), findsNothing);
      await tester.tap(find.text('重新加载'));
      await tester.pump();
      expect(find.text('HOME'), findsOneWidget);
    },
    variant: _windows,
  );

  testWidgets('disposing during handoff cancels the scheduled attempt', (
    tester,
  ) async {
    final start = _Startup([_Core(_busy), _Core(0)]);
    final ctrl = FarlinkController(
      persistLocalUiPrefs: false,
      desktopCoreForTesting: start.load,
    );
    ctrl.dispose();
    await tester.pump(const Duration(seconds: 10));
    expect(start.attempts.length, 1);
    expect(start.attempts.single.disposed, 1);
  });
}
