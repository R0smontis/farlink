import 'dart:async';
import 'dart:convert';

import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/split_home/receive_directory_setting.dart';
import 'package:farlink_app/ui/split_home/settings_page.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

const _old = r'C:\FarlinkFixture\Applied';
const _draft = r'C:\FarlinkFixture\Draft';
const _other = r'C:\FarlinkFixture\Updated';
const _unknown = '当前客户端未提供接收目录设置';
const _default = '默认接收目录';

CoreSnapshot _snapshot(Map<String, dynamic> local) =>
    CoreSnapshot.fromJsonString(jsonEncode({'local': local}));

class _CoreFixture extends FarlinkController {
  _CoreFixture() : super(autoStartCore: false);

  final writes = <String>[];
  int? reply = 0;
  bool applyWrite = true;
  final hostFileWrites = <bool>[];

  void publishHostFileTransfer(Object? allowed, {String platform = 'windows'}) {
    state = state.copyWith(snapshot: _snapshot({
      'platform': platform,
      'host_file_transfer_allowed': allowed,
    }));
  }

  @override
  int? sendHostFileTransferRequest(bool allowed) {
    hostFileWrites.add(allowed);
    if (reply == 0 && applyWrite) publishHostFileTransfer(allowed);
    return reply;
  }

  void publish(Object? path, {String platform = 'windows'}) {
    state = state.copyWith(
      snapshot: _snapshot({
        'platform': platform,
        'file_transfer_save_path': path,
      }),
    );
  }

  @override
  int? sendReceiveDirectoryRequest(String path) {
    writes.add(path);
    if (reply == 0 && applyWrite) {
      publish(path, platform: state.snapshot.local.platform);
    }
    return reply;
  }
}

Future<void> _mount(
  WidgetTester tester,
  _CoreFixture fixture, {
  Future<bool> Function(String, bool Function())? open,
  int tab = 0,
}) async {
  tester.view.physicalSize = const Size(960, 860);
  tester.view.devicePixelRatio = 1;
  addTearDown(tester.view.reset);
  await tester.pumpWidget(
    ProviderScope(
      overrides: [
        farlinkControllerProvider.overrideWith((_) => fixture),
        // Never touch real files or launch a process in this fixture.
        receiveDirectoryOpenerProvider.overrideWithValue(
          open ?? (_, _) => throw StateError('Unexpected open'),
        ),
      ],
      child: ShadApp(
        theme: buildFarlinkTheme(Brightness.light),
        home: SettingsPage(initialTab: tab),
      ),
    ),
  );
  await tester.pumpAndSettle();
  await tester.ensureVisible(find.text(tab == 1
      ? '被远程协助时允许文件互传'
      : '传输文件存储路径'));
  await tester.pumpAndSettle();
}

Finder _icon(IconData icon) => find.descendant(
  of: find.byType(ReceiveDirectorySetting),
  matching: find.byIcon(icon),
);

Finder _entry() => find.descendant(
  of: find.byType(ReceiveDirectorySetting),
  matching: find.byType(EditableText),
);

Finder _button(IconData icon) =>
    find.ancestor(of: _icon(icon), matching: find.byType(ShadButton)).first;

Future<void> _tap(WidgetTester tester, Finder target) async {
  await tester.ensureVisible(target);
  await tester.tap(target);
  await tester.pumpAndSettle();
}

Future<void> _edit(WidgetTester tester, String path) async {
  await _tap(tester, _icon(LucideIcons.pencil));
  await tester.ensureVisible(_entry());
  await tester.enterText(_entry(), path);
  await tester.pump();
}

void main() {
  testWidgets('host file switch follows native readback and rejects old cores', (
    tester,
  ) async {
    final fixture = _CoreFixture();
    await _mount(tester, fixture, tab: 1);
    final toggle = find.ancestor(
      of: find.text('被远程协助时允许文件互传'),
      matching: find.byType(Row),
    ).first;
    final hostSwitch = find.descendant(of: toggle, matching: find.byType(ShadSwitch));
    ShadSwitch switchState() => tester.widget<ShadSwitch>(hostSwitch);
    expect(switchState().enabled, isFalse);
    expect(fixture.setHostFileTransferAllowed(true), isFalse);
    expect(fixture.hostFileWrites, isEmpty);

    fixture.publishHostFileTransfer(true, platform: 'android');
    await tester.pumpAndSettle();
    expect(find.text('被远程协助时允许文件互传'), findsNothing);
    expect(fixture.setHostFileTransferAllowed(true), isFalse);
    fixture.publishHostFileTransfer(false);
    await tester.pumpAndSettle();
    expect(switchState().enabled, isTrue);
    fixture.applyWrite = false;
    await _tap(tester, hostSwitch);
    expect(fixture.hostFileWrites, [true]);
    expect(switchState().value, isFalse);

    fixture.applyWrite = true;
    await _tap(tester, hostSwitch);
    expect(switchState().value, isTrue);
    await _tap(tester, hostSwitch);
    expect(switchState().value, isFalse);
  });

  test(
    'path readback distinguishes absent/malformed from default and desktop',
    () {
      for (final field in [null, false, 0, [], {}]) {
        final local = _snapshot({'file_transfer_save_path': field}).local;
        expect(local.fileTransferSavePath, isNull);
      }
      expect(_snapshot({}).local.fileTransferSavePath, isNull);
      expect(
        _snapshot({'file_transfer_save_path': ''}).local.fileTransferSavePath,
        '',
      );
      expect(
        FarlinkAppState(
          snapshot: _snapshot({
            'platform': 'ios',
            'file_transfer_save_path': _old,
          }),
        ).configuredReceiveDirectory,
        isNull,
      );
    },
  );

  testWidgets('late readback and reopening always show the saved directory', (
    tester,
  ) async {
    final fixture = _CoreFixture();
    final opened = <String>[];
    await _mount(
      tester,
      fixture,
      open: (path, current) async {
        expect(current(), isTrue);
        opened.add(path);
        return true;
      },
    );
    expect(find.text(_unknown), findsOneWidget);
    expect(
      tester.widget<ShadButton>(_button(LucideIcons.pencil)).onPressed,
      isNull,
    );
    fixture.publish(_old);
    await tester.pump();
    expect(find.text(_old), findsOneWidget);

    await _edit(tester, _draft);
    expect(find.text(_old), findsOneWidget);
    await _tap(tester, _icon(LucideIcons.folder));
    expect(opened, [_old]);
    expect(fixture.writes, isEmpty);
    await _tap(tester, find.text('取消'));
    expect(_entry(), findsNothing);

    fixture.publish(_other);
    await tester.pump();
    await _tap(tester, _icon(LucideIcons.pencil));
    expect(tester.widget<EditableText>(_entry()).controller.text, _other);
    expect(fixture.writes, isEmpty);
  });

  testWidgets(
    'rejected and unconfirmed writes stay drafts, empty restores default',
    (tester) async {
      final fixture = _CoreFixture()..publish(_old);
      await _mount(tester, fixture);
      await _edit(tester, _draft);

      fixture.reply = -2;
      await _tap(tester, find.text('保存路径'));
      expect(find.text('接收目录不存在或不可访问'), findsOneWidget);
      expect(find.text(_old), findsOneWidget);
      expect(tester.widget<EditableText>(_entry()).controller.text, _draft);

      fixture.reply = 0;
      fixture.applyWrite = false;
      await _tap(tester, find.text('保存路径'));
      expect(find.text('桌面核心未确认保存，请核对当前目录'), findsOneWidget);
      expect(find.text(_old), findsOneWidget);
      expect(_entry(), findsOneWidget);

      fixture.applyWrite = true;
      await _tap(tester, find.text('保存路径'));
      expect(_entry(), findsNothing);
      expect(find.text(_draft), findsOneWidget);
      expect(fixture.writes, [_draft, _draft, _draft]);

      await _edit(tester, '');
      await _tap(tester, find.text('保存路径'));
      expect(fixture.writes.last, '');
      expect(find.text(_default), findsOneWidget);
      expect(
        tester.widget<ShadButton>(_button(LucideIcons.folder)).onPressed,
        isNull,
      );
    },
  );

  testWidgets('new readback invalidates a stale draft and an open in flight', (
    tester,
  ) async {
    final fixture = _CoreFixture()..publish(_old);
    final aboutToOpen = Completer<void>();
    final opened = <String>[];
    await _mount(
      tester,
      fixture,
      open: (path, current) async {
        await aboutToOpen.future;
        if (!current()) return false;
        opened.add(path);
        return true;
      },
    );
    await _edit(tester, _draft);
    await _tap(tester, _icon(LucideIcons.folder));
    fixture.publish(_other);
    aboutToOpen.complete();
    await tester.pumpAndSettle();
    expect(opened, isEmpty);
    expect(find.text(_other), findsOneWidget);
    expect(find.text('已保存的目录已更新，请取消后重新编辑'), findsOneWidget);
    expect(
      tester
          .widget<ShadButton>(find.widgetWithText(ShadButton, '保存路径'))
          .onPressed,
      isNull,
    );
    expect(
      fixture.saveReceiveDirectory(_draft, expected: _old),
      ReceiveDirectoryResult.changed,
    );

    // Loss and recovery of support between frames retires the editor too.
    fixture.publish(null);
    fixture.publish(_other);
    await tester.pumpAndSettle();
    expect(_entry(), findsNothing);
    expect(fixture.writes, isEmpty);
  });

  testWidgets('mobile and legacy fallbacks cannot send or open a directory', (
    tester,
  ) async {
    final fixture = _CoreFixture()..publish(null, platform: 'windows');
    await _mount(tester, fixture);
    for (final (platform, path) in [
      ('android', _old),
      ('windows', null),
      ('macos', false),
    ]) {
      fixture.publish(path, platform: platform);
      await tester.pumpAndSettle();
      if (platform == 'android') {
        expect(find.text(_unknown), findsNothing);
      } else {
        expect(find.text(_unknown), findsOneWidget);
        expect(
          tester.widget<ShadButton>(_button(LucideIcons.pencil)).onPressed,
          isNull,
        );
        expect(
          tester.widget<ShadButton>(_button(LucideIcons.folder)).onPressed,
          isNull,
        );
      }
      expect(
        fixture.saveReceiveDirectory(_draft, expected: _old),
        ReceiveDirectoryResult.unavailable,
      );
    }
    expect(fixture.writes, isEmpty);
  });
}
