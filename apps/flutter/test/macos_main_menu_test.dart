import 'dart:io';

import 'package:farlink_app/ui/split_home/settings_page.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';

import '../tool/preview/app.dart';
import '../tool/preview/controller.dart';

void main() {
  testWidgets(
    'macOS Settings command opens the embedded page in the preview main view',
    (tester) async {
      tester.view.devicePixelRatio = 1;
      tester.view.physicalSize = const Size(920, 680);
      addTearDown(tester.view.reset);
      final controller = PreviewController();
      await tester.pumpWidget(
        PreviewApp(controller: controller),
        wrapWithView: false,
      );
      await tester.pumpAndSettle();
      expect(find.byType(SettingsPage), findsNothing);

      const channel = MethodChannel('cn.farlink.app/main_menu');
      await tester.binding.defaultBinaryMessenger.handlePlatformMessage(
        channel.name,
        channel.codec.encodeMethodCall(const MethodCall('openSettings')),
        null,
      );
      await tester.pumpAndSettle();
      expect(find.byType(SettingsPage), findsOneWidget);
      expect(tester.viewOf(find.byType(SettingsPage)), tester.view);
      expect(controller.hasLiveCore, isFalse);
    },
    skip: !Platform.isMacOS,
    variant: TargetPlatformVariant.only(TargetPlatform.macOS),
  );
}
