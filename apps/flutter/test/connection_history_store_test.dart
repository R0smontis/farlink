import 'dart:convert';
import 'dart:io';

import 'package:farlink_app/core/connection_history_store.dart';
import 'package:flutter_test/flutter_test.dart';

const _now = 1796000000000;
const _scope = 'alice:10.0.0.2:5000';

ConnectionHistoryEntry _row(int n, {bool live = false}) =>
    ConnectionHistoryEntry(
      id: '123456789',
      name: 'Mac mini $n',
      incoming: true,
      kind: 'files',
      start: _now - 8000,
      end: live ? null : _now + n,
    );

void main() {
  late Directory root;
  Directory folder() => Directory('${root.path}/ConnectionHistory');
  ConnectionHistoryStore archive({
    String scope = _scope,
    bool preview = false,
  }) => ConnectionHistoryStore(
    scope: scope,
    preview: preview,
    supportDirectory: () async => root,
  );
  Future<ConnectionHistoryStore> read({String scope = _scope}) async {
    final store = archive(scope: scope);
    await store.update(live: [], finished: [], now: _now, persist: false);
    return store;
  }

  setUp(() async {
    root = await Directory.systemTemp.createTemp('history-test-');
  });
  tearDown(() async {
    await root.delete(recursive: true);
  });

  test(
    'preview does not request, read, clear or save application files',
    () async {
      final store = ConnectionHistoryStore(
        scope: _scope,
        preview: true,
        supportDirectory: () => throw StateError('touched disk'),
      );
      await store.update(live: [], finished: [_row(1)], now: _now);
      expect(store.rows.single.name, 'Mac mini 1');
      await store.clear();
      expect(store.rows, isEmpty);
      expect(store.warning, isEmpty);
      expect(await folder().exists(), isFalse);
    },
  );

  test(
    'active checkpoints restore offline, never duplicate on reattachment',
    () async {
      final store = archive();
      final live = _row(0, live: true);
      expect(live.matches(' MAC MINI ', 2), isTrue);
      expect(live.matches(' 123 456 ', 0), isTrue);
      expect(live.matches('Mac', 1), isFalse);
      await store.update(live: [live], finished: [_row(1)], now: _now);
      expect(store.warning, isEmpty);
      final files = await folder().list().toList();
      final file = files.single as File;
      expect(
        file.uri.pathSegments.last,
        matches(RegExp(r'^v1-[a-f0-9]{64}\.json$')),
      );
      final raw = await file.readAsString();
      expect(raw, isNot(contains('alice')));
      expect(raw, isNot(contains('10.0.0.2')));
      if (Platform.isLinux) {
        expect((await folder().stat()).mode & 0x1ff, 0x1c0);
        expect((await file.stat()).mode & 0x1ff, 0x180);
      }
      expect((await read(scope: 'bob')).rows, isEmpty);
      expect((await read()).rows.map((e) => e.end), [_now + 1, _now]);
      final reattached = archive();
      await reattached.update(live: [live], finished: [], now: _now + 1000);
      expect(reattached.rows, hasLength(2));
      expect(reattached.rows.first.end, isNull);
      await reattached.clear();
      expect(reattached.rows.single, same(live));
      expect((await read()).rows.single.end, _now + 1000);
      await reattached.update(
        live: [],
        finished: [_row(2000)],
        now: _now + 2000,
      );
      expect((await read()).rows.single.name, 'Mac mini 2000');
      await reattached.clear();
      expect(await file.exists(), isFalse);
    },
  );

  test(
    'rapid updates, deletion by identity, account revisit and bounded retention',
    () async {
      final store = archive();
      final live = _row(0, live: true);
      final same1 = _row(5), same2 = _row(5);
      await Future.wait([
        store.update(live: [live], finished: [same1], now: _now),
        store.update(live: [live], finished: [same2], now: _now + 10),
        store.delete(same1),
        store.delete(live),
      ]);
      expect(store.rows, [live, same2]);
      final saving = store.update(
        live: [],
        finished: [for (var i = 1; i <= 250; i++) _row(i)],
        now: _now + 250,
      );
      final pending = read();
      await saving;
      final restored = await pending;
      expect(restored.rows, hasLength(200));
      expect(restored.rows.first.name, 'Mac mini 250');
      expect(restored.rows.last.name, 'Mac mini 51');
      await restored.delete(restored.rows.first);
      expect((await read()).rows.first.name, 'Mac mini 249');
    },
  );

  test(
    'unreadable and sensitive data cannot be exposed or overwritten until clear',
    () async {
      final store = archive();
      await store.update(live: [], finished: [_row(1)], now: _now);
      final file = (await folder().list().single) as File;
      for (final invalid in [
        '{',
        jsonEncode([_row(2).toJson()..['name'] = 'Studio (192.0.2.11)']),
        jsonEncode([_row(3).toJson()..['id'] = 'lan/secret']),
        jsonEncode([_row(4).toJson()..['end'] = 1]),
        ' ' * 1048577,
      ]) {
        await file.writeAsString(invalid);
        final broken = await read();
        expect(broken.rows, isEmpty);
        expect(broken.warning, isNotEmpty);
        await broken.update(live: [], finished: [_row(2)], now: _now);
        expect(broken.rows.single.name, 'Mac mini 2');
        expect(await file.readAsString(), invalid);
        await broken.clear();
        expect(broken.warning, isEmpty);
        expect(await file.exists(), isFalse);
      }
    },
  );

  test(
    'refuses symlinks and rolls back destructive actions after write failure',
    () async {
      final store = archive();
      final item = _row(1);
      await store.update(live: [], finished: [item], now: _now);
      final file = (await folder().list().single) as File;
      final target = await file.rename('${root.path}/untouched');
      final raw = await target.readAsString();
      await Link(file.path).create(target.path);
      expect((await read()).warning, isNotEmpty);
      await store.delete(item);
      expect(store.rows.single, item);
      await store.clear();
      expect(store.rows.single, item);
      expect(store.warning, contains('清空失败'));
      expect(await target.readAsString(), raw);
    },
    skip: Platform.isWindows,
  );
}
