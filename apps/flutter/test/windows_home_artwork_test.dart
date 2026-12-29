import 'dart:io';
import 'dart:ui' as ui;

import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/split_home/all_devices_page.dart';
import 'package:farlink_app/ui/split_home/device_home_page.dart';
import 'package:farlink_app/ui/split_home/split_home_sidebar.dart';
import 'package:farlink_app/ui/split_home/windows_home_layout.dart';
import 'package:farlink_app/ui/widgets/home_icon.dart';
import 'package:farlink_app/ui/widgets/windows_home_svg.dart';
import 'package:flutter/gestures.dart' show PointerDeviceKind, kSecondaryButton;
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_svg/flutter_svg.dart' as svg;
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart' show ShadApp;

const _prefix = 'assets/windows_icons/win_home_';
const _windows = TargetPlatformVariant({TargetPlatform.windows});

const _pc = DeviceEntry(
  id: 'pc',
  displayName: 'Desktop',
  platform: 'windows',
  online: true,
  presenceKnown: true,
);
const _offline = DeviceEntry(
  id: 'mac',
  displayName: 'Laptop',
  platform: 'macos',
  presenceKnown: true,
);

class _Controller extends FarlinkController {
  final wakes = <String>[];
  @override
  void wakeDevice(String wakeMac, {String deviceId = ''}) =>
      wakes.add(deviceId);

  _Controller() : super(autoStartCore: false, persistLocalUiPrefs: false) {
    state = const FarlinkAppState(
      selectedDeviceId: 'pc',
      snapshot: CoreSnapshot(
        local: LocalDeviceState(deviceId: 'self', platform: 'windows'),
        devices: [_pc, _offline],
      ),
      quickLaunchByDevice: {
        'pc': [QuickLaunchItem(id: 'app', title: 'Test App', command: 'test')],
      },
    );
  }
}

class _MissingWindowsAssets extends CachingAssetBundle {
  @override
  Future<ByteData> load(String key) async {
    if (key.startsWith(_prefix)) throw StateError('not bundled');
    return rootBundle.load(key);
  }
}

Finder _art(String name) => find.byWidgetPredicate(
  (w) => w is WindowsHomeSvg && w.name == name,
  description: name,
);

Future<void> _mount(
  WidgetTester tester,
  Widget page, {
  _Controller? controller,
  Brightness brightness = Brightness.light,
  Size size = const Size(920, 680),
}) async {
  tester.view.devicePixelRatio = 1;
  tester.view.physicalSize = size;
  addTearDown(tester.view.reset);
  await tester.pumpWidget(
    ProviderScope(
      overrides: [
        farlinkControllerProvider.overrideWith(
          (_) => controller ?? _Controller(),
        ),
      ],
      child: ShadApp(
        theme: buildFarlinkTheme(brightness),
        home: Row(
          crossAxisAlignment: CrossAxisAlignment.stretch,
          children: [
            SplitHomeSidebar(onOpenSettings: () {}, onOpenDevice: (_) {}),
            Expanded(
              child: Padding(
                padding: const EdgeInsets.only(
                  top: WindowsHome.caption + WindowsHome.heading,
                ),
                child: page,
              ),
            ),
          ],
        ),
      ),
    ),
  );
  await tester.pumpAndSettle();
}

DeviceHomePage _page(DeviceEntry device, List<String> taps) => DeviceHomePage(
  device: device,
  onEnterDesktop: () => taps.add('desktop'),
  onWatchMode: () => taps.add('watch'),
  onFileTransfer: () => taps.add('files'),
  onPortForward: () => taps.add('ports'),
  onOpenMoreTools: () => taps.add('more'),
  onAddQuickLaunch: () => taps.add('add'),
  onLaunchQuickItem: (item) => taps.add(item.id),
);

void main() {
  TestWidgetsFlutterBinding.ensureInitialized();

  test('Windows home assets decode, including the state variants', () async {
    bool homeAsset(String path) => path.startsWith(_prefix);
    final manifest = await AssetManifest.loadFromAssetBundle(rootBundle);
    final bundled = manifest.listAssets().where(homeAsset).toSet();
    final sources = Directory('assets/windows_icons')
        .listSync()
        .map((file) => file.path.replaceAll('\\', '/'))
        .where(homeAsset)
        .toSet();
    expect(sources, contains('${_prefix}desktop_arrow_clicked.svg'));
    for (final action in [
      'second_screen',
      'second_screen_connected',
      'message_center',
      'header',
      'help',
    ]) {
      for (final state in ['normal', 'hover', 'clicked']) {
        expect(sources, contains('${_prefix}toolbar_${action}_$state.svg'));
      }
    }
    // A simulated target on a non-Windows host can have a filtered bundle.
    if (Platform.isWindows || bundled.isNotEmpty) expect(bundled, sources);
    for (final path in sources) {
      final bytes = bundled.contains(path)
          ? Uint8List.sublistView(await rootBundle.load(path))
          : File(path).readAsBytesSync();
      if (path.endsWith('.png')) {
        final codec = await ui.instantiateImageCodec(bytes);
        final frame = await codec.getNextFrame();
        expect(frame.image.width, 360);
        frame.image.dispose();
        codec.dispose();
      } else {
        final decoded = await svg.vg.loadPicture(
          svg.SvgBytesLoader(bytes),
          null,
        );
        expect(decoded.size.isEmpty, isFalse, reason: path);
        decoded.picture.dispose();
      }
    }
  });

  testWidgets(
    'Windows title overflow artwork preserves semantics without its bundle',
    (tester) async {
      final bundle = _MissingWindowsAssets();
      for (final entry in <WidgetState?, String>{
        null: 'normal',
        WidgetState.hovered: 'hover',
        WidgetState.pressed: 'clicked',
        WidgetState.disabled: 'disabled',
      }.entries) {
        await tester.pumpWidget(
          DefaultAssetBundle(
            bundle: bundle,
            child: Directionality(
              textDirection: TextDirection.ltr,
              child: Center(
                child: HomeIcon(
                  HomeGlyph.titleMore,
                  size: 32,
                  windowsState: entry.key,
                  semanticLabel: '更多设备操作',
                ),
              ),
            ),
          ),
        );
        await tester.pumpAndSettle();
        expect(_art('device_title_more_${entry.value}'), findsOneWidget);
        expect(find.bySemanticsLabel('更多设备操作'), findsOneWidget);
        expect(tester.getSize(find.byType(Image)), const Size.square(32));
        expect(tester.takeException(), isNull);
      }
    },
    variant: _windows,
  );

  testWidgets(
    'Windows device card keeps the grid and dispatches only enabled actions',
    (tester) async {
      final taps = <String>[];
      await _mount(tester, _page(_pc, taps));
      expect(find.text('Farlink'), findsOneWidget);
      expect(
        tester.getRect(_art('win_online_20')),
        const Rect.fromLTWH(42, 104, 20, 20),
      );
      expect(tester.getTopLeft(_art('ios_mac_offline_20')).dy, 144);
      final preview = find.byKey(const ValueKey('windows-desktop-preview'));
      expect(tester.getRect(preview), const Rect.fromLTWH(280, 124, 600, 240));
      expect(tester.getCenter(find.text('进入桌面')).dy, 314);
      final more = find.byKey(const ValueKey('windows-tool-tools'));
      expect(tester.getSize(more), const Size(50, 52));
      final mouse = TestGesture(
        dispatcher: tester.sendEventToBinding,
        kind: PointerDeviceKind.mouse,
        device: 42,
      );
      await mouse.addPointer();
      Future<void> hover(Finder target) async {
        await mouse.moveTo(tester.getCenter(target));
        await tester.pumpAndSettle();
        expect(
          tester.binding.mouseTracker.debugDeviceActiveCursor(42),
          SystemMouseCursors.basic,
        );
      }

      await hover(preview);
      expect(_art('desktop_arrow_hover'), findsOneWidget);
      await mouse.down(tester.getCenter(preview));
      await tester.pump();
      expect(_art('desktop_arrow_clicked'), findsOneWidget);
      await mouse.up();
      await tester.pumpAndSettle();
      await hover(_art('file_transfer'));
      await mouse.down(tester.getCenter(_art('file_transfer')));
      await tester.pump();
      expect(_art('file_transfer_clicked'), findsOneWidget);
      await mouse.up();
      await tester.pumpAndSettle();
      await hover(_art('power_off'));
      await tester.tap(_art('power_off'));
      await tester.tap(more);
      await tester.tap(find.text('Test App'));
      await tester.tap(find.text('添加'));
      expect(taps, ['desktop', 'files', 'more', 'app', 'add']);
      await hover(find.text('应用管理'));
      expect(_art('app_manager_hover'), findsOneWidget);
      await mouse.down(tester.getCenter(find.text('应用管理')));
      await tester.pump();
      expect(_art('app_manager_clicked'), findsOneWidget);
      await mouse.up();
      await tester.pumpAndSettle();
      expect(_art('add_app'), findsNothing);
      await hover(find.text('Test App'));
      expect(_art('remove_app_hover'), findsOneWidget);
      await mouse.removePointer();
    },
    variant: _windows,
  );

  testWidgets(
    'Narrow dark Windows window keeps disabled actions inert and the empty grid reachable',
    (tester) async {
      final taps = <String>[];
      await _mount(
        tester,
        _page(_offline, taps),
        brightness: Brightness.dark,
        size: const Size(780, 560),
      );
      expect(
        tester.getRect(find.byKey(const ValueKey('windows-desktop-preview'))),
        const Rect.fromLTWH(262, 124, 496, 240),
      );
      expect(find.text('进入桌面'), findsNothing);
      expect(tester.getSize(find.byType(WindowsQuickLaunchGrid)).height, 170);
      for (final name in [
        'remote_power_on',
        'file_transfer',
        'view_mode',
        'port_mapping',
      ]) {
        final icon = _art(name);
        expect(icon.hitTestable(), findsOneWidget);
        await tester.tap(icon);
        await tester.pump();
        expect(taps, isEmpty);
      }
      expect(
        tester.widget<WindowsHomeSvg>(_art('bottom_more')).color,
        const Color(0xFFFFFFFF),
      );
      await tester.ensureVisible(find.text('添加'));
      await tester.pumpAndSettle();
      await tester.tap(find.text('添加'));
      expect(taps, ['add']);
      expect(tester.takeException(), isNull);
    },
    variant: _windows,
  );

  testWidgets(
    'Windows device list keeps offline artwork and independent detail and preference actions',
    (tester) async {
      final taps = <String>[];
      await _mount(
        tester,
        AllDevicesPage(
          onShowDeviceInfo: (device, _) => taps.add('info ${device.id}'),
          onOpenDevice: (device) => taps.add('open ${device.id}'),
          onEditPreferences: (device) => taps.add('edit ${device.id}'),
        ),
      );
      final row = find.widgetWithText(AllDevicesCardRow, 'Laptop');
      expect(tester.getSize(row), const Size(600, 56));
      expect(tester.getSize(_art('ios_mac_offline_32')), const Size.square(32));
      final info = find.descendant(
        of: row,
        matching: find.byKey(const ValueKey('device-info-button')),
      );
      final mouse = await tester.createGesture(kind: PointerDeviceKind.mouse);
      await mouse.addPointer();
      await mouse.moveTo(tester.getCenter(info));
      await tester.pumpAndSettle();
      expect(_art('dev_info_hover'), findsOneWidget);
      await mouse.down(tester.getCenter(info));
      await tester.pump();
      expect(_art('dev_info_clicked'), findsOneWidget);
      await mouse.up();
      await tester.pumpAndSettle();
      await tester.tap(find.descendant(of: row, matching: _art('setting')));
      await tester.tap(row);
      expect(taps, ['info mac', 'edit mac', 'open mac']);
      await mouse.removePointer();
    },
    variant: _windows,
  );

  testWidgets(
    'Windows offline wake artwork uses the selected device and secondary clicks do nothing',
    (tester) async {
      final taps = <String>[];
      final controller = _Controller();
      const pc = DeviceEntry(
        id: 'wake-device',
        displayName: 'Wakeable PC',
        presenceKnown: true,
        platform: 'windows',
        wakeMac: '11:22:33:44:55:66',
      );
      await _mount(tester, _page(pc, taps), controller: controller);
      final power = find.byKey(const ValueKey('windows-desktop-preview'));
      expect(
        find.descendant(of: power, matching: find.bySemanticsLabel('远程开机')),
        findsOneWidget,
      );
      await tester.tap(power, buttons: kSecondaryButton);
      expect(controller.wakes, isEmpty);
      await tester.tap(power);
      await tester.tap(_art('remote_power_on'));
      expect(controller.wakes, ['wake-device', 'wake-device']);
      expect(taps, isEmpty);
    },
    variant: _windows,
  );
}
