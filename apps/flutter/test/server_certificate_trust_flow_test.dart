import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/core/server_certificate.dart';
import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/dialogs/account_trusted_settings_dialogs.dart';
import 'package:farlink_app/ui/dialogs/server_certificate_dialog.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

class _CertFlowController extends FarlinkController {
  _CertFlowController({
    required this.certInfo,
    CoreSnapshot snapshot = const CoreSnapshot(coreLoaded: true),
  }) : super(autoStartCore: false) {
    state = FarlinkAppState(snapshot: snapshot);
  }

  ServerCertificateInfo certInfo;
  ServerCertificateInfo? trustedCert;
  int clearCalls = 0;

  @override
  Future<ServerCertificateInfo> inspectServerCertificate({
    String? host,
    int? port,
  }) async => certInfo;

  @override
  Future<({bool ok, String error})> trustServerCertificate(
    ServerCertificateInfo cert,
  ) async {
    trustedCert = cert;
    return (ok: true, error: '');
  }

  @override
  Future<bool> clearTrustedServerCertificate() async {
    clearCalls++;
    return true;
  }
}

ServerCertificateInfo _sampleCert({
  bool trusted = false,
  bool trustedByCustomCa = false,
  bool canTrust = true,
  bool hostnameMatched = true,
  String code = 'self_signed',
}) => ServerCertificateInfo(
  ok: true,
  host: '121.36.93.140',
  port: 9099,
  trusted: trusted,
  trustedBySystem: false,
  trustedByCustomCa: trustedByCustomCa,
  canTrust: canTrust,
  verifyErrorCode: code,
  verifyErrorDetail: describeCertificateErrorCode(code),
  subjectCn: '121.36.93.140',
  subject: 'CN=121.36.93.140',
  issuerCn: 'Farlink private signaling root',
  issuer: 'CN=Farlink private signaling root',
  sha256Fingerprint:
      '90:49:B7:FA:D1:66:8C:69:0F:54:3B:04:7E:73:94:FA:16:B3:F2:D1:F5:05:B3:BA:6E:88:72:DE:4E:87:69:B6',
  notBefore: '2026-11-29T15:25:41Z',
  notAfter: '2027-12-31T15:25:41Z',
  sanIps: const ['121.36.93.140'],
  isSelfSigned: code == 'self_signed',
  hostnameMatched: hostnameMatched,
  trustPem: '-----BEGIN CERTIFICATE-----\nTEST\n-----END CERTIFICATE-----\n',
);

void main() {
  testWidgets(
    'ServerCertificateDialog shows fingerprint and trusts self-signed cert on user approval',
    (tester) async {
      final cert = _sampleCert();
      final ctrl = _CertFlowController(certInfo: cert);
      await tester.pumpWidget(
        ProviderScope(
          overrides: [farlinkControllerProvider.overrideWith((_) => ctrl)],
          child: ShadApp(
            theme: buildFarlinkTheme(Brightness.light),
            home: ServerCertificateDialog(
              host: '121.36.93.140',
              port: 9099,
              initialInfo: cert,
            ),
          ),
        ),
      );
      await tester.pumpAndSettle();

      expect(find.textContaining('90:49:B7:FA'), findsOneWidget);
      expect(find.text('信任此证书并连接'), findsOneWidget);
      await tester.tap(find.text('信任此证书并连接'));
      await tester.pumpAndSettle();
      expect(ctrl.trustedCert?.sha256Fingerprint, cert.sha256Fingerprint);
    },
  );

  testWidgets(
    'ServerCertificateDialog blocks trusting hostname-mismatched cert',
    (tester) async {
      final cert = _sampleCert(
        canTrust: false,
        hostnameMatched: false,
        code: 'hostname_mismatch',
      );
      final ctrl = _CertFlowController(certInfo: cert);
      await tester.pumpWidget(
        ProviderScope(
          overrides: [farlinkControllerProvider.overrideWith((_) => ctrl)],
          child: ShadApp(
            theme: buildFarlinkTheme(Brightness.light),
            home: ServerCertificateDialog(
              host: '121.36.93.140',
              port: 9099,
              initialInfo: cert,
            ),
          ),
        ),
      );
      await tester.pumpAndSettle();

      expect(find.text('信任此证书并连接'), findsNothing);
      expect(find.textContaining('不匹配'), findsWidgets);
    },
  );

  testWidgets('AccountDialog surfaces TLS cert trust action on account TLS error', (
    tester,
  ) async {
    final cert = _sampleCert();
    final ctrl = _CertFlowController(
      certInfo: cert,
      snapshot: const CoreSnapshot(
        coreLoaded: true,
        local: LocalDeviceState(
          selfHosted: true,
          serverHost: '121.36.93.140',
          serverPort: 9099,
          signalTlsError: true,
        ),
        account: AccountState(
          error: 'SSL peer certificate was not OK',
          errorCode: 'tls_cert_error',
          tlsError: true,
          serverHost: '121.36.93.140',
          serverPort: 9099,
        ),
      ),
    );
    await tester.pumpWidget(
      ProviderScope(
        overrides: [farlinkControllerProvider.overrideWith((_) => ctrl)],
        child: ShadApp(
          theme: buildFarlinkTheme(Brightness.light),
          home: const AccountDialog(),
        ),
      ),
    );
    await tester.pumpAndSettle();

    expect(find.text('查看并信任目标证书'), findsOneWidget);
  });
}
