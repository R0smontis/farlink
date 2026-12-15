import 'dart:convert';

import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/core/session_safety_capabilities.dart';
import 'package:farlink_app/main.dart';
import 'package:farlink_app/ui/session/session_privacy_presentation.dart';
import 'package:farlink_app/ui/session/session_safety_popover.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

RemoteSessionState _session({
  Object? report,
  String status = 'connected',
  bool active = true,
  bool supported = true,
  bool watchOnly = false,
}) => RemoteSessionState.fromJson(
  _sessionJson(
    report: report,
    status: status,
    active: active,
    supported: supported,
    watchOnly: watchOnly,
  ),
);

Map<String, Object?> _sessionJson({
  Object? report,
  String status = 'connected',
  bool active = true,
  bool supported = true,
  bool watchOnly = false,
}) => {
  'remote_id': 'fixture',
  'status': status,
  'privacy_available': supported,
  'privacy_active': active,
  'watch_only': watchOnly,
  if (report != null) 'privacy_report': report,
};

const _recentOn = {'freshness': 'recent', 'last_state': 'on'};
const _staleOn = {'freshness': 'stale', 'last_state': 'on'};
const _absent = {'freshness': 'absent'};

class _PrivacyController extends FarlinkController {
  _PrivacyController() : super(autoStartCore: false);

  final writes = <bool>[];
  int _version = 0;

  FarlinkAppState get current => state;

  void openFixture() {
    state = FarlinkAppState(activeSessionId: 'fixture');
  }

  // Mirror the production Dart part of a desktop poll; no native FFI.
  void publish(Map<String, Object?>? row) {
    final next = CoreSnapshot.fromJsonString(
      jsonEncode({
        'abi_version': 2,
        'state_version': ++_version,
        'sessions': [if (row != null) row],
      }),
    );
    state = state.withDesktopSnapshot(next, userNavigated: true);
  }

  @override
  void setPrivacyScreen(bool enabled) => writes.add(enabled);
}

void main() {
  test(
    'missing and malformed optional reports preserve the legacy display',
    () {
      final legacy = _session().privacyReportPresentation(coreLoaded: true);
      expect(legacy.badge, PrivacyStatusBadge.legacyReportedOn);
      expect(legacy.badgeLabel, '已报告防窥');
      for (final value in [
        true,
        'recent',
        {'freshness': 'future'},
        {'freshness': 'absent', 'last_state': 'on'},
        {'freshness': 'recent'},
        {'freshness': 'stale', 'last_state': false},
      ]) {
        final old = _session(report: value);
        expect(old.privacyReport, isNull);
        expect(old.privacyReportPresentation(coreLoaded: true), legacy);
      }
    },
  );

  test(
    'an explicit old report remains unknown rather than off or unsupported',
    () {
      final current = _session(report: _recentOn);
      expect(current.privacyReport?.freshness, PrivacyReportFreshness.recent);
      expect(current.privacyReport?.lastPhase, PrivacyReportPhase.on);
      final recent = current.privacyReportPresentation(coreLoaded: true);
      expect(recent.badge, PrivacyStatusBadge.recentReport);
      expect(recent.badgeLabel, '最近一次主机报告');
      expect(recent.detail, '最近一次主机报告：开启');

      for (final oldPhase in [
        'on',
        'off',
        'unsupported',
        'starting',
        'failed',
      ]) {
        final session = _session(
          report: {'freshness': 'stale', 'last_state': oldPhase},
        );
        final stale = session.privacyReportPresentation(coreLoaded: true);
        expect(stale.badge, PrivacyStatusBadge.unconfirmed);
        expect(stale.badgeLabel, '当前未确认');
        expect(stale.menuLabel, '未确认');
        expect(stale.detail, startsWith('当前未确认。最近一次主机报告'));
        expect(stale.detail, isNot(contains('不支持')));
        expect(stale.detail, isNot(contains('关闭')));
        expect(stale.markOn || stale.markOff, isFalse);
        expect(session.canRequestPrivacy(coreLoaded: true), isTrue);
        expect(session.reportsPrivacyActive(coreLoaded: true), isTrue);
      }

      final unsupported = _session(
        supported: false,
        report: {'freshness': 'recent', 'last_state': 'unsupported'},
      );
      expect(
        unsupported.privacyReportPresentation(coreLoaded: true).detail,
        '最近一次主机报告：不支持',
      );
      expect(unsupported.canRequestPrivacy(coreLoaded: true), isFalse);
      final watchOnly = _session(watchOnly: true, report: _staleOn);
      expect(watchOnly.canRequestPrivacy(coreLoaded: true), isFalse);
    },
  );

  test(
    'same-ID disconnect and local return to connected discard the typed phase',
    () {
      final first = _session(report: _recentOn);
      expect(
        first.copyWith(cursorMode: 2).privacyReport,
        same(first.privacyReport),
      );
      final restarted = first
          .copyWith(status: 'disconnected')
          .copyWith(status: 'connected');
      expect(restarted.remoteId, first.remoteId);
      expect(restarted.privacyReport?.freshness, PrivacyReportFreshness.absent);
      expect(
        restarted.privacyReportPresentation(coreLoaded: true).detail,
        '未收到主机防窥报告',
      );
      for (final session in [
        _session(report: _absent),
        _session(report: _recentOn, status: 'disconnected'),
        _session(report: _recentOn, status: 'connecting'),
      ]) {
        final presentation = session.privacyReportPresentation(
          coreLoaded: true,
        );
        expect(presentation.badge, PrivacyStatusBadge.unconfirmed);
        expect(presentation.detail, '未收到主机防窥报告');
      }
      expect(
        first.privacyStatusBadge(coreLoaded: false),
        PrivacyStatusBadge.unconfirmed,
      );
    },
  );

  test('desktop UI override cannot carry a retired report between polls', () {
    final controller = _PrivacyController()
      ..openFixture()
      ..publish(_sessionJson(report: _recentOn));
    addTearDown(controller.dispose);

    controller.setCursorMode(2);
    final saved = controller.current.sessionOverrides['fixture']!;
    expect(saved.privacyReport, same(SessionPrivacyReport.absent));
    expect(saved.privacyActive, isTrue);
    expect(saved.cursorMode, 2);
    expect(
      controller.current.activeSession!.privacyReport?.lastPhase,
      PrivacyReportPhase.on,
    );

    controller.publish(null);
    expect(controller.current.activeSession!.privacyReport?.lastPhase, isNull);
    expect(
      controller.current.activeSession!.privacyStatusBadge(coreLoaded: true),
      PrivacyStatusBadge.unconfirmed,
    );
    expect(
      controller.current.activeSession!.canRequestPrivacy(coreLoaded: true),
      isFalse,
    );

    controller.publish(_sessionJson(status: 'connecting', report: _recentOn));
    expect(
      controller.current.activeSession!
          .privacyReportPresentation(coreLoaded: true)
          .detail,
      '未收到主机防窥报告',
    );

    controller.publish(_sessionJson(report: _absent));
    expect(
      controller.current.activeSession!.privacyReport,
      same(SessionPrivacyReport.absent),
    );
    controller.publish(
      _sessionJson(
        report: {'freshness': 'recent', 'last_state': 'off'},
        active: false,
      ),
    );
    expect(
      controller.current.activeSession!.privacyReport?.lastPhase,
      PrivacyReportPhase.off,
    );
    expect(controller.current.activeSession!.cursorMode, 2);

    // Malformed or missing fields do not poison later polls or the old UI.
    for (final report in [
      {'freshness': 'future', 'last_state': 'on'},
      null,
    ]) {
      controller.publish(_sessionJson(report: report));
      expect(controller.current.activeSession!.privacyReport, isNull);
      expect(
        controller.current.activeSession!.privacyStatusBadge(coreLoaded: true),
        PrivacyStatusBadge.legacyReportedOn,
      );
    }
    expect(controller.writes, isEmpty);
  });

  testWidgets('live toolbar and popover show reports, not current protection', (
    tester,
  ) async {
    tester.view.physicalSize = const Size(1000, 760);
    tester.view.devicePixelRatio = 1;
    addTearDown(tester.view.reset);
    final controller = _PrivacyController()
      ..openFixture()
      ..publish(_sessionJson(report: _recentOn));
    await tester.pumpWidget(
      ProviderScope(
        overrides: [farlinkControllerProvider.overrideWith((_) => controller)],
        child: const FarlinkApp(),
      ),
    );
    await tester.pump(const Duration(milliseconds: 120));
    expect(find.byIcon(LucideIcons.shieldCheck), findsNothing);
    await tester.tap(find.byIcon(LucideIcons.shield));
    await tester.pump(const Duration(milliseconds: 120));
    expect(find.byType(SessionSafetyPopover), findsOneWidget);
    expect(find.text('最近一次主机报告：开启'), findsOneWidget);
    expect(find.text('最近一次主机报告'), findsOneWidget);

    controller.publish(_sessionJson(report: _staleOn));
    await tester.pump(const Duration(milliseconds: 120));
    expect(find.byIcon(LucideIcons.shieldCheck), findsNothing);
    expect(find.byIcon(LucideIcons.shieldAlert), findsNWidgets(2));
    expect(find.text('当前未确认'), findsOneWidget);
    expect(find.text('当前未确认。最近一次主机报告：开启'), findsOneWidget);

    // Status and action eligibility are separate: this fake only records
    // the action and deliberately never talks to the native core.
    await tester.tap(find.text('未确认'));
    await tester.pump();
    await tester.pump(const Duration(milliseconds: 350));
    await tester.pump(const Duration(milliseconds: 250));
    expect(find.text('请求关闭'), findsOneWidget);
    expect(find.text('请求开启'), findsOneWidget);
    await tester.tap(find.text('请求关闭'));
    await tester.pump(const Duration(milliseconds: 120));
    expect(controller.writes, [false]);
    expect(find.text('当前未确认'), findsOneWidget);

    controller.publish(_sessionJson(report: _absent));
    await tester.pump(const Duration(milliseconds: 120));
    expect(find.text('未收到主机防窥报告'), findsOneWidget);
    expect(find.text('当前未确认'), findsOneWidget);
    expect(find.text('不可用'), findsNothing);

    controller.publish(_sessionJson(report: _recentOn));
    controller.setCursorMode(2);
    await tester.pump(const Duration(milliseconds: 120));
    expect(find.text('最近一次主机报告：开启'), findsOneWidget);

    controller.publish(null);
    await tester.pump(const Duration(milliseconds: 120));
    expect(find.text('最近一次主机报告：开启'), findsNothing);
    expect(find.text('未收到主机防窥报告'), findsOneWidget);

    controller.publish(_sessionJson(status: 'connecting', report: _recentOn));
    await tester.pump(const Duration(milliseconds: 120));
    expect(find.text('最近一次主机报告：开启'), findsNothing);

    controller.publish(_sessionJson(report: _absent));
    await tester.pump(const Duration(milliseconds: 120));
    expect(find.text('未收到主机防窥报告'), findsOneWidget);

    controller.publish(_sessionJson(report: {'freshness': 'new_format'}));
    await tester.pump(const Duration(milliseconds: 120));
    expect(find.text('已报告防窥'), findsOneWidget);
    expect(find.text('当前未确认'), findsNothing);
  });
}
