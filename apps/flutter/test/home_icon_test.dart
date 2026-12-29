import 'dart:ui' as ui;

import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/main.dart';
import 'package:farlink_app/ui/dialogs/file_transfer_dialog.dart';
import 'package:farlink_app/ui/widgets/home_icon.dart';
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart' show LucideIcons;

class _Preview extends FarlinkController {
  _Preview(FarlinkThemeMode mode) : super(autoStartCore: false) {
    state = FarlinkAppState(
      themeMode: mode,
      selectedDeviceId: 'pc',
      quickLaunchByDevice: const {
        'pc': [QuickLaunchItem(id: '1', title: '示例', command: '')],
      },
      snapshot: const CoreSnapshot(
        local: LocalDeviceState(platform: 'macos', signalConnected: true),
        devices: [
          DeviceEntry(
            id: 'pc',
            displayName: 'Workstation',
            platform: 'windows',
            online: true,
            presenceKnown: true,
          ),
          DeviceEntry(
            id: 'mac',
            displayName: 'Laptop',
            platform: 'macos',
            wakeMac: '02:00:00:00:00:02',
            presenceKnown: true,
          ),
        ],
      ),
    );
  }
}

Finder _icon(HomeGlyph glyph) => find.byWidgetPredicate(
  (widget) => widget is HomeIcon && widget.glyph == glyph,
  description: glyph.name,
);

void main() {
  TestWidgetsFlutterBinding.ensureInitialized();
  test('all desktop icon assets are bundled and decode as bitmaps', () async {
    final manifest = await AssetManifest.loadFromAssetBundle(rootBundle);
    final paths = HomeGlyph.values
        .expand((glyph) => [glyph.assetPath, glyph.macToolbarAsset])
        .whereType<String>()
        .toSet()
      ..addAll(FileTransferArrow.values.map((arrow) => arrow.assetPath));
    expect(
      manifest.listAssets().where(
        (path) => path.startsWith('assets/home_icons/'),
      ),
      unorderedEquals(paths),
    );
    for (final path in paths) {
      final bytes = await rootBundle.load(path);
      final codec = await ui.instantiateImageCodec(
        Uint8List.sublistView(bytes),
      );
      final frame = await codec.getNextFrame();
      if (path.startsWith('assets/home_icons/mac_icon_device_tool')) {
        expect(frame.image.width, 40, reason: path);
        expect(frame.image.height, 40, reason: path);
      }
      expect(frame.image.width, greaterThan(0), reason: path);
      expect(frame.image.height, greaterThan(0), reason: path);
      frame.image.dispose();
      codec.dispose();
    }
  });

  for (final mode in [FarlinkThemeMode.light, FarlinkThemeMode.dark]) {
    testWidgets('desktop actions and original colours in ${mode.name} mode', (
      tester,
    ) async {
      tester.view.devicePixelRatio = 2;
      tester.view.physicalSize = const Size(1840, 1360);
      addTearDown(tester.view.reset);
      await tester.pumpWidget(
        ProviderScope(
          overrides: [
            farlinkControllerProvider.overrideWith((_) => _Preview(mode)),
          ],
          child: const FarlinkApp(),
        ),
      );
      await tester.pumpAndSettle();
      Image bitmap(HomeGlyph glyph) => tester.widget<Image>(
        find.descendant(of: _icon(glyph), matching: find.byType(Image)),
      );
      for (final glyph in [
        HomeGlyph.winOnline,
        HomeGlyph.macosOffline,
        HomeGlyph.favorites,
        HomeGlyph.startAssist,
        HomeGlyph.defaultApp,
      ]) {
        expect(bitmap(glyph).color, isNull, reason: glyph.name);
      }
      for (final glyph in [
        HomeGlyph.shutdown,
        HomeGlyph.reboot,
        HomeGlyph.viewMode,
        HomeGlyph.fileTransfer,
        HomeGlyph.tools,
      ]) {
        expect(tester.getSize(_icon(glyph)), const Size.square(20));
        expect(
          bitmap(glyph).color!.computeLuminance(),
          mode == FarlinkThemeMode.light ? lessThan(.2) : greaterThan(.8),
        );
      }
      await tester.tap(find.bySemanticsLabel('更多工具'));
      await tester.pumpAndSettle();
      expect(_icon(HomeGlyph.moreFileTransfer), findsOneWidget);
      await tester.tap(find.bySemanticsLabel('关闭对话框'));
      await tester.pumpAndSettle();
      expect(_icon(HomeGlyph.moreFileTransfer), findsNothing);
      await tester.tap(find.text('应用管理'));
      await tester.pumpAndSettle();
      expect(_icon(HomeGlyph.removeApp), findsOneWidget);
      expect(_icon(HomeGlyph.addApp), findsNothing);
      await tester.tap(find.text('完成'));
      await tester.pumpAndSettle();
      expect(_icon(HomeGlyph.addApp), findsOneWidget);
      await tester.tap(find.text('Laptop'));
      await tester.pumpAndSettle();
      expect(_icon(HomeGlyph.restartPreview), findsOneWidget);
      expect(_icon(HomeGlyph.wake), findsOneWidget);
      expect(_icon(HomeGlyph.shutdown), findsNothing);
    });
  }

  testWidgets('compact pages keep their original glyphs and semantics', (
    tester,
  ) async {
    await tester.pumpWidget(
      const MediaQuery(
        data: MediaQueryData(size: Size(390, 844)),
        child: Directionality(
          textDirection: TextDirection.ltr,
          child: HomeIcon(HomeGlyph.eyeOff, semanticLabel: '显示密码'),
        ),
      ),
    );
    expect(find.bySemanticsLabel('显示密码'), findsOneWidget);
    expect(find.byIcon(LucideIcons.eyeOff), findsOneWidget);
    expect(find.byType(Image), findsNothing);
  });
}
