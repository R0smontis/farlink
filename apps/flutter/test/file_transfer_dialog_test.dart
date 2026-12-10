import 'package:farlink_app/core/farlink_ffi.dart';
import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/dialogs/file_transfer_dialog.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

class _FileClient implements FarlinkFileTransferClient {
  bool authorized = false;
  bool connected = true;
  bool browserSupported = true;
  int generation = 1;
  int nextId = 1;
  int openCalls = 0;
  final listings = <({int id, String path, bool local})>[];
  final events = <FarlinkFileBrowserEvent>[];
  final sent = <String>[];
  final copies = <({List<String> paths, String destination, bool download})>[];
  final cancelled = <int>[];
  final cancelledListings = <int>[];
  List<FarlinkFileTransferTask> tasks = [];

  @override
  void open() {
    authorized = true;
    openCalls++;
  }

  @override
  FarlinkFileTransferSnapshot poll() {
    final result = FarlinkFileTransferSnapshot(
      connected: connected,
      authorized: authorized,
      browserSupported: browserSupported,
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
  void cancelList(int id) => cancelledListings.add(id);
  @override
  void send(String path) => sent.add(path);
  @override
  void copy(List<String> paths, String destination, {required bool download}) =>
      copies.add((paths: paths, destination: destination, download: download));
  @override
  void cancel(int id) => cancelled.add(id);

  void directory(int id, String path, List<Map<String, dynamic>> entries) {
    events.add(
      FarlinkFileBrowserEvent(
        id: id,
        result: {
          'ok': true,
          'path': path,
          'parent': path.startsWith('/') ? '/' : 'C:\\',
          'entries': entries,
        },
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

Future<void> _pumpDialog(WidgetTester tester, _FileClient client) async {
  tester.view.physicalSize = const Size(1200, 1000);
  tester.view.devicePixelRatio = 1;
  addTearDown(tester.view.reset);
  await tester.pumpWidget(
    ShadApp(
      theme: buildFarlinkTheme(Brightness.light),
      home: FileTransferDialog(client: client, peerName: 'Test peer'),
    ),
  );
  await tester.pump();
}

Finder _button(String label) =>
    find.ancestor(of: find.text(label), matching: find.byType(ShadButton));

Future<void> _open(WidgetTester tester, _FileClient client) async {
  await tester.tap(find.text('允许本次连接并打开'));
  await tester.pump();
  if (client.listings.isNotEmpty) {
    client.directory(client.listings.first.id, '/authorized', [
      _file('local.txt'),
    ]);
  }
  if (client.browserSupported && client.listings.length > 1) {
    client.directory(client.listings[1].id, r'C:\Users\Peer', [
      _file('remote.txt'),
    ]);
  }
  await tester.pump(const Duration(milliseconds: 250));
}

void main() {
  testWidgets('No file access or peer grant before explicit local consent', (
    tester,
  ) async {
    final client = _FileClient();
    await _pumpDialog(tester, client);
    await tester.pump(const Duration(seconds: 1));
    expect(client.openCalls, 0);
    expect(client.listings, isEmpty);
    expect(client.sent, isEmpty);
    expect(find.textContaining('这不是仅授权所选文件'), findsOneWidget);
    await _open(tester, client);
    expect(client.openCalls, 1);
    expect(find.text('local.txt'), findsOneWidget);
    await tester.pumpWidget(const SizedBox());
  });

  testWidgets(
    'Chooser sends only selected paths and fetches to confirmed local directory',
    (tester) async {
      final client = _FileClient();
      await _pumpDialog(tester, client);
      await _open(tester, client);
      await tester.tap(find.text('local.txt'));
      await tester.pump();
      await tester.tap(find.text('发送所选（1）→'));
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
      await tester.tap(find.text('← 取回所选（1）'));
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
      await tester.tap(find.text('刷新').last);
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
      expect(tester.widget<ShadButton>(_button('发送所选（1）→')).onPressed, isNull);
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
      expect(tester.widget<ShadButton>(_button('← 取回所选（0）')).onPressed, isNull);
      await tester.tap(find.text('local.txt'));
      await tester.pump();
      await tester.tap(find.text('发送所选（1）→'));
      await tester.pump();
      expect(client.sent, ['/authorized/local.txt']);
      expect(client.copies, isEmpty);
      await tester.tap(find.text('刷新'));
      await tester.pump();
      client.directory(client.listings.last.id, '/authorized', [
        _file('folder', directory: true),
      ]);
      await tester.pump(const Duration(milliseconds: 250));
      await tester.tap(find.text('folder'));
      await tester.pump();
      expect(tester.widget<ShadButton>(_button('发送所选（1）→')).onPressed, isNull);
      await tester.pumpWidget(const SizedBox());
    },
  );

  testWidgets(
    'Real task snapshot drives progress and cancellation, disconnect withdraws actions',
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
        ),
      ];
      await tester.pump(const Duration(milliseconds: 250));
      expect(
        tester.widget<ShadProgress>(find.byType(ShadProgress)).value,
        0.25,
      );
      await tester.tap(find.text('取消传输'));
      await tester.pump();
      expect(client.cancelled, [42]);
      client.connected = false;
      client.authorized = false;
      client.generation++;
      await tester.pump(const Duration(milliseconds: 250));
      expect(tester.widget<ShadButton>(_button('取消传输')).onPressed, isNull);
      expect(tester.widget<ShadButton>(_button('发送所选（0）→')).onPressed, isNull);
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
    await tester.tap(find.text('刷新').last);
    await tester.pump();
    final stale = client.listings.last.id;

    client.generation++;
    client.directory(stale, '/old', [_file('stale.txt')]);
    await tester.pump(const Duration(milliseconds: 250));
    expect(find.text('stale.txt'), findsNothing);
    expect(find.text('local.txt'), findsNothing);
    expect(find.textContaining('授权已失效'), findsOneWidget);
    expect(tester.widget<ShadButton>(_button('发送所选（0）→')).onPressed, isNull);
    expect(client.openCalls, 1);
    await tester.pumpWidget(const SizedBox());
  });

  testWidgets('Delayed replies cannot replace a newly chosen local directory', (
    tester,
  ) async {
    final client = _FileClient()..browserSupported = false;
    await _pumpDialog(tester, client);
    await _open(tester, client);
    await tester.tap(find.text('刷新'));
    await tester.pump();
    final stale = client.listings.last.id;
    await tester.tap(find.text('主目录'));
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
}
