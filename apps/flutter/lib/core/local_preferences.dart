class BitrateTier {
  const BitrateTier(this.name, this.mbps);

  final String name;
  final int mbps;

  Map<String, Object> toJson() => {'name': name, 'mbps': mbps};

  @override
  bool operator ==(Object other) =>
      other is BitrateTier && other.name == name && other.mbps == mbps;

  @override
  int get hashCode => Object.hash(name, mbps);
}

const defaultBitrateTiers = [
  BitrateTier('自动', 0),
  BitrateTier('高', 30),
  BitrateTier('中', 14),
  BitrateTier('低', 8),
];

enum NetworkProxyMode {
  direct,
  system,
  http,
  socks5;

  bool get needsEndpoint => this == http || this == socks5;
}

class NetworkProxy {
  const NetworkProxy(this.mode, {this.host = '', this.port = 0});

  final NetworkProxyMode mode;
  final String host;
  final int port;

  static NetworkProxy? fromCore(Object? value) {
    if (value is! Map || value['mode'] is! int || value['host'] is! String ||
        value['port'] is! int) {
      return null;
    }
    final mode = value['mode'] as int;
    if (mode < 0 || mode >= NetworkProxyMode.values.length) return null;
    return NetworkProxy(
      NetworkProxyMode.values[mode],
      host: value['host'] as String,
      port: value['port'] as int,
    );
  }

  Map<String, Object> toJson() => {'mode': mode.index, 'host': host, 'port': port};

  @override
  bool operator ==(Object other) =>
      other is NetworkProxy && other.mode == mode && other.host == host &&
      other.port == port;

  @override
  int get hashCode => Object.hash(mode, host, port);
}

class HostFileDropOffer {
  const HostFileDropOffer(this.id, this.token, this.count, this.names);

  final int id;
  final int token;
  final int count;
  final List<String> names;

  static HostFileDropOffer? fromCore(Object? value) {
    if (value case {'id': final int id, 'token': final int token, 'count': final int count, 'names': final List names}
        when id > 0 && token > 0 && count > 0 && names.length <= 3 && names.every((s) => s is String)) {
      return HostFileDropOffer(id, token, count, List<String>.from(names));
    }
    return null;
  }
}

class LocalPreferences {
  const LocalPreferences({
    this.themeMode,
    this.accentColor,
    this.openAtLogin,
    this.loginItemStatus,
    this.capturePreventSleep,
    this.automaticUpdateChecks,
    this.updateCheckStatus,
    this.updateReleaseTag,
    this.updateReleaseUrl,
    this.updateCanAutoInstall,
    this.updateDownloadStatus,
    this.updateDownloadedBytes,
    this.updateTotalBytes,
    this.updateError,
    this.dragDropPrompt,
    this.clipboardAssistDetect,
    this.showNetworkOverlay,
    this.bitrateTiers,
    this.hostFileDrop,
    this.proxy,
    this.signalProxyStatus,
  });

  final String? themeMode;
  final String? accentColor;
  final bool? openAtLogin;
  final String? loginItemStatus;
  final bool? capturePreventSleep;
  final bool? automaticUpdateChecks;
  final String? updateCheckStatus;
  final String? updateReleaseTag;
  final String? updateReleaseUrl;
  final bool? updateCanAutoInstall;
  final String? updateDownloadStatus;
  final int? updateDownloadedBytes;
  final int? updateTotalBytes;
  final String? updateError;
  final bool? dragDropPrompt;
  final bool? clipboardAssistDetect;
  final bool? showNetworkOverlay;
  final List<BitrateTier>? bitrateTiers;
  final HostFileDropOffer? hostFileDrop;
  final NetworkProxy? proxy;
  final String? signalProxyStatus;

  static LocalPreferences fromCore(Object? value) {
    if (value is! Map) return const LocalPreferences();
    T? field<T>(String name) {
      final raw = value[name];
      return raw is T ? raw : null;
    }
    final savedTiers = field<List>('bitrate_tiers');
    List<BitrateTier>? tiers;
    if (savedTiers != null && savedTiers.isNotEmpty && savedTiers.length <= 12) {
      tiers = [];
      for (final row in savedTiers) {
        if (row is! Map || row['name'] is! String || row['mbps'] is! int) {
          tiers = null;
          break;
        }
        final mbps = row['mbps'] as int;
        if ((tiers!.isEmpty ? mbps != 0 : mbps <= 0) || mbps > 500) {
          tiers = null;
          break;
        }
        tiers.add(BitrateTier(row['name'] as String, mbps));
      }
    }
    return LocalPreferences(
      themeMode: field<String>('theme_mode'),
      accentColor: field<String>('accent_color'),
      openAtLogin: field<bool>('open_at_login'),
      loginItemStatus: field<String>('login_item_status'),
      capturePreventSleep: field<bool>('capture_prevent_sleep'),
      automaticUpdateChecks: field<bool>('automatic_update_checks'),
      updateCheckStatus: field<String>('update_check_status'),
      updateReleaseTag: field<String>('update_release_tag'),
      updateReleaseUrl: field<String>('update_release_url'),
      updateCanAutoInstall: field<bool>('update_can_auto_install'),
      updateDownloadStatus: field<String>('update_download_status'),
      updateDownloadedBytes: (value['update_downloaded_bytes'] as num?)?.toInt(),
      updateTotalBytes: (value['update_total_bytes'] as num?)?.toInt(),
      updateError: field<String>('update_error'),
      dragDropPrompt: field<bool>('drag_drop_prompt'),
      clipboardAssistDetect: field<bool>('clipboard_assist_detect'),
      showNetworkOverlay: field<bool>('show_network_overlay'),
      bitrateTiers: tiers == null ? null : List.unmodifiable(tiers),
      hostFileDrop: HostFileDropOffer.fromCore(value['host_file_drop']),
      proxy: NetworkProxy.fromCore(value['proxy']),
      signalProxyStatus: field<String>('signal_proxy_status'),
    );
  }
}
