import 'package:flutter/widgets.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/farlink_controller.dart';
import '../../core/farlink_models.dart';
import 'device_confirmation.dart';

extension AccountDetails on CoreSnapshot {
  ({String host, int port}) get accountServer => (
    host: account.serverHost.isNotEmpty ? account.serverHost : local.serverHost,
    port: account.serverPort > 0
        ? account.serverPort
        : (local.serverPort > 0 ? local.serverPort : 9099),
  );

  bool get accountNeedsTrust =>
      accountServer.host.isNotEmpty &&
      (local.signalTlsError ||
          account.tlsError ||
          account.errorCode == 'tls_cert_error');

  AccountDeviceEntry? remoteAccountDevice(String id) {
    if (!account.signedIn ||
        account.username.trim().isEmpty ||
        id.trim().isEmpty ||
        id == local.deviceId) {
      return null;
    }
    return account.devices.where((device) => device.deviceId == id).firstOrNull;
  }
}

extension AccountActionGuard on FarlinkAppState {
  // A confirmation or certificate check may outlive the account that opened it.
  bool canActOnAccount(CoreSnapshot original) =>
      !appLocked &&
      !snapshot.account.busy &&
      snapshot.account.signedIn &&
      original.account.signedIn &&
      snapshot.account.username == original.account.username &&
      snapshot.accountServer == original.accountServer;
}

Future<bool> confirmAccountAction(
  BuildContext context, {
  required String title,
  required String message,
  required String confirmLabel,
}) => showDeviceConfirmation(
  context: context,
  title: title,
  message: message,
  confirmLabel: confirmLabel,
  fallback: (dialog) => ShadDialog.alert(
    title: Text(title),
    description: Text(message),
    actions: [
      ShadButton.outline(
        onPressed: () => Navigator.pop(dialog, false),
        child: const Text('取消'),
      ),
      ShadButton.destructive(
        onPressed: () => Navigator.pop(dialog, true),
        child: Text(confirmLabel),
      ),
    ],
  ),
);
