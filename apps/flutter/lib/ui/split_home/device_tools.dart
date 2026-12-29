import 'package:flutter/widgets.dart';

import '../../core/farlink_models.dart';
import '../widgets/home_icon.dart';

enum DeviceTool {
  shutdown('关机', HomeGlyph.shutdown),
  reboot('重启', HomeGlyph.reboot),
  watch('观看模式', HomeGlyph.viewMode, HomeGlyph.moreViewMode),
  files('文件传输', HomeGlyph.fileTransfer, HomeGlyph.moreFileTransfer),
  ports('端口映射', HomeGlyph.portMapping, HomeGlyph.morePortMapping),
  wake('远程开机', HomeGlyph.wake, HomeGlyph.moreWake),
  copy('复制设备地址', HomeGlyph.copy);

  const DeviceTool(this.label, this.icon, [this.listIcon]);
  final String label;
  final HomeGlyph icon;
  final HomeGlyph? listIcon;

  static const visible = 4;
  static const offline = [wake, files, watch, ports, copy, shutdown, reboot];
  static const wakeable = [shutdown, wake, reboot, files, watch, ports, copy];

  static List<DeviceTool> defaults(bool online, {bool showPowerTools = false}) =>
      online ? values : showPowerTools ? wakeable : offline;

  static List<DeviceTool> restore(bool online, String? stored) {
    final byName = values.asNameMap();
    return [
      ...{
        for (final name in stored?.split(',') ?? const <String>[])
          if (byName[name] case final tool?) tool,
        ...defaults(online),
      },
    ];
  }

  static bool canPower(RemoteSessionState? session) =>
      session == null ||
      (session.isConnected &&
          session.supportsPowerActions &&
          !session.watchOnly &&
          !session.viewOnlyLocked);

  static Map<DeviceTool, VoidCallback?> actions({
    required bool online,
    required bool powerSupported,
    required bool canWake,
    required DeviceEntry device,
    required VoidCallback? onShutdown,
    required VoidCallback? onReboot,
    required VoidCallback onWatch,
    required VoidCallback onFiles,
    required VoidCallback onPorts,
    required VoidCallback onWake,
    required VoidCallback? onCopy,
  }) => {
    shutdown: online && powerSupported ? onShutdown : null,
    reboot: online && powerSupported ? onReboot : null,
    watch: online ? onWatch : null,
    files: online ? onFiles : null,
    ports: online ? onPorts : null,
    wake: canWake ? onWake : null,
    copy: (device.lan ? device.endpoint : device.id).trim().isNotEmpty
        ? onCopy
        : null,
  };
}
