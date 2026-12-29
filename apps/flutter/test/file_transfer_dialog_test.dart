import 'dart:convert';
import 'dart:ui' as ui;

import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/core/farlink_ffi.dart';
import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/dialogs/file_transfer_dialog.dart';
import 'package:flutter/foundation.dart';
import 'package:flutter/gestures.dart' show PointerDeviceKind, PointerScrollEvent;
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_svg/flutter_svg.dart' as flutter_svg;
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

class _FileClient implements FarlinkFileTransferClient {
  bool authorized = false;
  bool connected = true;
  bool browserSupported = true;
  int generation = 1;
  int nextId = 1;
  int openCalls = 0;
  String? openError;
  final listings = <({int id, String path, bool local})>[];
  final events = <FarlinkFileBrowserEvent>[];
  final sent = <String>[];
  final copies = <({List<String> paths, String destination, bool download})>[];
  final mkdirs = <({String path, String name, bool local})>[];
  bool pauseSupported = true;
  final pauses = <(int, bool)>[];
  final cancelled = <int>[];
  final cancelledListings = <int>[];
  List<FarlinkFileTransferTask> tasks = [];

  @override
  void open() {
    openCalls++;
    if (openError != null) throw FarlinkFileTransferException(openError!);
    authorized = true;
  }

  @override
  FarlinkFileTransferSnapshot poll() {
    final result = FarlinkFileTransferSnapshot(
      connected: connected,
      authorized: authorized,
      browserSupported: browserSupported,
      pauseSupported: pauseSupported,
      generation: generation,
      tasks: tasks,
      events: List.of(events),
    );
    events.clear();
    return result;
  }

  @override
  int list(String path, {required bool local}) {
    final id = nextId++;
    listings.add((id: id, path: path, local: local));
    return id;
  }

  @override
  int mkdir(String path, String name, {required bool local}) {
    final id = nextId++;
    mkdirs.add((path: path, name: name, local: local));
    return id;
  }

  @override
  void cancelList(int id) => cancelledListings.add(id);
  @override
  void send(String path) => sent.add(path);
  @override
  void copy(List<String> paths, String destination, {required bool download}) =>
      copies.add((paths: paths, destination: destination, download: download));
  @override
  void cancel(int id) => cancelled.add(id);
  @override
  void setPaused(int id, bool paused) => pauses.add((id, paused));

  void directory(int id, String path, List<Map<String, dynamic>> entries) {
    events.add(
      FarlinkFileBrowserEvent(
        id: id,
        result: {
          'ok': true,
          'path': path,
          'parent': path == '@roots'
              ? ''
              : (path.startsWith('/') ? '/' : 'C:\\'),
          'entries': entries,
        },
      ),
    );
  }
}

class _ThumbnailClient extends _FileClient
    implements FarlinkFileThumbnailClient {
  final thumbnailRequests = <({int id, List<String> paths, bool local})>[];

  @override
  int? thumbnails(List<String> paths, {required bool local, int size = 96}) {
    final id = nextId++;
    expect(size, 96);
    thumbnailRequests.add((id: id, paths: List.of(paths), local: local));
    return id;
  }

  void reply(int id, {bool ok = true}) {
    final request = thumbnailRequests.firstWhere((r) => r.id == id);
    events.add(
      FarlinkFileBrowserEvent(
        id: id,
        result: ok
            ? {
                'ok': true,
                'items': [
                  for (final path in request.paths)
                    {'path': path, 'data_b64': '', 'mime': ''},
                ],
              }
            : {'ok': false, 'error': 'invalid_thumbnail'},
      ),
    );
  }
}

Map<String, dynamic> _file(
  String name, {
  bool directory = false,
  bool link = false,
}) => {
  'name': name,
  'directory': directory,
  'size': directory ? 0 : 1024,
  'link': link,
};

Future<void> _pumpDialog(WidgetTester tester, _FileClient client, {
  Map<String, List<double>>? widths,
}) async {
  tester.view.physicalSize = const Size(1200, 1000);
  tester.view.devicePixelRatio = 1;
  addTearDown(tester.view.reset);
  await tester.pumpWidget(
    ShadApp(
      theme: buildFarlinkTheme(Brightness.light),
      home: FileTransferDialog(
        client: client,
        peerName: 'Test peer',
        localName: 'Local Mac',
        initialColumns: widths ?? const {},
        onColumnsChanged: (scope, sizes) => widths?[scope] = sizes,
      ),
    ),
  );
  await tester.pump();
}

Finder _button(Finder child) =>
    find.ancestor(of: child, matching: find.byType(ShadButton));

Finder _send(String side) => find.byKey(ValueKey('ft-send-$side'));

void _expectSend(WidgetTester tester, String side, {required bool enabled, String? label}) {
  final button = _send(side);
  expect(tester.getSize(button), const Size(68, 28));
  expect(tester.getSemantics(button), isSemantics(
    isButton: true, hasEnabledState: true, isEnabled: enabled, isFocusable: enabled,
    hasTapAction: enabled, label: label,
  ));
}

Future<void> _open(WidgetTester tester, _FileClient client) async {
  await tester.pump();
  for (final req in client.listings) {
    if (req.path == '@roots') {
      client.directory(req.id, '@roots', const []);
    } else if (req.local) {
      client.directory(req.id, '/authorized', [_file('local.txt')]);
    } else if (client.browserSupported) {
      client.directory(req.id, r'C:\Users\Peer', [_file('remote.txt')]);
    }
  }
  await tester.pump(const Duration(milliseconds: 250));
}

class _AndroidController extends FarlinkController {
  _AndroidController() : super(autoStartCore: false, mobilePlatformForTesting: 'android');
  late ValueChanged<Map<String, dynamic>> receive;
  String destination = '';
  String download = '';
  bool closed = false;

  @override
  Future<AndroidFileLink?> openAndroidFiles({
    DeviceEntry? device,
    RemoteSessionState? session,
    required String password,
    required bool remember,
    required ValueChanged<Map<String, dynamic>> onEvent,
  }) async {
    receive = onEvent;
    return (independentDevice: session == null ? device : null, command: (action, args) async {
      if (action == 'filesDownload') download = args['path'] as String;
      if (action == 'filesUpload') destination = args['path'] as String;
      return true;
    }, close: () async { closed = true; });
  }
}

void main() {
  test('All eight Windows send assets decode at their native size', () async {
    for (final side in ['local', 'remote']) {
      for (final state in ['normal', 'hover', 'clicked', 'disabled']) {
        final path = 'assets/windows_icons/send_${side}_$state.svg';
        final info = await flutter_svg.vg.loadPicture(flutter_svg.SvgAssetLoader(path), null);
        addTearDown(info.picture.dispose);
        expect(info.size, const Size(68, 28), reason: path);
      }
    }
  });

  test('macOS transfer arrows are bundled as original 2x images', () async {
    for (final arrow in FileTransferArrow.values) {
      final bytes = await rootBundle.load(arrow.assetPath);
      final codec = await ui.instantiateImageCodec(Uint8List.sublistView(bytes));
      addTearDown(codec.dispose);
      final frame = await codec.getNextFrame();
      addTearDown(frame.image.dispose);
      expect(frame.image.width, 32, reason: arrow.assetPath);
      expect(frame.image.height, 32, reason: arrow.assetPath);
    }
  });

  for (final brightness in Brightness.values) {
    testWidgets('Send artwork, hit boxes and directions stay aligned in $brightness', (tester) async {
      tester.view.devicePixelRatio = 1.5;
      tester.view.physicalSize = const Size(1080, 720) * 1.5;
      addTearDown(tester.view.reset);
      final client = _FileClient();
      const locale = Locale.fromSubtags(languageCode: 'zh', scriptCode: 'Hans', countryCode: 'CN');
      await tester.pumpWidget(ShadApp(
        locale: locale, supportedLocales: const [locale],
        theme: buildFarlinkTheme(brightness),
        home: FileTransferDialog(client: client, peerName: 'Peer', standaloneWindow: true,
            defaultQuickDir: '/authorized'),
      ));
      await _open(tester, client);
      final mouse = await tester.createGesture(kind: PointerDeviceKind.mouse);
      await mouse.addPointer();
      final windows = defaultTargetPlatform == TargetPlatform.windows;
      final local = tester.getRect(_send('local'));
      final remote = tester.getRect(_send('remote'));
      expect(remote.left - local.right, 12);
      expect(local.top, remote.top);

      for (final side in ['local', 'remote']) {
        final button = _send(side);
        final bounds = side == 'local' ? local : remote;
        final action = side == 'local' ? '发送到远端' : '发送到本机';
        final artwork = find.descendant(of: button, matching: find.byType(windows ? flutter_svg.SvgPicture : Image));
        void check(String state) {
          final disabled = state == 'disabled';
          _expectSend(tester, side, enabled: !disabled, label: disabled ? action : '$action（已选 1 项）');
          expect(tester.getRect(_send('local')), local);
          expect(tester.getRect(_send('remote')), remote);
          if (windows) {
            final loader = tester.widget<flutter_svg.SvgPicture>(artwork).bytesLoader as flutter_svg.SvgAssetLoader;
            expect(loader.assetName, 'assets/windows_icons/send_${side}_$state.svg');
            expect(loader.colorMapper != null, brightness == Brightness.dark);
            expect(tester.getRect(artwork), bounds);
          } else {
            final arrow = side == 'local'
                ? (disabled ? 'outstop' : 'arrowblue')
                : (disabled ? 'instop' : 'arrowgreen');
            final image = tester.widget<Image>(artwork).image as AssetImage;
            expect(image.assetName, 'assets/home_icons/mac_icon_file_$arrow.png');
            expect(tester.getSize(artwork), const Size.square(16));
            expect(tester.getCenter(artwork).dx > bounds.center.dx, side == 'local');
          }
        }

        check('disabled');
        await tester.tap(button);
        await tester.tap(find.text('$side.txt'));
        await tester.pumpAndSettle();
        check('normal');
        await mouse.moveTo(bounds.center);
        await tester.pumpAndSettle();
        check('hover');
        expect(find.text('$action（已选 1 项）'), findsOneWidget);
        await mouse.down(bounds.center);
        await tester.pump(const Duration(milliseconds: 120));
        check('clicked');
        await mouse.moveTo(Offset.zero);
        await mouse.up();
        await tester.pumpAndSettle();
        check('normal');
        await tester.tap(find.byKey(ValueKey('select-all-$side')));
        await tester.pumpAndSettle();
        check('disabled');
      }
      expect(client.copies, isEmpty);
      await mouse.removePointer();
      await tester.pumpWidget(const SizedBox());
    }, variant: const TargetPlatformVariant({TargetPlatform.windows, TargetPlatform.macOS}));
  }

  testWidgets('Localized send keeps multiple selections out of the layout and accepts the keyboard',
      (tester) async {
    final client = _FileClient();
    await _pumpDialog(tester, client);
    final entries = List.generate(12, (i) => _file('file-$i.txt'));
    for (final request in client.listings) {
      if (request.path == '@roots') {
        client.directory(request.id, '@roots', const []);
      } else {
        client.directory(request.id, request.local ? '/src' : '/dest', entries);
      }
    }
    await tester.pump(const Duration(milliseconds: 250));
    for (final side in ['local', 'remote']) {
      final button = _send(side);
      final before = tester.getRect(button);
      expect(find.descendant(of: button, matching: find.byType(flutter_svg.SvgPicture)), findsNothing);
      await tester.tap(find.byKey(ValueKey('select-all-$side')));
      await tester.pumpAndSettle();
      final destination = side == 'local' ? 'remote' : 'local';
      _expectSend(tester, side, enabled: true, label: 'Send to $destination device (12 selected)');
      expect(tester.getRect(button), before);
      final label = find.descendant(of: button, matching: find.text('Send'));
      Focus.of(tester.element(label)).requestFocus();
      await tester.pumpAndSettle();
      await tester.sendKeyEvent(side == 'local' ? LogicalKeyboardKey.enter : LogicalKeyboardKey.space);
      await tester.pumpAndSettle();
      expect(client.copies.last.paths, hasLength(12));
      expect(client.copies.last.download, side == 'remote');
      _expectSend(tester, side, enabled: false);
      expect(tester.getRect(button), before);
      client.events.add(const FarlinkFileBrowserEvent(id: 0, result: {'ok': true, 'message': 'queued'}));
      await tester.pump(const Duration(milliseconds: 250));
    }
    expect(client.copies, hasLength(2));
    await tester.pumpWidget(const SizedBox());
  }, variant: const TargetPlatformVariant({TargetPlatform.windows, TargetPlatform.macOS, TargetPlatform.linux}));

  testWidgets('Desktop file window dedicates three rows to tasks and all extra height to browsing',
      (tester) async {
    tester.view.devicePixelRatio = 1;
    tester.view.physicalSize = const Size(976, 638);
    addTearDown(tester.view.reset);
    final client = _FileClient()..tasks = [
      for (var id = 1; id <= 7; id++)
        FarlinkFileTransferTask(id: id, name: 'task-$id', size: 100,
            transferred: 17, rateBps: 0, receiving: false, status: 'sending'),
    ];
    await tester.pumpWidget(ShadApp(
      theme: buildFarlinkTheme(Brightness.light),
      home: FileTransferDialog(
        client: client, peerName: '983', standaloneWindow: true,
      ),
    ));
    await _open(tester, client);
    Finder listOf(String text) => find.ancestor(
      of: find.text(text), matching: find.byType(ListView),
    ).first;
    final queue = listOf('task-1');
    final local = listOf('local.txt');
    final remote = listOf('remote.txt');
    final viewport = tester.getRect(queue);
    expect(viewport.height, 122);
    expect(tester.getRect(local).height, greaterThan(210));
    expect(tester.getRect(remote), isNot(tester.getRect(local)));
    expect(tester.getRect(remote).height, tester.getRect(local).height);
    final firstHeight = tester.getRect(local).height;
    expect(tester.getCenter(find.text('task-3')).dy, closeTo(viewport.bottom - 20, 1));
    expect(find.text('task-3').hitTestable(), findsOneWidget);
    expect(find.text('task-4').hitTestable(), findsNothing);
    tester.view.physicalSize = const Size(976, 938);
    await tester.pump();
    expect(tester.getRect(queue).height, viewport.height);
    expect(tester.getRect(local).height, firstHeight + 300);
    expect(tester.getRect(remote).height, firstHeight + 300);
    await tester.drag(queue, const Offset(0, -260));
    await tester.pumpAndSettle();
    expect(find.text('task-7').hitTestable(), findsOneWidget);
    expect(find.text('local.txt').hitTestable(), findsOneWidget);
    await tester.pumpWidget(const SizedBox());
  }, variant: const TargetPlatformVariant({TargetPlatform.macOS, TargetPlatform.windows}));

  testWidgets('Windows file sizes have space for units and Fluent selection toggles once', (tester) async {
    tester.view.devicePixelRatio = 1;
    tester.view.physicalSize = const Size(1027, 673);
    addTearDown(tester.view.reset);
    final client = _FileClient();
    await tester.pumpWidget(ShadApp(
      theme: buildFarlinkTheme(Brightness.light),
      home: FileTransferDialog(client: client, peerName: 'Peer', standaloneWindow: true),
    ));
    await _open(tester, client);
    final size = find.text('1.00 KB').first;
    expect(tester.getSize(size).width, greaterThan(70));
    final check = find.byKey(const ValueKey('check-local:/authorized/local.txt'));
    await tester.tap(check);
    await tester.pumpAndSettle();
    _expectSend(tester, 'local', enabled: true, label: 'Send to remote device (1 selected)');
    await tester.tap(check);
    await tester.pumpAndSettle();
    _expectSend(tester, 'local', enabled: false);
    expect(client.copies, isEmpty);
    await tester.pumpWidget(const SizedBox());
  }, variant: TargetPlatformVariant.only(TargetPlatform.windows));

  testWidgets('Desktop window can resume and pause independent subsets of a mixed queue', (tester) async {
    tester.view.physicalSize = const Size(960, 680);
    tester.view.devicePixelRatio = 1;
    addTearDown(tester.view.reset);
    final client = _FileClient()..tasks = [
      for (final id in [1, 2, 3]) FarlinkFileTransferTask(
        id: id, name: 'item-$id', size: 100, transferred: 20, rateBps: 0,
        receiving: false, status: id == 3 ? 'completed' : 'sending', paused: id == 2),
    ];
    await tester.pumpWidget(ShadApp(
      theme: buildFarlinkTheme(Brightness.light),
      home: FileTransferDialog(client: client, peerName: 'Peer', standaloneWindow: true),
    ));
    await _open(tester, client);
    await tester.tap(find.text('全部开始'));
    await tester.pump();
    await tester.tap(find.text('全部暂停'));
    expect(client.pauses, [(2, false), (1, true)]);
    await tester.pump(const Duration(milliseconds: 110));
    await tester.pumpWidget(const SizedBox());
  }, variant: const TargetPlatformVariant({TargetPlatform.macOS, TargetPlatform.windows}));

  testWidgets('Minimum native window switches panes without losing selection or active controls', (tester) async {
    final client = _FileClient()..tasks = [
      const FarlinkFileTransferTask(id: 75, name: 'a.bin', size: 100, transferred: 51,
          rateBps: 8 * 1024 * 1024, receiving: false, status: 'sending'),
    ];
    tester.view.physicalSize = const Size(464, 278);
    tester.view.devicePixelRatio = 1;
    addTearDown(tester.view.reset);
    await tester.pumpWidget(ShadApp(
      theme: buildFarlinkTheme(Brightness.light),
      home: FileTransferDialog(client: client, peerName: 'Peer', standaloneWindow: true),
    ));
    await _open(tester, client);
    final before = tester.getRect(_send('local'));
    await tester.tap(find.text('local.txt'));
    await tester.pump();
    expect(tester.getRect(_send('local')), before);
    for (final dpr in [1.0, 1.25, 1.5, 2.0]) {
      tester.view.devicePixelRatio = dpr;
      tester.view.physicalSize = const Size(464, 278) * dpr;
      await tester.pump();
      for (final i in [1, 2, 0]) {
        await tester.tap(find.byKey(ValueKey('transfer-pane-$i')));
        await tester.pumpAndSettle();
        expect(tester.takeException(), isNull);
        if (i == 1) expect(find.text('remote.txt'), findsOneWidget);
        if (i == 2) {
          expect(find.text('51% · 1.0 MB/s'), findsOneWidget);
          expect(find.byKey(const ValueKey('task-cancel-75')).hitTestable(), findsOneWidget);
        }
        if (i == 0) {
          _expectSend(tester, 'local', enabled: true, label: 'Send to remote device (1 selected)');
          expect(tester.getRect(_send('local')), before);
        }
      }
    }
    tester.view.physicalSize = const Size(780, 520) * 2;
    await tester.pumpAndSettle();
    expect(find.text('local.txt'), findsOneWidget);
    expect(find.text('remote.txt'), findsOneWidget);
    _expectSend(tester, 'local', enabled: true, label: 'Send to remote device (1 selected)');
    await tester.pumpWidget(const SizedBox());
  }, variant: const TargetPlatformVariant({TargetPlatform.windows, TargetPlatform.macOS}));

  testWidgets('Path edits own paste and select all on both desktop keyboards', (tester) async {
    final client = _FileClient();
    await _pumpDialog(tester, client);
    await _open(tester, client);
    final messenger = tester.binding.defaultBinaryMessenger;
    var pasted = 'C:\\test';
    messenger.setMockMethodCallHandler(SystemChannels.platform, (call) async =>
        call.method == 'Clipboard.getData' ? {'text': pasted} : null);
    addTearDown(() => messenger.setMockMethodCallHandler(SystemChannels.platform, null));
    final input = find.byType(EditableText).first;
    await tester.tap(input);
    await tester.pump();
    for (final mod in [LogicalKeyboardKey.controlLeft, LogicalKeyboardKey.metaLeft, LogicalKeyboardKey.shiftLeft]) {
      pasted = '/files/${mod.keyLabel}';
      await tester.sendKeyDownEvent(LogicalKeyboardKey.controlLeft);
      await tester.sendKeyEvent(LogicalKeyboardKey.keyA);
      await tester.sendKeyUpEvent(LogicalKeyboardKey.controlLeft);
      await tester.sendKeyDownEvent(mod);
      await tester.sendKeyEvent(mod == LogicalKeyboardKey.shiftLeft ? LogicalKeyboardKey.insert : LogicalKeyboardKey.keyV);
      await tester.sendKeyUpEvent(mod);
      await tester.pump();
      expect(tester.widget<EditableText>(input).controller.text, pasted);
      expect(client.sent, isEmpty);
    }
    await tester.pumpWidget(const SizedBox());
  });

  testWidgets('Column drag, double tap and reopening keep three layouts separate', (tester) async {
    final widths = <String, List<double>>{};
    Future<void> show() async {
      final client = _FileClient();
      await _pumpDialog(tester, client, widths: widths);
      await _open(tester, client);
    }
    await show();
    Finder divider(String scope) => find.byKey(ValueKey('divider-$scope-0'));
    double x(String scope) => tester.getCenter(divider(scope)).dx;
    void checkHeaderSpacing() {
      final titles = find.text('修改日期');
      expect(tester.getTopLeft(titles.first).dx - x('local'), closeTo(8, .1));
      expect(tester.getTopLeft(titles.last).dx - x('remote'), closeTo(8, .1));
      expect(tester.getTopLeft(find.text('状态')).dx - x('queue'), closeTo(8, .1));
    }
    checkHeaderSpacing();
    final original = x('local');
    final other = x('remote');
    for (final scope in ['local', 'queue', 'remote']) {
      await tester.drag(divider(scope), const Offset(-54, 0));
      await tester.pumpAndSettle();
      expect(widths.containsKey(scope), isTrue);
      if (scope == 'local') {
        expect(x('local'), lessThan(original));
        expect(x('remote'), other);
      }
    }
    final adjusted = x('local');
    await tester.pumpWidget(const SizedBox());
    await show();
    expect(x('local'), closeTo(adjusted, 1));
    checkHeaderSpacing();
    await tester.tap(divider('local'));
    await tester.pump(const Duration(milliseconds: 60));
    await tester.tap(divider('local'));
    await tester.pumpAndSettle();
    expect(x('local'), isNot(adjusted));
    await tester.pumpWidget(const SizedBox());
  });

  testWidgets('Progress cannot regress or complete ahead of confirmation', (tester) async {
    final client = _FileClient();
    await _pumpDialog(tester, client);
    await _open(tester, client);
    final entry = tester.widget<Semantics>(find.byKey(const ValueKey('local:/authorized/local.txt')));
    for (final bytes in [50, 30, 100]) {
      client.tasks = [FarlinkFileTransferTask(id: 75, name: 'a.bin', size: 100,
          transferred: bytes, rateBps: 8 * 1024 * 1024, receiving: false, status: 'sending')];
      await tester.pump(const Duration(milliseconds: 250));
      await tester.pump(const Duration(milliseconds: 120));
      expect(find.text('${bytes == 100 ? 99 : 50}% · 1.0 MB/s'), findsOneWidget);
      expect(tester.widget<Semantics>(find.byKey(const ValueKey('local:/authorized/local.txt'))), same(entry));
    }
    await tester.pumpWidget(const SizedBox());
  });

  testWidgets('Android opens a Windows directory, targets the current path and saves only completed files', (tester) async {
    tester.view.physicalSize = const Size(360, 720);
    tester.view.devicePixelRatio = 1;
    addTearDown(tester.view.reset);
    final controller = _AndroidController();
    addTearDown(controller.dispose);
    await tester.pumpWidget(ShadApp(
      theme: buildFarlinkTheme(Brightness.light),
      home: Builder(builder: (context) => ShadButton(
        onPressed: () => showAndroidFileTransfer(context, controller,
            device: const DeviceEntry(id: 'windows', displayName: 'Windows')),
        child: const Text('文件传输'),
      )),
    ));
    await tester.tap(find.text('文件传输'));
    await tester.pumpAndSettle();
    final submit = find.byKey(const ValueKey('ft-mobile-submit'));
    final busySize = tester.getSize(submit);
    expect(tester.widget<ShadButton>(submit).enabled, isFalse);
    controller.receive({'listing': jsonEncode({
      'path': r'C:\Users\测试', 'parent': r'C:\Users', 'entries': [
        {'name': '报告.pdf', 'directory': false, 'size': 1024},
      ],
    })});
    await tester.pumpAndSettle();
    expect(tester.widget<ShadButton>(submit).enabled, isTrue);
    expect(tester.getSize(submit), busySize);
    await tester.tap(find.text('发送文件到此目录'));
    await tester.pump();
    expect(tester.widget<ShadButton>(submit).enabled, isFalse);
    expect(tester.getSize(submit), busySize);
    expect(controller.destination, r'C:\Users\测试');
    controller.receive({'message': '已取消选择'});
    await tester.pumpAndSettle();
    await tester.tap(find.text('报告.pdf'));
    expect(controller.download, r'C:\Users\测试\报告.pdf');
    controller.receive({'name': '报告.pdf', 'progress': 0.5});
    await tester.pump();
    expect(find.text('保存到手机'), findsNothing);
    controller.receive({'message': '已接收', 'readyToSave': true});
    await tester.pumpAndSettle();
    expect(find.text('保存到手机'), findsOneWidget);
    expect(tester.getSize(submit), busySize);
    await tester.binding.handlePopRoute();
    await tester.pumpAndSettle();
    expect(controller.closed, isTrue);
  });
  testWidgets('both root menus and address bars use the local computer icon', (
    tester,
  ) async {
    final client = _FileClient();
    await _pumpDialog(tester, client);
    await tester.pump();
    const icon =
        'iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mNk+A8AAQUBAScY42YAAAAASUVORK5CYII=';
    final roots = client.listings.firstWhere((r) => r.path == '@roots' && r.local);
    for (final req in client.listings) {
      if (req.id == roots.id) continue;
      if (req.path == '@roots') {
        client.events.add(FarlinkFileBrowserEvent(id: req.id, result: const {
          'ok': true, 'entries': [], 'computer_icon_b64': 'invalid',
        }));
      } else {
        client.directory(req.id, req.path.isEmpty ? '/home' : req.path, []);
      }
    }
    await tester.pump(const Duration(milliseconds: 250));
    final icons = find.byWidgetPredicate(
      (w) => w is Image && w.image is MemoryImage &&
          base64Encode((w.image as MemoryImage).bytes) == icon,
    );
    final arrows = find.byIcon(LucideIcons.chevronsUpDown);
    await tester.tap(arrows.last);
    await tester.pumpAndSettle();
    expect(icons, findsNothing);
    client.events.add(FarlinkFileBrowserEvent(id: roots.id, result: const {
      'ok': true, 'entries': [], 'computer_icon_b64': icon,
    }));
    await tester.pump(const Duration(milliseconds: 250));
    await tester.pump();
    expect(icons, findsOneWidget);
    await tester.tap(find.text('此电脑'));
    await tester.pump();
    expect(client.listings.last.path, '@roots');
    expect(client.listings.last.local, isFalse);
    client.directory(client.listings.last.id, '@roots', []);
    await tester.pump(const Duration(milliseconds: 250));
    await tester.pumpAndSettle();
    expect(icons, findsOneWidget);
    expect(find.text('此电脑'), findsOneWidget);
    expect(find.text('@roots'), findsNothing);
    await tester.tap(find.bySemanticsLabel('刷新').last);
    await tester.pump();
    expect(client.listings.last.path, '@roots');
    await tester.tap(arrows.first);
    await tester.pumpAndSettle();
    expect(icons, findsNWidgets(2));
    await tester.pumpWidget(const SizedBox());
  });

  testWidgets('open quick access uses the same arriving thumbnail as its shortcut', (tester) async {
    final client = _ThumbnailClient()..browserSupported = false;
    await _pumpDialog(tester, client);
    await tester.pump();
    const path = '/authorized/Desktop';
    for (final req in client.listings.where((r) => r.local)) {
      if (req.path == '@quick_access') {
        client.directory(req.id, req.path, [
          {'name': 'Desktop', 'path': path, 'kind': 'desktop'},
        ]);
      } else {
        client.directory(req.id, req.path == '@roots' ? '@roots' : '/authorized', []);
      }
    }
    await tester.pump(const Duration(milliseconds: 250));
    await tester.tap(find.byIcon(LucideIcons.chevronsUpDown).first);
    await tester.pumpAndSettle();
    final batch = client.thumbnailRequests.firstWhere((r) => r.paths.contains(path));
    client.events.add(FarlinkFileBrowserEvent(id: batch.id, result: {
      'ok': true,
      'items': [
        {'path': path, 'data_b64': 'iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mNk+A8AAQUBAScY42YAAAAASUVORK5CYII='},
      ],
    }));
    await tester.pump(const Duration(milliseconds: 250));
    await tester.pump();
    expect(find.byWidgetPredicate((w) => w is Image && w.width == 18), findsNWidgets(2));
    expect(client.thumbnailRequests.where((r) => r.paths.contains(path)), hasLength(1));
    await tester.pumpWidget(const SizedBox());
  });

  testWidgets('Thumbnails follow the rows on screen in chained batches, folders included', (
    tester,
  ) async {
    final client = _ThumbnailClient()..browserSupported = false;
    await _pumpDialog(tester, client);
    await tester.pump();
    final listing = client.listings.firstWhere(
      (r) => r.local && !r.path.startsWith('@'),
    );
    client.directory(listing.id, '/pics', [
      _file('folder', directory: true),
      for (var i = 0; i < 400; i++) _file('p$i.png'),
    ]);
    await tester.pump(const Duration(milliseconds: 250));

    // Two bounded batches in flight, preloading the whole
    // directory automatically with visible rows prioritized first.
    Future<void> serve(int from) async {
      for (var served = from; served < client.thumbnailRequests.length; served++) {
        expect(client.thumbnailRequests.length - served, inInclusiveRange(1, 2));
        expect(client.thumbnailRequests[served].paths.length, inInclusiveRange(1, 32));
        client.reply(client.thumbnailRequests[served].id);
        await tester.pump(const Duration(milliseconds: 250));
      }
    }

    expect(client.thumbnailRequests, hasLength(2));
    await serve(0);
    List<String> asked() => [for (final r in client.thumbnailRequests) ...r.paths];
    final all = asked();
    expect(all.toSet(), hasLength(all.length));
    expect(all.any((p) => p.endsWith('folder')), isTrue);
    expect(all.any((p) => p.endsWith('p0.png')), isTrue);
    expect(all, contains('/pics'));
    expect(all.length, equals(402));

    await tester.pumpWidget(const SizedBox());
  });

  testWidgets('standalone navigation is borderless and idle polls keep the rows intact',
      (tester) async {
    tester.view.physicalSize = const Size(1100, 760);
    tester.view.devicePixelRatio = 1;
    addTearDown(tester.view.reset);
    final client = _FileClient();
    await tester.pumpWidget(ShadApp(
      theme: buildFarlinkTheme(Brightness.light),
      home: FileTransferDialog(client: client, peerName: 'Peer', standaloneWindow: true),
    ));
    await _open(tester, client);
    expect(find.text('关闭窗口'), findsNothing);
    final back = tester.widget<Icon>(find.byIcon(LucideIcons.chevronLeft).first);
    final refresh = tester.widget<Icon>(find.byIcon(LucideIcons.rotateCw).first);
    expect(back.color, isNot(refresh.color));
    for (final glyph in [LucideIcons.chevronLeft, LucideIcons.chevronUp,
        LucideIcons.rotateCw]) {
      final button = tester.widget<ShadButton>(_button(find.byIcon(glyph).first));
      expect(button.onPressed == null, glyph == LucideIcons.chevronLeft);
      expect(button.backgroundColor, const Color(0x00000000));
    }
    final mkdir = tester.widget<ShadButton>(_button(find.bySemanticsLabel('新建文件夹').first));
    expect(mkdir.backgroundColor, const Color(0x00000000));
    expect(mkdir.enabled, isTrue);
    expect(find.byIcon(LucideIcons.chevronRight), findsNothing);
    final row = tester.widget(find.text('local.txt'));
    await tester.pump(const Duration(milliseconds: 300));
    expect(tester.widget(find.text('local.txt')), same(row));
    client.authorized = false;
    await tester.pump(const Duration(milliseconds: 300));
    expect(find.text('local.txt'), findsNothing);
    await tester.pumpWidget(const SizedBox());
  });

  testWidgets('desktop selection is immediate, supports ranges and skips links', (tester) async {
    final client = _FileClient();
    await _pumpDialog(tester, client);
    await tester.pump();
    final listing = client.listings.firstWhere((r) => r.local && !r.path.startsWith('@'));
    client.directory(listing.id, '/src', [
      _file('a.txt'), _file('b.txt'), _file('c.txt', link: true), _file('d.txt'),
    ]);
    await tester.pump(const Duration(milliseconds: 250));
    bool selected(String name) => tester.widget<Semantics>(
        find.byKey(ValueKey('local:/src/$name'))).properties.selected!;
    final all = find.byKey(const ValueKey('select-all-local'));
    final checkA = find.byKey(const ValueKey('check-local:/src/a.txt'));
    final mac = defaultTargetPlatform == TargetPlatform.macOS;
    await tester.tap(find.text('a.txt'));
    await tester.pump();
    expect(selected('a.txt'), isTrue);
    expect(find.descendant(of: all, matching: find.byIcon(LucideIcons.minus)), findsOneWidget);
    expect(find.descendant(of: checkA, matching: find.byIcon(LucideIcons.check)),
        findsOneWidget);
    await tester.sendKeyDownEvent(LogicalKeyboardKey.shiftLeft);
    await tester.tap(find.text('d.txt'));
    await tester.sendKeyUpEvent(LogicalKeyboardKey.shiftLeft);
    await tester.pump();
    expect(selected('b.txt'), isTrue);
    expect(selected('c.txt'), isFalse);
    expect(selected('d.txt'), isTrue);
    expect(find.descendant(of: all, matching: find.byIcon(LucideIcons.check)), findsOneWidget);
    final modifier = mac ? LogicalKeyboardKey.metaLeft : LogicalKeyboardKey.controlLeft;
    await tester.sendKeyDownEvent(modifier);
    await tester.tap(find.text('b.txt'));
    await tester.sendKeyUpEvent(modifier);
    await tester.pump();
    expect(selected('a.txt'), isTrue);
    expect(selected('b.txt'), isFalse);
    await tester.tap(checkA);
    await tester.pump();
    expect(selected('a.txt'), isFalse);
    expect(selected('d.txt'), isTrue);
    await tester.tap(all);
    await tester.pump();
    expect(selected('a.txt'), isTrue);
    expect(selected('c.txt'), isFalse);
    await tester.tap(all);
    await tester.pump();
    expect(selected('a.txt'), isFalse);
    expect(selected('d.txt'), isFalse);
    await tester.tap(find.byKey(const ValueKey('invert-local')));
    await tester.pump();
    expect(selected('a.txt'), isTrue);
    expect(selected('c.txt'), isFalse);
    await tester.sendKeyDownEvent(modifier);
    await tester.sendKeyEvent(LogicalKeyboardKey.keyI);
    await tester.pump();
    expect(selected('a.txt'), isFalse);
    await tester.sendKeyEvent(LogicalKeyboardKey.keyA);
    await tester.sendKeyUpEvent(modifier);
    await tester.pump();
    expect(selected('a.txt'), isTrue);
    expect(selected('c.txt'), isFalse);
    await tester.pumpWidget(const SizedBox());
  }, variant: const TargetPlatformVariant({TargetPlatform.windows, TargetPlatform.macOS}));

  testWidgets('A folder is selected by its first tap and opened by a double tap', (
    tester,
  ) async {
    final client = _FileClient()..browserSupported = false;
    await _pumpDialog(tester, client);
    await tester.pump();
    final listing = client.listings.firstWhere(
      (r) => r.local && !r.path.startsWith('@'),
    );
    client.directory(listing.id, '/pics', [_file('folder', directory: true)]);
    await tester.pump(const Duration(milliseconds: 250));
    bool? selected() => tester
        .widget<Semantics>(
          find.byWidgetPredicate(
            (w) => w is Semantics && w.properties.label == '文件夹 folder',
          ),
        )
        .properties
        .selected;

    // No frame of double-tap waiting passes before the selection shows.
    await tester.tap(find.text('folder'));
    await tester.pump();
    expect(selected(), isTrue);

    final listed = client.listings.length;
    await tester.pump(const Duration(seconds: 1));
    await tester.tap(find.text('folder'));
    await tester.pump(const Duration(milliseconds: 60));
    await tester.tap(find.text('folder'));
    await tester.pump();
    expect(client.listings, hasLength(listed + 1));
    expect(client.listings.last.path, endsWith('folder'));
    await tester.pumpWidget(const SizedBox());
  });

  testWidgets('A failed thumbnail batch ends the chain instead of retrying', (
    tester,
  ) async {
    final client = _ThumbnailClient()..browserSupported = false;
    await _pumpDialog(tester, client);
    await tester.pump();
    final listing = client.listings.firstWhere(
      (r) => r.local && !r.path.startsWith('@'),
    );
    client.directory(listing.id, '/pics', [
      for (var i = 0; i < 40; i++) _file('p$i.png'),
    ]);
    await tester.pump(const Duration(milliseconds: 250));
    for (final batch in client.thumbnailRequests) {
      client.reply(batch.id, ok: false);
    }
    await tester.pump(const Duration(milliseconds: 250));
    await tester.pump(const Duration(milliseconds: 250));
    expect(client.thumbnailRequests, hasLength(2));
    await tester.pumpWidget(const SizedBox());
  });

  testWidgets('File window waits for admission without retrying a permission denial', (tester) async {
    final client = _FileClient()..openError = 'session_pending';
    await _pumpDialog(tester, client);
    expect(find.textContaining('允许本次连接'), findsNothing);
    expect(client.listings, isEmpty);
    client.openError = null;
    await tester.pump(const Duration(milliseconds: 55));
    expect(client.openCalls, 2);
    expect(client.listings, isNotEmpty);
    await tester.pumpWidget(const SizedBox());
    final denied = _FileClient()..openError = 'session_not_allowed';
    await _pumpDialog(tester, denied);
    await tester.pump(const Duration(seconds: 2));
    expect(denied.openCalls, 1);
    expect(denied.listings, isEmpty);
    expect(find.textContaining('未获得文件传输权限'), findsOneWidget);
    await tester.pumpWidget(const SizedBox());
  });

  testWidgets('The first listing page is visible while the final result is pending', (tester) async {
    final client = _FileClient();
    await _pumpDialog(tester, client);
    final id = client.listings.first.id;
    client.events.add(FarlinkFileBrowserEvent(id: id, result: {
      'loading': true, 'path': '/files', 'entries': [_file('first.jpg')],
    }));
    await tester.pump(const Duration(milliseconds: 20));
    expect(find.text('first.jpg'), findsOneWidget);
    client.directory(id, '/files', [_file('first.jpg'), _file('last.jpg')]);
    await tester.pump(const Duration(milliseconds: 20));
    expect(find.text('last.jpg'), findsOneWidget);
    await tester.pumpWidget(const SizedBox());
  });

  testWidgets('Interactive session file transfer auto-opens immediately without extra consent prompt', (
    tester,
  ) async {
    final client = _FileClient();
    await _pumpDialog(tester, client);
    await _open(tester, client);
    expect(client.openCalls, 1);
    expect(find.text('Local Mac'), findsOneWidget);
    expect(find.text('Test peer'), findsOneWidget);
    expect(find.text('本机'), findsOneWidget);
    expect(find.text('远端'), findsOneWidget);
    expect(find.text('local.txt'), findsOneWidget);
    await tester.pumpWidget(const SizedBox());
  });

  testWidgets(
    'Chooser sends only selected paths and fetches to confirmed local directory',
    (tester) async {
      final client = _FileClient();
      await _pumpDialog(tester, client);
      await _open(tester, client);
      _expectSend(tester, 'local', enabled: false);
      final disabledRect = tester.getRect(_send('local'));
      expect(tester.widget<ShadButton>(_button(find.text('全部取消'))).enabled, isFalse);
      expect(tester.widget<ShadButton>(_button(find.text('删除已结束'))).enabled, isFalse);
      await tester.tap(find.text('local.txt'));
      await tester.pumpAndSettle();
      _expectSend(tester, 'local', enabled: true);
      expect(tester.getRect(_send('local')), disabledRect);
      await tester.tap(find.byKey(const ValueKey('ft-send-local')));
      await tester.pump();
      final upload = client.copies.single;
      expect(upload.paths, ['/authorized/local.txt']);
      expect(upload.destination, r'C:\Users\Peer');
      expect(upload.download, isFalse);

      client.events.add(
        const FarlinkFileBrowserEvent(
          id: 0,
          result: {'ok': true, 'message': 'queued'},
        ),
      );
      await tester.pump(const Duration(milliseconds: 250));
      await tester.tap(find.text('remote.txt'));
      await tester.pump();
      await tester.tap(find.byKey(const ValueKey('ft-send-remote')));
      await tester.pump();
      final download = client.copies.last;
      expect(download.paths, [r'C:\Users\Peer\remote.txt']);
      expect(download.destination, '/authorized');
      expect(download.download, isTrue);
      expect(client.sent, isEmpty);
      await tester.pumpWidget(const SizedBox());
    },
  );

  testWidgets('Drag copies either pane into the opposite current directory', (tester) async {
    final client = _FileClient();
    await _pumpDialog(tester, client);
    await _open(tester, client);

    Future<void> drag(String name, String target) async {
      final start = tester.getCenter(find.text(name));
      final to = tester.getCenter(find.byKey(ValueKey(target)));
      await tester.dragFrom(start, to - start);
      await tester.pump();
    }

    await drag('local.txt', 'file-drop-local');
    expect(client.copies, isEmpty);
    await drag('local.txt', 'file-drop-remote');
    expect(client.copies.single.paths, ['/authorized/local.txt']);
    expect(client.copies.single.destination, r'C:\Users\Peer');
    expect(client.copies.single.download, isFalse);
    client.events.add(const FarlinkFileBrowserEvent(
      id: 0, result: {'ok': true, 'message': 'queued'},
    ));
    await tester.pump(const Duration(milliseconds: 250));
    await drag('remote.txt', 'file-drop-local');
    expect(client.copies.last.paths, [r'C:\Users\Peer\remote.txt']);
    expect(client.copies.last.destination, '/authorized');
    expect(client.copies.last.download, isTrue);
    await tester.pumpWidget(const SizedBox());
  });

  testWidgets(
    'Peer directory denial never falls back to default send destination',
    (tester) async {
      final client = _FileClient();
      await _pumpDialog(tester, client);
      await _open(tester, client);
      await tester.tap(find.bySemanticsLabel('刷新').last);
      await tester.pump();
      client.events.add(
        FarlinkFileBrowserEvent(
          id: client.listings.last.id,
          result: {'ok': false, 'error': 'browser_not_open'},
        ),
      );
      await tester.pump(const Duration(milliseconds: 250));
      await tester.tap(find.text('local.txt'));
      await tester.pump();
      _expectSend(tester, 'local', enabled: false);
      expect(find.textContaining('对方尚未打开并授权'), findsOneWidget);
      expect(client.sent, isEmpty);
      expect(client.copies, isEmpty);
      await tester.pumpWidget(const SizedBox());
    },
  );

  testWidgets(
    'Legacy peers use real file enqueue without advertising fetch or folder copy',
    (tester) async {
      final client = _FileClient()..browserSupported = false;
      await _pumpDialog(tester, client);
      await _open(tester, client);
      expect(find.text('对方仅支持旧版文件协议'), findsOneWidget);
      _expectSend(tester, 'remote', enabled: false);
      await tester.tap(find.text('local.txt'));
      await tester.pump();
      await tester.tap(find.byKey(const ValueKey('ft-send-local')));
      await tester.pump();
      expect(client.sent, ['/authorized/local.txt']);
      expect(client.copies, isEmpty);
      await tester.tap(find.bySemanticsLabel('刷新').first);
      await tester.pump();
      client.directory(client.listings.last.id, '/authorized', [
        _file('folder', directory: true),
      ]);
      await tester.pump(const Duration(milliseconds: 250));
      await tester.tap(find.text('folder'));
      await tester.pump(const Duration(milliseconds: 100));
      _expectSend(tester, 'local', enabled: false);
      await tester.pumpWidget(const SizedBox());
      await tester.pump(const Duration(milliseconds: 100));
    },
  );

  testWidgets(
    'Real task snapshot drives progress, cancellation and clear finished',
    (tester) async {
      final client = _FileClient();
      await _pumpDialog(tester, client);
      await _open(tester, client);
      client.tasks = [
        const FarlinkFileTransferTask(
          id: 42,
          name: 'incoming.bin',
          size: 100,
          transferred: 25,
          rateBps: 800,
          receiving: true,
          status: 'receiving',
          localPath: '/authorized/incoming.bin',
        ),
        const FarlinkFileTransferTask(
          id: 43,
          name: 'done.bin',
          size: 2048,
          transferred: 2048,
          rateBps: 0,
          receiving: false,
          status: 'completed',
          localPath: '/authorized/done.bin',
        ),
      ];
      await tester.pump(const Duration(milliseconds: 250));
      expect(find.text('已传输 1 个文件'), findsOneWidget);
      expect(
        tester.widget<ShadProgress>(find.byType(ShadProgress)).value,
        0.25,
      );
      await tester.tap(find.byKey(const ValueKey('task-cancel-42')));
      await tester.pump();
      expect(client.cancelled, [42]);
      expect(find.text('取消中'), findsOneWidget);
      expect(tester.widget<ShadButton>(find.byKey(const ValueKey('task-cancel-42'))).enabled, isFalse);
      client.events.add(const FarlinkFileBrowserEvent(id: 0,
          result: {'ok': false, 'error': 'already_finished', 'cancel_id': 42}));
      await tester.pump(const Duration(milliseconds: 120));
      expect(find.text('取消中'), findsNothing);
      expect(tester.widget<ShadButton>(find.byKey(const ValueKey('task-cancel-42'))).enabled, isTrue);

      await tester.tap(find.text('删除已结束'));
      await tester.pump();
      expect(find.text('done.bin'), findsNothing);
      expect(find.text('incoming.bin'), findsOneWidget);

      client.connected = false;
      client.authorized = false;
      client.generation++;
      await tester.pump(const Duration(milliseconds: 250));
      expect(
        tester.widget<ShadButton>(find.byKey(const ValueKey('task-cancel-42'))).onPressed,
        isNull,
      );
      _expectSend(tester, 'local', enabled: false);
      expect(find.textContaining('授权已失效'), findsOneWidget);
      await tester.pumpWidget(const SizedBox());
    },
  );

  testWidgets('Same peer reconnect cannot reuse the open chooser grant', (
    tester,
  ) async {
    final client = _FileClient();
    await _pumpDialog(tester, client);
    await _open(tester, client);
    expect(find.text('local.txt'), findsOneWidget);
    await tester.tap(find.bySemanticsLabel('刷新').last);
    await tester.pump();
    final stale = client.listings.last.id;

    client.generation++;
    client.directory(stale, '/old', [_file('stale.txt')]);
    await tester.pump(const Duration(milliseconds: 250));
    expect(find.text('stale.txt'), findsNothing);
    expect(find.text('local.txt'), findsNothing);
    expect(find.textContaining('授权已失效'), findsOneWidget);
    _expectSend(tester, 'local', enabled: false);
    expect(client.openCalls, 1);
    await tester.pumpWidget(const SizedBox());
  });

  testWidgets('Delayed replies cannot replace a newly chosen local directory', (
    tester,
  ) async {
    final client = _FileClient()..browserSupported = false;
    await _pumpDialog(tester, client);
    await _open(tester, client);
    await tester.tap(find.bySemanticsLabel('刷新').first);
    await tester.pump();
    final stale = client.listings.last.id;
    await tester.tap(find.byIcon(LucideIcons.chevronsUpDown).first);
    await tester.pumpAndSettle();
    await tester.tap(find.text('此电脑'));
    await tester.pump();
    final current = client.listings.last.id;
    client.directory(current, '/fresh', [_file('fresh.txt')]);
    client.directory(stale, '/old', [_file('stale.txt')]);
    await tester.pump(const Duration(milliseconds: 250));
    expect(find.text('fresh.txt'), findsOneWidget);
    expect(find.text('stale.txt'), findsNothing);
    expect(client.cancelledListings, contains(stale));
    await tester.pumpWidget(const SizedBox());
  });

  testWidgets('New folder button creates directory via client.mkdir', (
    tester,
  ) async {
    final client = _FileClient();
    await _pumpDialog(tester, client);
    await _open(tester, client);
    await tester.tap(find.bySemanticsLabel('新建文件夹').first);
    await tester.pumpAndSettle();
    final create = _button(find.text('创建'));
    expect(tester.widget<ShadButton>(create).enabled, isFalse);
    await tester.enterText(find.byType(EditableText).last, 'NewSub');
    await tester.pump();
    expect(tester.widget<ShadButton>(create).enabled, isTrue);
    await tester.tap(find.text('创建'));
    await tester.pump();
    expect(client.mkdirs.single.path, '/authorized');
    expect(client.mkdirs.single.name, 'NewSub');
    expect(client.mkdirs.single.local, isTrue);
    await tester.pumpWidget(const SizedBox());
  });

  testWidgets('queue operations use the selected IDs, range anchor and task state', (tester) async {
    final client = _FileClient();
    await _pumpDialog(tester, client);
    await _open(tester, client);
    FarlinkFileTransferTask task(int id, String status, {bool paused = false}) =>
        FarlinkFileTransferTask(id: id, name: 'task-$id', size: 100,
          transferred: 40, rateBps: 0, receiving: status == 'receiving',
          status: status, paused: paused);
    client.tasks = [
      task(101, 'sending'), task(102, 'receiving'), task(103, 'completed'), task(104, 'queued'),
    ];
    await tester.pump(const Duration(milliseconds: 300));
    Finder byKey(String key) => find.byKey(ValueKey(key));
    bool enabled(String key) => tester.widget<ShadButton>(byKey(key)).enabled;
    for (final action in ['pause', 'cancel', 'delete']) {
      for (final suffix in ['101', '103', 'batch']) {
        final button = tester.widget<ShadButton>(byKey('task-$action-$suffix'));
        expect(button.decoration, ShadDecoration.none);
        expect(button.shadows, isEmpty);
        expect(button.backgroundColor, const Color(0x00000000));
        expect(button.hoverBackgroundColor, const Color(0x00000000));
        expect(button.pressedBackgroundColor, const Color(0x00000000));
        if (!button.enabled) {
          expect(button.foregroundColor, FarlinkTokens.light.textSecondary);
        } else {
          expect(button.foregroundColor, isNot(FarlinkTokens.light.textSecondary));
        }
      }
    }
    expect(enabled('task-delete-101'), isFalse);
    expect(enabled('task-pause-103'), isFalse);
    expect(enabled('task-cancel-103'), isFalse);
    expect(enabled('task-delete-103'), isTrue);
    await tester.tap(byKey('task-delete-101'));
    await tester.pump();
    expect(find.text('已选 1 项'), findsNothing);
    await tester.tap(find.text('task-101'));
    await tester.sendKeyDownEvent(LogicalKeyboardKey.shiftLeft);
    await tester.tap(find.text('task-103'));
    await tester.sendKeyUpEvent(LogicalKeyboardKey.shiftLeft);
    await tester.pump();
    expect(find.text('已选 3 项'), findsOneWidget);
    await tester.tap(byKey('task-pause-batch'));
    expect(client.pauses, [(101, true), (102, true)]);
    await tester.pump();
    await tester.tap(byKey('invert-tasks'));
    await tester.pump();
    expect(find.text('已选 1 项'), findsOneWidget);
    for (final modifier in [LogicalKeyboardKey.controlLeft, LogicalKeyboardKey.metaLeft]) {
      await tester.sendKeyDownEvent(modifier);
      await tester.tap(find.text('task-102'));
      await tester.sendKeyUpEvent(modifier);
      await tester.pump();
      expect(find.text(modifier == LogicalKeyboardKey.controlLeft ? '已选 2 项' : '已选 1 项'), findsOneWidget);
    }
    await tester.tap(byKey('task-cancel-batch'));
    expect(client.cancelled, [104]);
    await tester.pump();
    await tester.sendKeyDownEvent(LogicalKeyboardKey.metaLeft);
    await tester.sendKeyEvent(LogicalKeyboardKey.keyA);
    await tester.sendKeyUpEvent(LogicalKeyboardKey.metaLeft);
    await tester.pump();
    expect(find.text('已选 4 项'), findsOneWidget);
    await tester.tap(byKey('task-delete-batch'));
    await tester.pump();
    expect(find.text('task-103'), findsNothing);
    expect(find.text('task-104'), findsOneWidget);
    await tester.tap(byKey('select-all-tasks'));
    await tester.pump();
    client.tasks = [task(102, 'receiving', paused: true), task(101, 'cancelling')];
    await tester.pump(const Duration(milliseconds: 300));
    expect(find.text('已暂停 · 40%'), findsOneWidget);
    expect(enabled('task-delete-101'), isFalse);
    await tester.tap(byKey('task-resume-102'));
    expect(client.pauses.last, (102, false));
    await tester.pump();
    client.pauseSupported = false;
    client.tasks = [task(102, 'receiving')];
    await tester.pump(const Duration(milliseconds: 300));
    expect(enabled('task-pause-102'), isFalse);
    expect(enabled('task-cancel-102'), isTrue);
    await tester.pumpWidget(const SizedBox());
  }, variant: const TargetPlatformVariant({TargetPlatform.windows, TargetPlatform.macOS}));

  testWidgets('last transfer paths respect opt-out, defaults and invalid directories', (tester) async {
    tester.view.physicalSize = const Size(1150, 830);
    tester.view.devicePixelRatio = 1;
    addTearDown(tester.view.reset);
    final changes = <(String?, String?)>[];
    bool remember = true;
    Future<_FileClient> show({String defaultDir = ''}) async {
      final client = _FileClient();
      await tester.pumpWidget(ShadApp(
        theme: buildFarlinkTheme(Brightness.light),
        home: FileTransferDialog(
          key: UniqueKey(), client: client, peerName: 'Test',
          initialLocalPath: '/old', initialRemotePath: '/peer',
          defaultQuickDir: defaultDir, rememberPaths: remember,
          onRememberPathsChanged: (value) => remember = value,
          onPathsChanged: ({String? localPath, String? remotePath}) =>
              changes.add((localPath, remotePath)),
        ),
      ));
      await tester.pump();
      return client;
    }
    final client = await show();
    expect(client.listings.first.path, '/old');
    expect(client.listings.firstWhere((r) => !r.local).path, '/peer');
    await _open(tester, client);
    expect(changes, isEmpty);
    await tester.tap(find.text('local.txt'));
    await tester.pump();
    await tester.tap(find.byKey(const ValueKey('ft-send-local')));
    expect(changes, [('/authorized', r'C:\Users\Peer')]);
    final fixed = await show(defaultDir: '/fixed');
    expect(fixed.listings.first.path, '/fixed');
    expect(fixed.listings.firstWhere((r) => !r.local).path, '/peer');
    fixed.events.add(FarlinkFileBrowserEvent(id: fixed.listings.first.id,
        result: const {'ok': false, 'error': 'directory_unavailable'}));
    await tester.pump(const Duration(milliseconds: 260));
    expect(fixed.listings.last.path, '');
    await tester.tap(find.byKey(const ValueKey('ft-remember')));
    await tester.pump();
    expect(remember, isFalse);
    final disabled = await show();
    expect(disabled.listings.first.path, '');
    expect(disabled.listings.firstWhere((r) => !r.local).path, '');
    expect((await show(defaultDir: '/fixed')).listings.first.path, '/fixed');
    await tester.pumpWidget(const SizedBox());
  });

  testWidgets('wheel motion is cumulative in files, quick shortcuts and their popup', (tester) async {
    final client = _FileClient();
    await _pumpDialog(tester, client);
    final folders = [for (int i = 0; i < 30; ++i) 'Folder-$i'];
    for (final req in client.listings.where((r) => r.local)) {
      client.directory(req.id, req.path == '@quick_access' ? req.path : '/src',
          req.path == '@quick_access'
            ? [for (final name in folders) {'name': name, 'path': '/src/$name', 'kind': 'pinned'}]
            : [for (int i = 0; i < 50; ++i) _file('file-$i.jpg')]);
    }
    await tester.pump(const Duration(milliseconds: 300));
    Future<void> check(Finder item) async {
      final pos = Scrollable.of(tester.element(item)).position;
      final center = tester.getCenter(item);
      expect(pos.pixels, 0);
      for (int i = 0; i < 2; ++i) {
        await tester.sendEventToBinding(PointerScrollEvent(position: center, scrollDelta: const Offset(0, 70)));
      }
      await tester.pump();
      await tester.pump(const Duration(milliseconds: 36));
      expect(pos.pixels, inExclusiveRange(0, 140));
      await tester.pump(const Duration(milliseconds: 200));
      expect(pos.pixels, closeTo(140, .01));
    }
    await check(find.text('file-0.jpg'));
    await check(find.text('Folder-0').first);
    await tester.tap(find.byIcon(LucideIcons.chevronsUpDown).first);
    await tester.pumpAndSettle();
    await check(find.text('此电脑').first);
    await tester.pumpWidget(const SizedBox());
  });

}
