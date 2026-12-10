import 'farlink_models.dart';

extension SessionSafetyCapabilities on RemoteSessionState {
  bool get _allowsSafetyRequests =>
      isConnected && !watchOnly && !viewOnlyLocked;

  bool hasPrivacyReport({required bool coreLoaded}) =>
      coreLoaded && isConnected && privacyAvailable;

  // This is a host report, not a guarantee that all display content is hidden.
  bool reportsPrivacyActive({required bool coreLoaded}) =>
      hasPrivacyReport(coreLoaded: coreLoaded) && privacyActive;

  bool canRequestPrivacy({required bool coreLoaded}) =>
      _allowsSafetyRequests && hasPrivacyReport(coreLoaded: coreLoaded);

  bool hasHostMuteRequestChannel({required bool desktopCoreLoaded}) =>
      desktopCoreLoaded && isConnected && hostMuteSupported;

  String get hostMuteStatusLabel => switch (hostOutputMuted) {
    true => '被控端已静音',
    false => '被控端未静音',
    null => hostMute ? '已请求静音，实际状态未确认' : '未请求静音',
  };

  bool canRequestHostMute({required bool desktopCoreLoaded}) =>
      _allowsSafetyRequests &&
      hasHostMuteRequestChannel(desktopCoreLoaded: desktopCoreLoaded);
}
