import '../../core/farlink_models.dart';
import '../../core/session_safety_capabilities.dart';

enum PrivacyStatusBadge { legacyReportedOn, recentReport, unconfirmed }

typedef PrivacyReportPresentation = ({
  PrivacyStatusBadge badge,
  String badgeLabel,
  String detail,
  String menuLabel,
  bool usesLegacyChoices,
  bool markOn,
  bool markOff,
});

const _unconfirmed = (
  badge: PrivacyStatusBadge.unconfirmed,
  badgeLabel: '当前未确认',
  detail: '未收到主机防窥报告',
  menuLabel: '未确认',
  usesLegacyChoices: false,
  markOn: false,
  markOff: false,
);

extension SessionPrivacyPresentation on RemoteSessionState {
  PrivacyStatusBadge privacyStatusBadge({required bool coreLoaded}) {
    final report = privacyReport;
    if (report == null) {
      return reportsPrivacyActive(coreLoaded: coreLoaded)
          ? PrivacyStatusBadge.legacyReportedOn
          : PrivacyStatusBadge.unconfirmed;
    }
    return coreLoaded &&
            isConnected &&
            report.freshness == PrivacyReportFreshness.recent &&
            report.lastPhase != PrivacyReportPhase.unknown
        ? PrivacyStatusBadge.recentReport
        : PrivacyStatusBadge.unconfirmed;
  }

  PrivacyReportPresentation privacyReportPresentation({
    required bool coreLoaded,
  }) {
    final report = privacyReport;
    final badge = privacyStatusBadge(coreLoaded: coreLoaded);
    if (report == null) {
      // Missing or malformed optional data follows the exact legacy display.
      final hasReport = hasPrivacyReport(coreLoaded: coreLoaded);
      final active = badge == PrivacyStatusBadge.legacyReportedOn;
      return (
        badge: badge,
        badgeLabel: active ? '已报告防窥' : '防窥未确认',
        detail: active
            ? '被控端报告防窥已开启'
            : hasReport
            ? '被控端未报告防窥开启'
            : '未收到可用的防窥状态',
        menuLabel: active
            ? '已报告开启'
            : hasReport
            ? '未开启'
            : '不可用',
        usesLegacyChoices: true,
        markOn: active,
        markOff: hasReport && !active,
      );
    }

    // Never carry an old phase into a disconnected/reconnecting presentation.
    if (!coreLoaded ||
        !isConnected ||
        report.freshness == PrivacyReportFreshness.absent) {
      return _unconfirmed;
    }
    if (report.freshness == PrivacyReportFreshness.stale) {
      return (
        badge: PrivacyStatusBadge.unconfirmed,
        badgeLabel: '当前未确认',
        detail: report.lastPhase == PrivacyReportPhase.on
            ? '当前未确认。最近一次主机报告：开启'
            : '当前未确认。最近一次主机报告已过期',
        menuLabel: '未确认',
        usesLegacyChoices: false,
        markOn: false,
        markOff: false,
      );
    }
    final label = switch (report.lastPhase) {
      PrivacyReportPhase.on => '开启',
      PrivacyReportPhase.off => '关闭',
      PrivacyReportPhase.starting => '正在开启',
      PrivacyReportPhase.stopping => '正在关闭',
      PrivacyReportPhase.failed => '失败',
      PrivacyReportPhase.unsupported => '不支持',
      _ => null,
    };
    if (label == null) {
      return (
        badge: PrivacyStatusBadge.unconfirmed,
        badgeLabel: '当前未确认',
        detail: '最近一次主机报告的状态未能识别',
        menuLabel: '未确认',
        usesLegacyChoices: false,
        markOn: false,
        markOff: false,
      );
    }
    return (
      badge: badge,
      badgeLabel: '最近一次主机报告',
      detail: '最近一次主机报告：$label',
      menuLabel: '报告：$label',
      usesLegacyChoices: false,
      markOn:
          privacyAvailable &&
          privacyActive &&
          report.lastPhase == PrivacyReportPhase.on,
      markOff:
          privacyAvailable &&
          !privacyActive &&
          report.lastPhase == PrivacyReportPhase.off,
    );
  }
}
