import 'dart:async';
import 'dart:io' show File, FileSystemEntity, FileSystemEntityType;
import 'dart:math' as math;
import 'dart:ui' as ui show Image;
import 'dart:ui' show ImageFilter, TileMode, ViewFocusEvent, ViewFocusState;

import 'package:flutter/gestures.dart';
import 'package:flutter/foundation.dart';
import 'package:flutter/rendering.dart' show PlatformViewHitTestBehavior;
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';
import 'package:window_manager/window_manager.dart';

import '../../core/farlink_controller.dart';
import '../../core/farlink_ffi.dart';
import '../../core/farlink_models.dart';
import '../../core/host_update.dart';
import 'host_update_screen.dart';
import '../../core/session_displays.dart';
import '../../core/display_panel.dart';
import 'mobile_cursor_overlay.dart';
import '../../core/foreground_shortcuts.dart';
import '../../core/remote_mouse_buttons.dart';
import '../../core/native_bridge.dart';
import '../../theme/farlink_theme.dart';
import '../dialogs/connect_dialogs.dart';
import '../dialogs/device_confirmation.dart';
import '../split_home/device_control_panel.dart' show confirmDeviceTakeover;
import '../widgets/farlink_toast.dart';
import '../widgets/desktop_control_cursor.dart';
import 'android_remote_ime.dart';
import 'control_center_menu.dart';
import 'floating_ball.dart';
import 'mcp_access.dart';
import 'mobile_control_overlay.dart';
import 'mobile_uu_keyboard.dart';
import 'remote_key_code.dart';
import 'session_network_panel.dart';
import 'session_privacy_presentation.dart';
import 'session_safety_popover.dart';
import 'view_mode_toolbar.dart';
import 'view_annotations.dart';
import 'windows_hdr_panels.dart';

/// An offline desktop can provide a frame without allocating a video texture.
/// The production viewport, overlays, display tabs and zoom stay in place.
final desktopFrameProvider = Provider<Widget?>((_) => null);

/// ② 会话窗口 (`ControlDeviceWindowController` + `RemoteFrameViewController`
/// + `HotZoneOverlay` + SmallWindow top bar/error view in 05-界面结构.md).
class ControlDeviceView extends ConsumerStatefulWidget {
  const ControlDeviceView({super.key});

  @override
  ConsumerState<ControlDeviceView> createState() => _ControlDeviceViewState();
}

class _ControlDeviceViewState extends ConsumerState<ControlDeviceView>
    with WidgetsBindingObserver, WindowListener {
  final _transformCtrl = TransformationController();
  late final bool _externalFrame;
  final _focusNode = FocusNode();
  AndroidRemoteIme? _androidEditor;
  Offset _imeCaret = const Offset(48, 60);
  double _zoomScale = 1.0;
  final _zoomPercent = ValueNotifier(100);
  double _mobileZoomScale = 1.0;
  Offset _mobilePanOffset = Offset.zero;
  final _androidOcclusion = ValueNotifier<EdgeInsets>(EdgeInsets.zero);
  // Normalized picture position under the viewport center, independent of size.
  Offset _androidFocus = const Offset(.5, .5);
  Size? _androidPanBasis;
  bool _mobileTrackpadMode = false;
  bool _mobileVirtualMouseVisible = false;
  Offset _mobileVirtualCursor = const Offset(0.5, 0.5);
  bool _mobileImmersiveApplied = false;
  final _mobileControls = GlobalKey<MobileRemoteControlOverlayState>();
  bool _hotZoneVisible = false;
  Timer? _hotZoneHideTimer;
  final _surfaceKey = GlobalKey();
  final _agentAccess = GlobalKey<McpAccessState>();
  final _hdrPanels = WindowsHdrPanels();
  int _hdrHighlights = 100;
  Rect? _menuAnchor;
  Rect? _safetyAnchor;
  Rect? _networkAnchor;
  bool _menuFromBall = false;
  double _trafficLightCenter = 16;
  (String, int, int, int)? _lastFittedRemoteKey;
  (int, double, double, bool)? _resizePolicy;
  final _annotations = ViewAnnotations();
  bool _actualSize = false;
  bool _annotating = false;
  bool _pinToolbar = defaultTargetPlatform == TargetPlatform.macOS;
  bool _hideFullscreenBall = false;
  late final FarlinkController _controller;
  final _remoteKeys = <PhysicalKeyboardKey, int>{};
  // AppKit can consume the non-modifier key-up of a Command shortcut.
  // Track only strokes started inside the chord, never previously held keys.
  final _commandStrokes = <PhysicalKeyboardKey>{};
  // Modifiers still held on this keyboard that a local shortcut took off the
  // wire. The next remote stroke presses them again.
  final _suspendedModifiers = <PhysicalKeyboardKey, int>{};
  final _localKeys = <PhysicalKeyboardKey, KeyEventResult>{};
  bool _windowFocused = true;
  bool _appActive = true;
  bool _localDialogOpen = false;
  bool _confirmingMobileDisconnect = false;
  String? _lastTakeoverPrompt;

  Future<void> _confirmWaitingControl(String handle) async {
    if (!mounted || _localDialogOpen) return;
    final ctrl = ref.read(farlinkControllerProvider.notifier);
    final report = ref.read(farlinkControllerProvider).waitingControl;
    if (report == null || report.pendingHandle != handle || ctrl.awaitingConfirmedTakeover) return;
    _localDialogOpen = true;
    _syncPointerLockAndCursor();
    try {
      if (!report.canTakeOver) {
        ctrl.emitToast('已有设备正在控制，请先断开原连接，或使用观看模式', isError: true);
        return;
      }
      final accepted = await confirmDeviceTakeover(context);
      if (!mounted || ref.read(farlinkControllerProvider).waitingControl?.pendingHandle != handle) return;
      if (accepted) {
        await ctrl.endDeviceControls(report, report.controlHandles, takeover: handle);
      } else {
        await ctrl.disconnectActiveSession();
      }
    } finally {
      _localDialogOpen = false;
      if (mounted) _syncPointerLockAndCursor();
    }
  }
  bool _listeningWindowManager = false;
  bool _listeningNativeSessionFocus = false;
  String? _focusedViewportId;
  bool _smallWindowShortcutPending = false;
  Timer? _autoReconnectTimer;
  Timer? _updateTimer;
  HostUpdateRecovery? _update;
  int? _handledUpdateEpoch;
  int? _observedEpoch;
  final _frozenViewport = GlobalKey();
  Future<ui.Image?>? _updatePicture;
  int? _originalTexture;
  double _originalAspect = 16 / 9;
  bool _retryInProgress = false;
  int _autoReconnectAttempts = 0;
  bool _sessionEverConnected = false;
  String? _lastWindowTitleSynced;
  String? _lastNotchBarPayloadKey;
  int _pointerEpoch = 0;
  var _desktopPointer = GlobalKey<_RemotePointerSurfaceState>();
  bool _displaySyncScheduled = false;
  ({String remoteId, int? binding, int? revision, int slot, String key,
      SessionDisplaySize local})? _lastDisplaySync;
  bool _pointerInsideSurface = false;
  bool _pointerLocked = false;
  bool _pointerLockRequested = false;
  bool _autoLockEscaped = false;
  int _lockGeneration = 0;
  bool _altPointer = false;
  bool _invertGameY = false;
  bool _altClicked = false;
  Timer? _altHoverGuard;
  Timer? _menuCursorTimer;
  final _altButtons = <int>{};
  (String, int?, bool)? _sentCapture;

  bool get _altHeld => _remoteKeys.containsKey(PhysicalKeyboardKey.altLeft) ||
      _remoteKeys.containsKey(PhysicalKeyboardKey.altRight);

  void _updateAltPointer() {
    final active = _altHeld || _altButtons.isNotEmpty;
    if (!mounted || active == _altPointer) return;
    final session = ref.read(farlinkControllerProvider).activeSession;
    if (active && session?.cursorMode == 1) return;
    if (active && !_pointerLocked && !_pointerLockRequested) {
      if (session == null || !session.supportsRelativeMouse ||
          !session.cursor.hiddenByHost) {
        return;
      }
    }
    _cancelAltHoverGuard();
    if (active) {
      _altClicked = false;
    } else if (!_altClicked && !_autoLockEscaped && _canFocusViewport &&
        defaultTargetPlatform == TargetPlatform.macOS &&
        session?.platform == 'windows' && session?.cursorMode != 1) {
      // A bare Alt release can precede the game's warp by two cursor polls.
      // Ignore only stray hover coordinates during that handoff. A native
      // lock would itself warp the pointer even if the menu stayed open.
      _altHoverGuard = Timer(const Duration(milliseconds: 180), () {
        _altHoverGuard = null;
      });
    }
    setState(() => _altPointer = active);
    _syncPointerLockAndCursor();
  }

  void _cancelAltHoverGuard() {
    _altHoverGuard?.cancel();
    _altHoverGuard = null;
  }

  // Windows reports plain hiding (software menus and idle video players)
  // separately from capture. Motion can reveal a locator, never request lock.
  bool _mayShowMenuCursor(RemoteSessionState? session) =>
      session != null && session.cursorMode == 0 && session.platform == 'windows' &&
      session.cursor.renderMode == 'hidden' && !session.cursor.embedded &&
      !session.cursor.hiddenByHost;

  void _showMenuCursor() {
    final reveal = _menuCursorTimer == null;
    _menuCursorTimer?.cancel();
    _menuCursorTimer = Timer(const Duration(milliseconds: 1200), () {
      setState(() => _menuCursorTimer = null);
      _syncPointerLockAndCursor();
    });
    if (reveal) {
      setState(() {});
      _syncPointerLockAndCursor();
    }
  }

  // MouseRegion and the native cursor observer must agree, including while
  // a native unlock is pending. Embedded frames already contain a pointer.
  RemoteCursorState _displayCursor(RemoteCursorState cursor, int mode, bool menu) {
    if (cursor.embedded) return cursor;
    if ((_altPointer && (cursor.hiddenByHost || menu)) ||
        (mode == 1 && (!cursor.visible || cursor.shape == 'none')) ||
        (menu && _menuCursorTimer != null)) {
      return RemoteCursorState.initial;
    }
    return cursor;
  }

  DateTime _lastLocalPointerActiveAt = DateTime.fromMillisecondsSinceEpoch(0);
  DateTime? _hiddenDuringActiveMotionSince;
  bool _wasCursorHiddenByHost = false;
  bool _idleAutoHideSuppressed = false;
  DateTime? _lastPointerLockBannerAt;
  bool _systemKeyCaptureActive = false;
  final Set<int> _interceptedRemoteKeys = <int>{};
  bool _nativeCursorActive = false;
  (bool, String, bool, int, int, int, double, int, int)? _lastRemoteCursorSync;

  void _maybeShowPointerLockBanner() {
    final now = DateTime.now();
    if (_lastPointerLockBannerAt != null &&
        now.difference(_lastPointerLockBannerAt!) <
            const Duration(seconds: 60)) {
      return;
    }
    _lastPointerLockBannerAt = now;
    FarlinkToastLayer.pointerLock(context, true);
  }

  void _hidePointerLockBanner() => FarlinkToastLayer.pointerLock(context, false);

  bool get _canFocusViewport =>
      _windowFocused && _appActive && !_localDialogOpen && _update == null &&
      _menuAnchor == null && _safetyAnchor == null && _networkAnchor == null;

  (String, int, int, int)? _padTarget;
  bool _padDown = false;

  void _syncTrackpad((String, int, int, int)? target) {
    if (target == _padTarget) return;
    final old = _padTarget;
    if (_padDown && old != null && _controller.mounted) {
      _controller.sendTrackpadFrame(old.$1, old.$2, 3, const []);
    }
    _padDown = false;
    _desktopPointer.currentState?.setNativeContacts(false);
    _padTarget = target;
    FarlinkNativeBridge.setTrackpadCapture(target == null ? null : (token, phase, points) {
      if (!mounted || !_canFocusViewport || _annotating || !_pointerInsideSurface ||
          _pointerLocked || _pointerLockRequested || _padTarget != target) {
        return;
      }
      if (phase == 0 || phase == 2 || phase == 3) {
        _padDown = phase == 0;
        _desktopPointer.currentState?.setNativeContacts(_padDown);
      }
      if (phase == 0) _agentAccess.currentState?.pause();
      _controller.sendTrackpadFrame(target.$1, target.$2, phase, points);
    }, contacts: target != null && target.$4 > 0);
  }

  void _syncPointerLockAndCursor() {
    if (!mounted || !context.mounted || _externalFrame) return;
    final appState = ref.read(farlinkControllerProvider);
    if (appState.mobileViewer) return;
    final session = appState.activeSession;
    final interactive =
        session != null &&
        session.isConnected &&
        !session.watchOnly &&
        !session.viewOnlyLocked;
    final hostCursor = session?.cursor ?? RemoteCursorState.initial;
    final mode = session?.cursorMode ?? 0;
    final menu = _mayShowMenuCursor(session);
    final manual = mode == 1;
    if (manual || !interactive || !_canFocusViewport || _annotating ||
        _autoLockEscaped || hostCursor.hiddenByHost) {
      _cancelAltHoverGuard();
    }
    if (!menu) {
      _menuCursorTimer?.cancel();
      _menuCursorTimer = null;
    }
    final cursor = _displayCursor(hostCursor, mode, menu);

    final now = DateTime.now();
    if (!hostCursor.hiddenByHost) {
      _autoLockEscaped = false;
      _idleAutoHideSuppressed = false;
      _hiddenDuringActiveMotionSince = null;
    } else if (!_wasCursorHiddenByHost) {
      // Video players (YouTube/Bilibili) hide the cursor after several seconds
      // of pointer inactivity without confining it. Suppress auto pointer-lock
      // when the host hides the cursor while the local pointer has been idle.
      final idleMs = now.difference(_lastLocalPointerActiveAt).inMilliseconds;
      // Windows distinguishes plain hiding from proven confinement/warps.
      // Applying the idle heuristic twice prevents a game entered from a
      // cutscene from acquiring the pointer until the user hits a screen edge.
      _idleAutoHideSuppressed = session?.platform != 'windows' &&
          idleMs > 1200;
      _hiddenDuringActiveMotionSince = null;
    }
    _wasCursorHiddenByHost = hostCursor.hiddenByHost;

    // Video players (YouTube/Bilibili) hide the cursor while idle and may take
    // 300-600ms (JS throttle + remote round-trip) to unhide when the user moves
    // the mouse to pause/seek. Never auto-lock from an idle-hidden cursor unless
    // the host explicitly reports confined/game mouse or the cursor stays hidden
    // through >= 900ms of continuous active motion.
    if (_idleAutoHideSuppressed && hostCursor.hiddenByHost) {
      final activeMove =
          now.difference(_lastLocalPointerActiveAt).inMilliseconds < 250;
      if (activeMove) {
        _hiddenDuringActiveMotionSince ??= now;
        if (now.difference(_hiddenDuringActiveMotionSince!).inMilliseconds >= 900) {
          _idleAutoHideSuppressed = false;
        }
      } else {
        _hiddenDuringActiveMotionSince = null;
      }
    }

    // The lock follows the host cursor. A game that shows its cursor while a
    // key such as Alt is held frees the pointer here for as long as it does.
    final shouldLock =
        interactive &&
        !manual &&
        _canFocusViewport &&
        !_annotating &&
        !_altPointer &&
        !_altHeld &&
        session.supportsRelativeMouse &&
        !_autoLockEscaped &&
        hostCursor.hiddenByHost &&
        (_pointerInsideSurface || _pointerLocked) &&
        !_idleAutoHideSuppressed;

    if (defaultTargetPlatform == TargetPlatform.macOS) {
      _syncTrackpad(interactive && session.platform == 'windows' && session.mouseControl &&
              session.media.binding != null && _canFocusViewport && !_annotating &&
              _pointerInsideSurface && !shouldLock && !_pointerLocked
          ? (session.remoteId, session.media.binding!,
              session.displays.received ?? session.selectedDisplay, session.trackpadBackend)
          : null);
    }

    // A game may draw an Alt menu without showing its system cursor. The
    // receiver must use the click coordinates even before its next sample.
    if (interactive && session.supportsRelativeMouse) {
      final capture = (session.remoteId, session.media.binding, shouldLock);
      if (_sentCapture != capture) {
        _sentCapture = _controller.setPointerCapture(session, shouldLock) ? capture : null;
      }
    } else {
      _sentCapture = null;
    }
    if (shouldLock != _pointerLockRequested) {
      _pointerLockRequested = shouldLock;
      final generation = ++_lockGeneration;
      if (shouldLock && !_focusNode.hasPrimaryFocus) {
        _focusNode.requestFocus();
      }
      unawaited(
        FarlinkNativeBridge.setPointerLock(shouldLock).then((ok) {
          if (!mounted || generation != _lockGeneration) return;
          if (shouldLock && !ok) {
            _pointerLockRequested = false;
            _sentCapture = null;
            _controller.setPointerCapture(session, false);
            if (_pointerLocked) {
              setState(() => _pointerLocked = false);
              _hidePointerLockBanner();
            }
          } else if (!shouldLock && _pointerLocked) {
            setState(() => _pointerLocked = false);
            _hidePointerLockBanner();
            _syncPointerLockAndCursor();
          } else if (shouldLock && ok && !_pointerLocked) {
            if (_canFocusViewport && !_focusNode.hasPrimaryFocus) {
              _focusNode.requestFocus();
            }
            setState(() => _pointerLocked = true);
            _maybeShowPointerLockBanner();
          }
        }),
      );
    }

    final cursorActive =
        interactive &&
        _canFocusViewport &&
        (_pointerInsideSurface || _pointerLocked);
    final cursorVisible = cursorActive && (!_pointerLocked || manual || _altPointer) &&
        !cursor.embedded && cursor.visible;
    final shape = cursorActive
        ? (cursorVisible ? cursor.shape : 'none')
        : 'default';
    final syncKey = (
      cursorActive,
      shape,
      cursorVisible,
      cursorVisible && cursor.hasCustomImage ? cursor.imageSeq : 0,
      cursorVisible && cursor.hasCustomImage ? cursor.imageWidth : 0,
      cursorVisible && cursor.hasCustomImage ? cursor.imageHeight : 0,
      cursorVisible && cursor.hasCustomImage ? cursor.imageScale : 1.0,
      cursorVisible && cursor.hasCustomImage ? cursor.hotspotX : 0,
      cursorVisible && cursor.hasCustomImage ? cursor.hotspotY : 0,
    );
    if (syncKey != _lastRemoteCursorSync &&
        (cursorActive || _nativeCursorActive)) {
      _lastRemoteCursorSync = syncKey;
      _nativeCursorActive = cursorActive;
      unawaited(
        FarlinkNativeBridge.setRemoteCursor(
          active: cursorActive,
          shape: shape,
          visible: cursorVisible,
          imageBase64:
              cursorVisible && cursor.hasCustomImage ? cursor.imageBase64 : null,
          imageWidth: cursorVisible && cursor.hasCustomImage ? cursor.imageWidth : 0,
          imageHeight:
              cursorVisible && cursor.hasCustomImage ? cursor.imageHeight : 0,
          imageScale:
              cursorVisible && cursor.hasCustomImage ? cursor.imageScale : 1.0,
          hotspotX: cursorVisible && cursor.hasCustomImage ? cursor.hotspotX : 0,
          hotspotY: cursorVisible && cursor.hasCustomImage ? cursor.hotspotY : 0,
          imageSeq: cursorVisible && cursor.hasCustomImage ? cursor.imageSeq : 0,
        ),
      );
    }
  }

  KeyEventResult _handleKeyEvent(FocusNode node, KeyEvent event) {
    final key = event.physicalKey;
    if (event is KeyDownEvent) {
      // A new stroke may follow an up delivered while the viewport was blurred.
      _localKeys.remove(key);
    } else if (_localKeys[key] case final result?) {
      if (event is KeyUpEvent) _localKeys.remove(key);
      return result;
    }
    if (_menuAnchor != null || _safetyAnchor != null || _networkAnchor != null) {
      if (event is KeyDownEvent && event.logicalKey == LogicalKeyboardKey.escape) {
        _localKeys[key] = KeyEventResult.handled;
        if (_menuAnchor != null) _closeControlCenter();
        if (_safetyAnchor != null) _closeSafetyPopover();
        if (_networkAnchor != null) _closeNetworkPopover();
        return KeyEventResult.handled;
      }
      return KeyEventResult.ignored;
    }
    if (_externalFrame || !node.hasPrimaryFocus || !_canFocusViewport) {
      return KeyEventResult.ignored;
    }
    if (event is KeyDownEvent) _agentAccess.currentState?.pause();
    if (!event.synthesized && !_remoteKeys.containsKey(key) &&
        _androidEditor?.handles(event) == true) {
      return KeyEventResult.skipRemainingHandlers;
    }
    if ((_pointerLocked || _pointerLockRequested || _altPointer || _autoLockEscaped) &&
        event is KeyDownEvent) {
      final pressed = HardwareKeyboard.instance.physicalKeysPressed;
      final ctrlDown =
          pressed.contains(PhysicalKeyboardKey.controlLeft) ||
          pressed.contains(PhysicalKeyboardKey.controlRight);
      final altDown =
          pressed.contains(PhysicalKeyboardKey.altLeft) ||
          pressed.contains(PhysicalKeyboardKey.altRight);
      if (ctrlDown && altDown) {
        _autoLockEscaped = true;
        ++_lockGeneration;
        _pointerLockRequested = false;
        if (_pointerLocked) {
          setState(() => _pointerLocked = false);
        }
        _hidePointerLockBanner();
        unawaited(FarlinkNativeBridge.setPointerLock(false));
        _syncPointerLockAndCursor();
        return _keepChordLocal(key, KeyEventResult.handled);
      }
    }
    // On macOS with system key capture active, physical CapsLock press/hold/
    // release is delivered directly via IOHIDManager (onInterceptedKey 0x14)
    // so holding CapsLock works instead of macOS's single toggle pulse.
    if (key == PhysicalKeyboardKey.capsLock &&
        defaultTargetPlatform == TargetPlatform.macOS &&
        _systemKeyCaptureActive) {
      return KeyEventResult.handled;
    }
    if (event is KeyUpEvent) {
      _commandStrokes.remove(key);
      if (_commandStrokes.isNotEmpty &&
          (key == PhysicalKeyboardKey.metaLeft || key == PhysicalKeyboardKey.metaRight) &&
          !HardwareKeyboard.instance.isMetaPressed) {
        // Send missing releases before Win/Ctrl goes up. A late key-up or
        // repeat will no longer find a matching down in _remoteKeys.
        for (final stroke in _commandStrokes) {
          _releaseRemoteKey(stroke);
        }
        _commandStrokes.clear();
      }
      if (_suspendedModifiers.remove(key) != null) {
        return KeyEventResult.handled;
      }
      if (!_releaseRemoteKey(key)) return KeyEventResult.ignored;
      if (key == PhysicalKeyboardKey.altLeft || key == PhysicalKeyboardKey.altRight) {
        _updateAltPointer();
      }
      return KeyEventResult.handled;
    }
    if (event is KeyRepeatEvent) {
      final code = _remoteKeys[key];
      if (code != null && !event.synthesized && keyboardModifier(key) == 0) {
        _controller.repeatKey(code);
      }
      return _remoteKeys.containsKey(key) || _suspendedModifiers.containsKey(key)
          ? KeyEventResult.handled
          : KeyEventResult.ignored;
    }
    if (event.synthesized) return KeyEventResult.ignored;

    final state = ref.read(farlinkControllerProvider);
    final session = state.activeKeyboardSession;
    if (session == null) return KeyEventResult.ignored;
    final platform = defaultTargetPlatform;
    final desktop = !state.mobileViewer && desktopShortcutsAvailable(platform);
    final modifier = keyboardModifier(key) != 0;
    if (desktop && !modifier) {
      final chord = eventChord(event);
      if (chord.modifiers != 0) {
        final shortcuts = state.snapshot.local.foregroundShortcuts ??
            ForegroundShortcuts.defaults;
        if (platform == TargetPlatform.macOS && keepMacShortcutLocal(chord)) {
          return _keepChordLocal(key, KeyEventResult.skipRemainingHandlers);
        }
        if (!hasAltGr(platform)) {
          if (shortcuts.local.contains(chord)) {
            return _keepChordLocal(key, KeyEventResult.ignored);
          }
          for (final action in SessionShortcut.values) {
            if (!action.availableOn(platform) || shortcuts.chord(action) != chord) continue;
            if (_runLocalShortcut(action, state, session)) {
              return _keepChordLocal(key, KeyEventResult.handled);
            }
            break;
          }
        }
      }
    }
    if (!session.isConnected || session.watchOnly || session.viewOnlyLocked) {
      return KeyEventResult.ignored;
    }
    final code = remoteKeyCode(
      key, swapCtrlCommand: session.ctrlCommandSwap == true,
      macModifierOrder: session.platform == 'macos' ? state.macModifierOrder : null,
    );
    if (code == null) return KeyEventResult.ignored;
    // Modifiers go to the host as they are pressed: games read a held Alt,
    // Ctrl or Win key on its own.
    if (!modifier) _resumeSuspendedModifiers();
    if (!modifier && platform == TargetPlatform.macOS && session.platform == 'windows' &&
        HardwareKeyboard.instance.isMetaPressed) {
      _commandStrokes.add(key);
    }
    _pressRemoteKey(key, code);
    if (key == PhysicalKeyboardKey.altLeft || key == PhysicalKeyboardKey.altRight) {
      _updateAltPointer();
    }
    return KeyEventResult.handled;
  }

  // The chord belongs to this machine, so its modifiers leave the wire until
  // the next remote stroke. The controller keeps a Windows host from reading
  // that release as a Start menu or menu bar tap.
  KeyEventResult _keepChordLocal(PhysicalKeyboardKey key, KeyEventResult result) {
    final held = {
      for (final entry in _remoteKeys.entries)
        if (keyboardModifier(entry.key) != 0) entry.key: entry.value,
    };
    if (held.isNotEmpty) {
      _remoteKeys.removeWhere((key, _) => held.containsKey(key));
      _controller.releaseHeldKeys(held.values.toSet());
      _suspendedModifiers.addAll(held);
    }
    _updateAltPointer();
    _localKeys[key] = result;
    return result;
  }

  void _resumeSuspendedModifiers() {
    if (_suspendedModifiers.isEmpty) return;
    _suspendedModifiers.forEach(_pressRemoteKey);
    _suspendedModifiers.clear();
    _updateAltPointer();
  }

  void _pressRemoteKey(PhysicalKeyboardKey key, int code) {
    final alreadyDown = _remoteKeys.containsValue(code);
    _remoteKeys[key] = code;
    if (!alreadyDown) _controller.sendKey(keyCode: code, isDown: true);
  }

  bool _releaseRemoteKey(PhysicalKeyboardKey key) {
    final code = _remoteKeys.remove(key);
    if (code == null) return false;
    if (!_remoteKeys.containsValue(code)) {
      _controller.sendKey(keyCode: code, isDown: false);
    }
    return true;
  }

  bool _runLocalShortcut(
    SessionShortcut action,
    FarlinkAppState state,
    RemoteSessionState session,
  ) {
    switch (action) {
      case SessionShortcut.fullscreen:
        unawaited(_controller.setFullscreen(!state.fullscreen));
      case SessionShortcut.nextDisplay:
        if (!_selectNextDisplay(state, session)) return false;
      case SessionShortcut.watch:
        if (session.viewOnlyLocked) return false;
        _controller.setWatchOnly(!session.watchOnly);
      case SessionShortcut.smallWindow:
        if (state.fullscreen) return false;
        unawaited(_toggleSmallWindowFromKeyboard(_controller, !state.smallWindowMode));
      case SessionShortcut.toolbar:
        if (!state.fullscreen) return false;
        _togglePinnedToolbar();
    }
    return true;
  }

  bool _selectNextDisplay(FarlinkAppState state, RemoteSessionState session) {
    if (!session.isConnected || session.watchOnly || session.viewOnlyLocked) return false;
    final target = session.displays.next;
    if (!state.snapshot.coreLoaded || target == null) return false;
    _controller.selectSessionDisplay(session, target, ref.read(sessionDisplayToolProvider));
    return true;
  }

  void _togglePinnedToolbar() => setState(() => _pinToolbar = !_pinToolbar);

  void _releaseInput() {
    _cancelAltHoverGuard();
    _suspendedModifiers.clear();
    _commandStrokes.clear();
    _remoteKeys.clear();
    _altPointer = false;
    _altButtons.clear();
    _controller.releaseSessionInput();
  }

  void _syncViewportFocus() {
    final session = ref.read(farlinkControllerProvider).activeKeyboardSession;
    final next = _focusNode.hasPrimaryFocus && _canFocusViewport &&
            session != null && session.isConnected && !session.watchOnly &&
            !session.viewOnlyLocked
        ? session.remoteId
        : null;
    _setViewportFocus(next);
  }

  void _syncAndroidEditor(String? focusedRemote) {
    final state = focusedRemote == null ? null : ref.read(farlinkControllerProvider);
    final session = state?.activeKeyboardSession;
    final binding = session?.media.binding;
    final target = state != null && !state.mobileViewer && !state.appLocked &&
            !_externalFrame && session != null && session.isConnected &&
            !session.hostDisconnected && !session.watchOnly && !session.viewOnlyLocked &&
            session.platform == 'android' && session.remoteId == focusedRemote &&
            binding != null && session.androidEditor > 0
        ? (session.remoteId, binding, session.androidEditor)
        : null;
    if (_androidEditor?.target == target && (_androidEditor?.attached ?? true)) return;
    _androidEditor?.close();
    _androidEditor = null;
    if (target == null) return;
    _androidEditor = AndroidRemoteIme(
      viewId: View.of(context).viewId,
      target: target,
      caret: _imeCaret,
      commit: (text) {
        if (!mounted || !_focusNode.hasPrimaryFocus || !_canFocusViewport ||
            _focusedViewportId != target.$1 || _androidEditor?.target != target) {
          return false;
        }
        _agentAccess.currentState?.pause();
        return _controller.commitAndroidText(target.$1, target.$2, target.$3, text);
      },
    );
  }

  void _setViewportFocus(String? next) {
    _syncAndroidEditor(next);
    final previous = _focusedViewportId;
    if (next == previous) return;
    _focusedViewportId = next;
    if (previous != null && _controller.mounted) {
      // Release natively intercepted keys while the session can still take
      // input; after the blur below sendKey has no active input session.
      _controller.releaseHeldKeys(_interceptedRemoteKeys);
      _interceptedRemoteKeys.clear();
      _controller.setSessionViewportFocused(previous, false);
    }
    if (next != null) _controller.setSessionViewportFocused(next, true);
    final wantSystemCapture = next != null && !_externalFrame;
    if (wantSystemCapture != _systemKeyCaptureActive) {
      _systemKeyCaptureActive = wantSystemCapture;
      unawaited(FarlinkNativeBridge.setSystemKeyCapture(wantSystemCapture));
    }
  }

  void _onPrimaryFocusChanged() {
    if (!_focusNode.hasPrimaryFocus) _releaseInput();
    _syncViewportFocus();
    _syncPointerLockAndCursor();
  }

  void _onNativeSessionFocusChanged(bool focused) {
    if (!mounted) return;
    if (focused) {
      onWindowFocus();
    } else {
      onWindowBlur();
    }
  }

  @override
  void didChangeViewFocus(ViewFocusEvent event) {
    if (!mounted) return;
    final sessionViewId = ref.read(farlinkControllerProvider).sessionViewId;
    if (sessionViewId != null && event.viewId != sessionViewId) return;
    if (sessionViewId == null && event.viewId != View.of(context).viewId) {
      return;
    }
    if (event.state == ViewFocusState.focused) {
      onWindowFocus();
    } else {
      onWindowBlur();
    }
  }

  @override
  void onWindowFocus() {
    _windowFocused = true;
    _syncViewportFocus();
    _syncPointerLockAndCursor();
    _scheduleDisplayFollowSync();
  }

  @override
  void onWindowBlur() {
    _windowFocused = false;
    // Input focus is transient. A user-enabled voice stream belongs to the
    // authenticated session, including when another app is in front.
    _releaseInput();
    _setViewportFocus(null);
    _syncPointerLockAndCursor();
  }

  @override
  void onWindowMinimize() => onWindowBlur();

  @override
  void didChangeAppLifecycleState(AppLifecycleState state) {
    _appActive = state == AppLifecycleState.resumed;
    if (!_appActive) {
      if (state == AppLifecycleState.detached || state == AppLifecycleState.paused) {
        _controller.suspendSessionMicrophone();
      }
      _releaseInput();
    }
    _syncViewportFocus();
    _syncPointerLockAndCursor();
    if (_appActive) _scheduleDisplayFollowSync();
  }

  @override
  void didChangeMetrics() => _scheduleDisplayFollowSync();

  void _scheduleDisplayFollowSync() {
    if (_displaySyncScheduled || !mounted) return;
    final state = ref.read(farlinkControllerProvider);
    final session = state.activeSession;
    final follow = session?.displays.follow;
    if (session == null || follow == null) {
      _lastDisplaySync = null;
      return;
    }
    final remoteId = session.remoteId;
    final binding = session.displays.binding;
    final revision = session.displays.revision;
    _displaySyncScheduled = true;
    WidgetsBinding.instance.addPostFrameCallback((_) {
      _displaySyncScheduled = false;
      if (!mounted || !_windowFocused || !_appActive ||
          ModalRoute.of(context)?.isCurrent != true) {
        return;
      }
      final current = ref.read(farlinkControllerProvider);
      final active = current.activeSession;
      if (current.mobileViewer || !current.snapshot.coreLoaded ||
          current.activeSessionId != remoteId || active == null ||
          active.remoteId != remoteId || !active.isConnected ||
          active.watchOnly || active.viewOnlyLocked || active.displays.busy ||
          active.displays.binding != binding || active.displays.revision != revision ||
          active.displays.follow != follow) {
        return;
      }
      final source = active.displays.byId(follow.slot);
      if (source?.modeKey != follow.key) return;
      final size = View.of(context).display.size;
      final local = parseSessionDisplaySize([size.width.round(), size.height.round()]);
      if (local == null || local == follow.localSize) return;
      final request = (remoteId: remoteId, binding: binding, revision: revision,
          slot: follow.slot, key: follow.key, local: local);
      if (_lastDisplaySync == request) return;
      final result = ref.read(sessionDisplayToolProvider)(remoteId, {
        'op': 'sync_display_mode', ...active.displays.target(source!, follow.key),
        'local_width': local.width, 'local_height': local.height,
      });
      if (result?['ok'] == true) {
        _lastDisplaySync = request;
      } else {
        _controller.emitToast(sessionDisplayActionError(result?['error']), isError: true);
      }
    });
  }

  Future<void> _toggleSmallWindowFromKeyboard(
    FarlinkController ctrl,
    bool enabled,
  ) async {
    if (_smallWindowShortcutPending) return;
    _smallWindowShortcutPending = true;
    try {
      await ctrl.setSmallWindowMode(enabled);
    } catch (_) {
      if (mounted) ctrl.emitToast('无法切换小窗模式', isError: true);
    } finally {
      _smallWindowShortcutPending = false;
    }
  }

  final _elapsed = ValueNotifier(Duration.zero);
  final _connectedClock = Stopwatch();
  Timer? _clockTick;
  bool _checkingCoveredWindow = false;

  // AppKit can occlude all windows while Flutter still draws external
  // textures. Keep the layout and HUD in step with the picture without
  // pretending to have focus or running animations at the video frame rate.
  Future<void> _refreshCoveredWindow() async {
    final binding = WidgetsBinding.instance;
    if (defaultTargetPlatform != TargetPlatform.macOS ||
        !mounted ||
        binding.lifecycleState != AppLifecycleState.hidden ||
        _checkingCoveredWindow) {
      return;
    }
    _checkingCoveredWindow = true;
    try {
      final viewId = View.of(context).viewId;
      if (await FarlinkNativeBridge.isSessionWindowOrdered(viewId) &&
          mounted &&
          binding.lifecycleState == AppLifecycleState.hidden &&
          View.of(context).viewId == viewId) {
        binding.scheduleForcedFrame();
      }
    } finally {
      _checkingCoveredWindow = false;
    }
  }
  bool _hadNonZeroMediaTraffic = false;
  int _mediaStallSeconds = 0;

  void _checkMediaHealthTick() {
    if (!mounted || !_sessionEverConnected || !_appActive) return;
    if (_autoReconnectTimer != null || _update != null || _controller.retryingSession) return;
    final session = ref.read(farlinkControllerProvider).activeSession;
    if (session == null ||
        !session.isConnected ||
        session.hostDisconnected ||
        session.width <= 0 ||
        session.height <= 0 ||
        !_canReconnectPasswordlessly(session)) {
      _mediaStallSeconds = 0;
      return;
    }
    final activeTraffic =
        session.fps > 0 || (session.network.videoBitrateBps ?? 0) > 0;
    if (activeTraffic) {
      _hadNonZeroMediaTraffic = true;
      _mediaStallSeconds = 0;
      return;
    }
    if (!_hadNonZeroMediaTraffic) return;
    if (++_mediaStallSeconds >= 5) {
      // Dead link (e.g. host toggled TUN/NIC): reconnect immediately instead
      // of waiting ~20s for ICE consent freshness timeout.
      _mediaStallSeconds = 0;
      _hadNonZeroMediaTraffic = false;
      _controller.emitToast('连接中断，正在自动重连…');
      unawaited(_reconnect(_controller, session));
    }
  }

  void _setClockRunning(bool connected) {
    _clockTick?.cancel();
    _clockTick = null;
    _connectedClock.stop();
    _connectedClock.reset();
    _elapsed.value = Duration.zero;
    _hadNonZeroMediaTraffic = false;
    _mediaStallSeconds = 0;
    if (connected) {
      _connectedClock.start();
      _clockTick = Timer.periodic(const Duration(seconds: 1), (_) {
        _elapsed.value = _connectedClock.elapsed;
        if (defaultTargetPlatform == TargetPlatform.macOS) {
          unawaited(_controller.refreshVideoPullStats());
          unawaited(_refreshCoveredWindow());
        }
        _checkMediaHealthTick();
        if (defaultTargetPlatform == TargetPlatform.macOS &&
            mounted &&
            ref.read(farlinkControllerProvider).fullscreen &&
            FarlinkNativeBridge.lastMacNotchHeight > 0) {
          _syncMacNotchBarNow();
        }
      });
    }
  }

  void _onNotchBarSelectDisplay(int displayId) {
    if (!mounted) return;
    final state = ref.read(farlinkControllerProvider);
    final active = state.activeSession;
    if (active == null || !active.isConnected || active.watchOnly || active.viewOnlyLocked) {
      return;
    }
    SessionDisplaySource? target;
    for (final src in active.displays.sources) {
      if (src.id == displayId) {
        target = src;
        break;
      }
    }
    if (target != null) {
      _controller.selectSessionDisplay(
        active,
        target,
        ref.read(sessionDisplayToolProvider),
      );
    }
  }

  static String _formatNotchDuration(Duration d) {
    final h = d.inHours;
    final m = d.inMinutes % 60;
    final s = d.inSeconds % 60;
    final mm = m.toString().padLeft(2, '0');
    final ss = s.toString().padLeft(2, '0');
    return h > 0 ? '${h.toString().padLeft(2, '0')}:$mm:$ss' : '$mm:$ss';
  }

  void _syncMacNotchBarNow() {
    if (!mounted || defaultTargetPlatform != TargetPlatform.macOS) return;
    final state = ref.read(farlinkControllerProvider);
    final s = state.activeSession;
    if (s == null || !state.fullscreen || FarlinkNativeBridge.lastMacNotchHeight <= 0) {
      _lastNotchBarPayloadKey = null;
      return;
    }
    final route = switch (s.status) {
      'connected' => switch (s.traversal) {
          'lan' => '局域网',
          'direct' => '直连',
          'relay' => '中转',
          _ => '已连接',
        },
      'connecting' => '连接中',
      _ => '已断开',
    };
    final duration = s.isConnected ? _formatNotchDuration(_elapsed.value) : '';
    final privacyBadgeText =
        s.privacyStatusBadge(coreLoaded: state.snapshot.coreLoaded) ==
            PrivacyStatusBadge.legacyReportedOn
        ? '隐私屏'
        : '';
    final displays = [
      for (final d in s.displays.sources)
        {'id': d.id, 'label': d.topBarLabel},
    ];
    final key =
        '${s.displayName}|${s.status}|$route|$duration|${s.watchOnly}|$privacyBadgeText|${s.media.microphoneActive}|${s.selectedDisplay}|${displays.map((e) => '${e['id']}:${e['label']}').join(',')}';
    if (key == _lastNotchBarPayloadKey) return;
    _lastNotchBarPayloadKey = key;
    unawaited(
      FarlinkNativeBridge.updateFullscreenNotchBar({
        'title': s.displayName,
        'status': s.status,
        'route': route,
        'duration': duration,
        'watchOnly': s.watchOnly,
        'privacyBadge': privacyBadgeText,
        'microphoneActive': s.media.microphoneActive,
        'activeDisplayId': s.selectedDisplay,
        'displays': displays,
      }),
    );
  }

  void _setActualSize(bool enabled) {
    _setZoom(1);
    setState(() => _actualSize = enabled);
  }

  @override
  void initState() {
    super.initState();
    _controller = ref.read(farlinkControllerProvider.notifier);
    _externalFrame = ref.read(desktopFrameProvider) != null;
    if (defaultTargetPlatform == TargetPlatform.macOS) {
      // Discover runner support before the toolbar is used.
      ref.read(macControlMenuAvailable);
    }
    final lifecycle = WidgetsBinding.instance.lifecycleState;
    _appActive = lifecycle == null || lifecycle == AppLifecycleState.resumed;
    WidgetsBinding.instance.addObserver(this);
    _focusNode.addListener(_onPrimaryFocusChanged);
    final popOutWindow =
        ref.read(farlinkControllerProvider).sessionViewId != null;
    if (desktopShortcutsAvailable(defaultTargetPlatform) &&
        defaultTargetPlatform != TargetPlatform.macOS &&
        !popOutWindow) {
      _listeningWindowManager = true;
      windowManager.addListener(this);
    }
    if (popOutWindow) {
      _listeningNativeSessionFocus = true;
      FarlinkNativeBridge.setSessionWindowFocusListener(
        _onNativeSessionFocusChanged,
      );
    }
    if (defaultTargetPlatform == TargetPlatform.macOS && !ref.read(farlinkControllerProvider).mobileViewer) {
      FarlinkNativeBridge.setNotchBarSelectDisplayListener(_onNotchBarSelectDisplay);
    }
    _controller.setSessionClosePromptHandler(
      () => unawaited(_handleMobileBack(_controller)),
    );
    if (!ref.read(farlinkControllerProvider).mobileViewer) {
      FarlinkNativeBridge.setPointerLockHandlers(
        onRelativeMouseDelta: (dx, dy) {
          if (!mounted || !_pointerLocked || !_pointerLockRequested ||
              !_canFocusViewport || _focusedViewportId == null) {
            return;
          }
          if (_canFocusViewport && !_focusNode.hasPrimaryFocus) {
            _focusNode.requestFocus();
          }
          _agentAccess.currentState?.pause();
          _controller.sendRelativeMouse(dx: dx, dy: _invertGameY ? -dy : dy);
        },
        onPointerLockChanged: (locked) {
          if (!mounted) return;
          if (locked && !_pointerLockRequested) return;
          if (!locked && _pointerLockRequested) {
            // A native escape or focus loss can precede the platform reply.
            ++_lockGeneration;
            _autoLockEscaped = true;
          }
          if (!locked) {
            _pointerLockRequested = false;
            _hidePointerLockBanner();
          }
          if (locked && _canFocusViewport && !_focusNode.hasPrimaryFocus) {
            _focusNode.requestFocus();
          }
          if (_pointerLocked != locked) {
            setState(() => _pointerLocked = locked);
            if (locked) _maybeShowPointerLockBanner();
          }
          _syncPointerLockAndCursor();
        },
      );
      FarlinkNativeBridge.setSystemKeyCaptureHandler((
        vk,
        down,
        alt,
        ctrl,
        shift,
        win,
        forced,
      ) {
        if (!mounted) return;
        if (down) {
          if (!_canFocusViewport || _focusedViewportId == null) return;
          _agentAccess.currentState?.pause();
          _resumeSuspendedModifiers();
          if (alt &&
              !_remoteKeys.values.any((c) => c == 0xA4 || c == 0xA5 || c == 0x12) &&
              !_interceptedRemoteKeys.contains(0xA4)) {
            _interceptedRemoteKeys.add(0xA4);
            _controller.sendKey(keyCode: 0xA4, isDown: true);
          }
          if (!_interceptedRemoteKeys.add(vk)) {
            _controller.repeatKey(vk);
            return;
          }
        } else if (!_interceptedRemoteKeys.remove(vk)) {
          // Never forward an up whose down was not forwarded.
          return;
        } else if (forced) {
          // The capture ended with the key still down. That is not a tap.
          _controller.releaseHeldKeys({vk});
          return;
        }
        _controller.sendKey(keyCode: vk, isDown: down);
        if (!down && !alt && _interceptedRemoteKeys.remove(0xA4)) {
          _controller.sendKey(keyCode: 0xA4, isDown: false);
        }
      });
    }
    _setClockRunning(
      ref.read(farlinkControllerProvider).activeSession?.isConnected == true,
    );
    if (defaultTargetPlatform == TargetPlatform.macOS) {
      unawaited(_alignWithTrafficLights());
    }
    if (ref.read(farlinkControllerProvider).mobileViewer) {
      _enterMobileImmersiveLandscape();
    }
  }

  void _enterMobileImmersiveLandscape() {
    if (_mobileImmersiveApplied) return;
    _mobileImmersiveApplied = true;
    unawaited(
      SystemChrome.setPreferredOrientations(const [
        DeviceOrientation.landscapeLeft,
        DeviceOrientation.landscapeRight,
      ]),
    );
    unawaited(
      SystemChrome.setEnabledSystemUIMode(SystemUiMode.immersiveSticky),
    );
  }

  void _exitMobileImmersiveLandscape() {
    if (!_mobileImmersiveApplied) return;
    _mobileImmersiveApplied = false;
    unawaited(SystemChrome.setEnabledSystemUIMode(SystemUiMode.edgeToEdge));
    unawaited(
      SystemChrome.setPreferredOrientations(
        const bool.fromEnvironment('FARLINK_EMULATOR')
            ? const [DeviceOrientation.portraitUp]
            : const [
                DeviceOrientation.portraitUp,
                DeviceOrientation.portraitDown,
                DeviceOrientation.landscapeLeft,
                DeviceOrientation.landscapeRight,
              ],
      ),
    );
  }

  void _resetMobileZoom() {
    setState(() {
      _mobileZoomScale = 1.0;
      _mobilePanOffset = Offset.zero;
      _androidFocus = const Offset(.5, .5);
      _androidPanBasis = null;
    });
    _setZoom(1.0);
  }

  Future<void> _alignWithTrafficLights() async {
    final forSession =
        ref.read(farlinkControllerProvider).sessionViewId != null;
    final center = await FarlinkNativeBridge.trafficLightCenter(
      forSessionWindow: forSession,
    );
    if (mounted && center != null && center != _trafficLightCenter) {
      setState(() => _trafficLightCenter = center);
    }
  }

  void _openControlCenter(BuildContext anchor, {bool fromBall = false}) {
    if (_menuAnchor != null) {
      _closeControlCenter();
      return;
    }
    final surface =
        _surfaceKey.currentContext!.findRenderObject()! as RenderBox;
    final button = anchor.findRenderObject()! as RenderBox;
    _releaseInput();
    _setViewportFocus(null);
    setState(() {
      _safetyAnchor = null;
      _networkAnchor = null;
      _menuAnchor =
          button.localToGlobal(Offset.zero, ancestor: surface) & button.size;
      _menuFromBall = fromBall;
    });
    _syncPointerLockAndCursor();
  }

  void _closeControlCenter() {
    setState(() => _menuAnchor = null);
    _focusNode.requestFocus();
    _syncViewportFocus();
    _syncPointerLockAndCursor();
  }

  void _openSafetyPopover(BuildContext anchor) {
    final surface =
        _surfaceKey.currentContext!.findRenderObject()! as RenderBox;
    final button = anchor.findRenderObject()! as RenderBox;
    _releaseInput();
    _setViewportFocus(null);
    setState(() {
      _menuAnchor = null;
      _networkAnchor = null;
      _safetyAnchor =
          button.localToGlobal(Offset.zero, ancestor: surface) & button.size;
    });
    _syncPointerLockAndCursor();
  }

  void _closeSafetyPopover() {
    setState(() => _safetyAnchor = null);
    _focusNode.requestFocus();
    _syncViewportFocus();
    _syncPointerLockAndCursor();
  }

  void _openNetworkPopover(BuildContext anchor) {
    final surface =
        _surfaceKey.currentContext!.findRenderObject()! as RenderBox;
    final button = anchor.findRenderObject()! as RenderBox;
    _releaseInput();
    _setViewportFocus(null);
    setState(() {
      _menuAnchor = null;
      _safetyAnchor = null;
      _networkAnchor =
          button.localToGlobal(Offset.zero, ancestor: surface) & button.size;
    });
    _syncPointerLockAndCursor();
  }

  void _closeNetworkPopover() {
    setState(() => _networkAnchor = null);
    _focusNode.requestFocus();
    _syncViewportFocus();
    _syncPointerLockAndCursor();
  }

  Future<void> _enterRemoteText(FarlinkController ctrl) async {
    _releaseInput();
    _localDialogOpen = true;
    _setViewportFocus(null);
    final text = await showShadDialog<String>(
      context: context,
      builder: (_) => const _SendTextDialog(),
    );
    if (!mounted) return;
    _localDialogOpen = false;
    _syncViewportFocus();
    if (text != null && text.isNotEmpty) ctrl.sendText(text);
  }

  Future<void> _handleMobileBack(FarlinkController ctrl) async {
    if (_menuAnchor != null) {
      _closeControlCenter();
      return;
    }
    if (_safetyAnchor != null) {
      _closeSafetyPopover();
      return;
    }
    if (_networkAnchor != null) {
      _closeNetworkPopover();
      return;
    }
    if (_confirmingMobileDisconnect || _localDialogOpen) return;
    final appState = ref.read(farlinkControllerProvider);
    final current = appState.activeSession;
    final virtualDisplayActive =
        current != null &&
        current.isConnected &&
        (current.superScreen.enabled || current.displays.hasOwnedVirtual);
    if (current == null ||
        !current.isConnected ||
        (!virtualDisplayActive && appState.skipCloseSessionConfirm)) {
      await ctrl.disconnectActiveSession();
      return;
    }
    _confirmingMobileDisconnect = true;
    _localDialogOpen = true;
    _syncPointerLockAndCursor();
    var dontAskAgain = false;
    try {
      if (virtualDisplayActive) {
        final title =
            current.superScreen.enabled ? '退出超级屏远控' : '退出虚拟显示器远控';
        final choice = await showShadDialog<String>(
          context: context,
          builder: (dialog) => ShadDialog.alert(
            title: Text(title),
            description: const Text(
              '当前会话正在使用虚拟显示器，请选择断开连接后的显示器处理方式：',
            ),
            actions: [
              ShadButton.outline(
                onPressed: () => Navigator.of(dialog).pop('cancel'),
                child: const Text('取消'),
              ),
              ShadButton.secondary(
                onPressed: () => Navigator.of(dialog).pop('keep'),
                child: const Text('保持虚拟显示器'),
              ),
              ShadButton.destructive(
                onPressed: () => Navigator.of(dialog).pop('restore'),
                child: const Text('恢复物理显示器'),
              ),
            ],
          ),
        );
        if (!mounted) return;
        if (choice == 'keep') {
          await ctrl.disconnectActiveSession(keepVirtualDisplay: true);
        } else if (choice == 'restore') {
          await ctrl.disconnectActiveSession(keepVirtualDisplay: false);
        }
        return;
      }
      final confirmed = await showDeviceConfirmation(
        context: context,
        title: '断开远程连接',
        confirmLabel: '断开',
        message: '确认退出当前远程控制会话并返回设备列表？',
        onSuppress: (value) => dontAskAgain = value,
        fallback: (dialog) => StatefulBuilder(
          builder: (dialogCtx, setDialogState) => ShadDialog.alert(
            title: const Text('断开远程连接？'),
            description: const Text('确认退出当前远程控制会话并返回设备列表？'),
            actions: [
              ShadButton.outline(
                onPressed: () => Navigator.of(dialog).pop(false),
                child: const Text('取消'),
              ),
              ShadButton.destructive(
                onPressed: () => Navigator.of(dialog).pop(true),
                child: const Text('断开'),
              ),
            ],
            child: Padding(
              padding: const EdgeInsets.only(top: 10),
              child: ShadCheckbox(
                value: dontAskAgain,
                onChanged: (v) => setDialogState(() => dontAskAgain = v),
                label: const Text('以后不再提示'),
              ),
            ),
          ),
        ),
      );
      if (confirmed && mounted) {
        if (defaultTargetPlatform == TargetPlatform.macOS ||
            defaultTargetPlatform == TargetPlatform.windows) {
          final active = ref.read(farlinkControllerProvider).activeSession;
          if (active == null ||
              !active.isConnected ||
              active.remoteId != current.remoteId ||
              active.displays.binding != current.displays.binding) {
            return;
          }
        }
        if (dontAskAgain) {
          ctrl.setSkipCloseSessionConfirm(true);
        }
        await ctrl.disconnectActiveSession();
      }
    } finally {
      _confirmingMobileDisconnect = false;
      _localDialogOpen = false;
      if (mounted) _syncPointerLockAndCursor();
    }
  }

  @override
  void dispose() {
    _androidOcclusion.dispose();
    _syncTrackpad(null);
    _exitMobileImmersiveLandscape();
    if (_listeningWindowManager) {
      windowManager.removeListener(this);
    }
    if (_listeningNativeSessionFocus) {
      FarlinkNativeBridge.setSessionWindowFocusListener(null);
    }
    if (defaultTargetPlatform == TargetPlatform.macOS) {
      FarlinkNativeBridge.setNotchBarSelectDisplayListener(null);
    }
    if (_controller.mounted) {
      _controller.setSessionClosePromptHandler(null);
    }
    _cancelAltHoverGuard();
    _menuCursorTimer?.cancel();
    FarlinkNativeBridge.setPointerLockHandlers();
    FarlinkNativeBridge.setSystemKeyCaptureHandler(null);
    if (_systemKeyCaptureActive) {
      _systemKeyCaptureActive = false;
      unawaited(FarlinkNativeBridge.setSystemKeyCapture(false));
    }
    if (_pointerLockRequested || _pointerLocked) {
      _pointerLockRequested = false;
      _pointerLocked = false;
      unawaited(FarlinkNativeBridge.setPointerLock(false));
    }
    if (_nativeCursorActive) {
      _nativeCursorActive = false;
      unawaited(
        FarlinkNativeBridge.setRemoteCursor(
          active: false,
          shape: 'default',
          visible: true,
        ),
      );
    }
    WidgetsBinding.instance.removeObserver(this);
    _focusNode.removeListener(_onPrimaryFocusChanged);
    if (_controller.mounted) _controller.suspendSessionMicrophone();
    if (_controller.mounted) _releaseInput();
    _setViewportFocus(null);
    _cancelAutoReconnect();
    _updateTimer?.cancel();
    _hotZoneHideTimer?.cancel();
    _clockTick?.cancel();
    _elapsed.dispose();
    _transformCtrl.dispose();
    _zoomPercent.dispose();
    _annotations.dispose();
    _focusNode.dispose();
    super.dispose();
  }

  void _updateZoomScale(double scale) {
    if (_zoomScale == scale) return;
    // Gesture geometry already comes from _transformCtrl. Only the
    // integer percentage in the watching toolbar needs a widget update.
    _zoomScale = scale;
    _zoomPercent.value = (scale * 100).round();
  }

  void _setZoom(double scale) {
    final clamped = scale.clamp(0.5, 4.0);
    _updateZoomScale(clamped);
    _transformCtrl.value = Matrix4.diagonal3Values(clamped, clamped, 1.0);
  }

  void _showHotZone() {
    _hotZoneHideTimer?.cancel();
    if (!_hotZoneVisible) {
      setState(() => _hotZoneVisible = true);
    }
  }

  void _scheduleHideHotZone() {
    _hotZoneHideTimer?.cancel();
    _hotZoneHideTimer = Timer(const Duration(milliseconds: 900), () {
      if (mounted) setState(() => _hotZoneVisible = false);
    });
  }

  bool _canReconnectPasswordlessly(RemoteSessionState session) {
    if (session.authenticationRejected) return false;
    final snapshot = ref.read(farlinkControllerProvider).snapshot;
    final isSameAccount = snapshot.account.signedIn &&
        snapshot.account.devices.any(
          (a) =>
              a.deviceId == session.remoteId ||
              (session.lanDeviceId.isNotEmpty &&
                  a.deviceId == session.lanDeviceId),
        );
    final isTrusted = snapshot.trustedDevices.any(
      (t) =>
          t.deviceId == session.remoteId ||
          (session.lanDeviceId.isNotEmpty &&
              t.deviceId == session.lanDeviceId),
    );
    if (isSameAccount || isTrusted) return true;
    if (session.lanAddress.isEmpty) {
      return snapshot.unifiedDevices.any(
        (d) =>
            !d.lan &&
            d.id == session.remoteId &&
            (d.fromAccount || d.autoPaired || d.hasSavedPassword),
      );
    }
    return snapshot.unifiedDevices.any(
      (d) =>
          (session.lanDeviceId.isEmpty || d.id == session.lanDeviceId ||
              d.lanDeviceId == session.lanDeviceId) &&
          (d.lanAddress == session.lanAddress && d.lanPort == session.lanPort ||
              d.preferredLanAddress == session.lanAddress &&
                  d.preferredLanPort == session.lanPort) &&
          (d.fromAccount || d.autoPaired || d.hasSavedPassword),
    );
  }

  void _beginHostUpdate(HostUpdateNotice notice, RemoteSessionState original) {
    _cancelAutoReconnect();
    final epoch = _controller.sessionEpoch;
    _handledUpdateEpoch = epoch;
    final recovery = _update = HostUpdateRecovery(notice, epoch);
    final app = ref.read(farlinkControllerProvider);
    _originalTexture = app.activeTextureId;
    _originalAspect = original.width > 0 && original.height > 0
        ? original.width / original.height : 16 / 9;
    _updatePicture = !app.mobileViewer && defaultTargetPlatform == TargetPlatform.linux
        ? freezeFlutterViewport(_frozenViewport)
        : freezeSessionFrame(
            remoteId: original.remoteId,
            textureId: _originalTexture,
            mobileFrame: app.mobileViewer ? _controller.takeMobileUpdateFrame() : null,
          );
    WidgetsBinding.instance.addPostFrameCallback((_) {
      if (!mounted || _update != recovery) return;
      _releaseInput();
      _syncPointerLockAndCursor();
      _controller.suspendSessionMicrophone();
    });
    _updateTimer = Timer.periodic(const Duration(milliseconds: 250), (timer) {
      if (!mounted || _update != recovery) {
        timer.cancel();
        return;
      }
      final app = ref.read(farlinkControllerProvider);
      final current = app.activeSession;
      if (current == null || app.appLocked || epoch != _controller.sessionEpoch) {
        _finishHostUpdate(HostUpdateStep.stopped);
        return;
      }
      final ms = timer.tick * 250;
      final cloud = current.lanAddress.isEmpty;
      final offline = cloud && app.snapshot.account.devices.any((device) =>
          device.deviceId == current.remoteId && device.presenceKnown && !device.online);
      // Prefer the host-online event, but allow for delayed presence caches.
      final step = recovery.poll(
        elapsedMs: ms,
        epoch: _controller.sessionEpoch,
        connected: current.isConnected,
        connecting: current.isConnecting,
        hasPicture: current.width > 0 && current.height > 0 &&
            (app.activeTextureId != null || _externalFrame),
        installerStillOpen: current.hostUpdate != null,
        explicitlyClosed: current.hostDisconnected,
        rejected: current.authenticationRejected,
        canAuthenticate: _canReconnectPasswordlessly(current),
        mayRetry: !_controller.retryingSession && !_localDialogOpen &&
            (!app.mobileViewer || _appActive) && (!offline || ms >= 15000),
      );
      if (step == HostUpdateStep.retry) {
        setState(() => recovery.attempting = true);
        unawaited(_retryUpdate(recovery, current));
      } else if (step != HostUpdateStep.wait) {
        _finishHostUpdate(step);
      }
    });
  }

  Future<void> _retryUpdate(HostUpdateRecovery recovery, RemoteSessionState current) async {
    try {
      await _controller.retryActiveSession(current);
    } catch (_) {
      // Installer downtime and an offline signaling service are recoverable
      // until the original, bounded deadline.
    } finally {
      recovery.attempting = false;
    }
  }

  void _finishHostUpdate(HostUpdateStep step) {
    _updateTimer?.cancel();
    _updateTimer = null;
    if (step == HostUpdateStep.expired && (_update?.attempts ?? 0) > 0) {
      _controller.expireUpdateRetry(_update!.sessionEpoch);
    }
    if (step != HostUpdateStep.resumed) {
      // Never let a timeout, an explicit kick or rejected credentials fall
      // through to the ordinary dropped-link retry loop.
      _sessionEverConnected = false;
    }
    setState(() {
      _update = null;
      _originalTexture = null;
      _updatePicture = null;
    });
    if (step == HostUpdateStep.expired) {
      _controller.emitToast('等待对端更新超时，可在当前窗口重新连接', isError: true);
    } else if (step == HostUpdateStep.needsLogin) {
      _controller.emitToast('对端更新后需要重新验证，请点击重新连接');
    }
  }

  void _cancelAutoReconnect() {
    _autoReconnectTimer?.cancel();
    _autoReconnectTimer = null;
  }

  void _scheduleAutoReconnectIfEligible(RemoteSessionState session) {
    if (_update != null || _retryInProgress || _controller.retryingSession ||
        _autoReconnectTimer != null || _autoReconnectAttempts >= 5) {
      return;
    }
    if (!_sessionEverConnected) return;
    // Never auto-reconnect when the remote host intentionally closed/kicked
    // this controller session.
    if (session.hostDisconnected || session.status == 'closed') return;
    if (!_canReconnectPasswordlessly(session)) return;
    final delayMs = switch (_autoReconnectAttempts) {
      0 => 400,
      1 => 1200,
      2 => 2500,
      3 => 4000,
      _ => 6000,
    };
    _autoReconnectAttempts++;
    final epoch = _controller.sessionEpoch;
    _autoReconnectTimer = Timer(Duration(milliseconds: delayMs), () {
      _autoReconnectTimer = null;
      if (!mounted || _update != null || epoch != _controller.sessionEpoch) return;
      final current = ref.read(farlinkControllerProvider).activeSession;
      if (current == null ||
          current.remoteId != session.remoteId ||
          current.hostDisconnected ||
          current.status == 'closed' ||
          !_canReconnectPasswordlessly(current) ||
          current.isConnected ||
          current.status == 'connecting') {
        return;
      }
      unawaited(_reconnect(_controller, current));
    });
  }

  Future<void> _reconnect(
    FarlinkController ctrl,
    RemoteSessionState session,
  ) async {
    if (_retryInProgress || ctrl.retryingSession || _update != null) return;
    _retryInProgress = true;
    final epoch = ctrl.sessionEpoch;
    try {
      String password = '';
      bool remember = false;
      bool watchOnly = session.watchOnly;
      if (!_canReconnectPasswordlessly(session)) {
        final result = await showShadDialog<({String password, bool remember, bool viewOnly})>(
          context: context,
          builder: (_) => ConnectPasswordDialog(
            targetLabel: session.displayName,
            isLan: session.lanAddress.isNotEmpty,
            initialViewOnly: session.watchOnly,
            viewOnlyLocked: session.viewOnlyLocked,
          ),
        );
        if (!mounted || result == null || epoch != ctrl.sessionEpoch) return;
        password = result.password;
        remember = result.remember;
        watchOnly = result.viewOnly;
      }
      await ctrl.retryActiveSession(
        session, password: password, rememberPassword: remember, viewOnly: watchOnly,
      );
    } finally {
      _retryInProgress = false;
      if (mounted && epoch == ctrl.sessionEpoch) {
        final current = ref.read(farlinkControllerProvider).activeSession;
        if (current != null && current.isFailed) _scheduleAutoReconnectIfEligible(current);
      }
    }
  }

  @override
  Widget build(BuildContext context) {
    // Keep sample-only updates out of the video/toolbar subtree. The visible
    // network panel independently watches the fields it shows.
    final state = ref.watch(
      farlinkControllerProvider.select((value) {
        final s = value.activeSession;
        return (
          activeSessionId: value.activeSessionId,
          sessionViewId: value.sessionViewId,
          activeTextureId: value.activeTextureId,
          fullscreen: value.fullscreen,
          mobileViewer: value.mobileViewer,
          androidViewer: value.snapshot.local.platform == 'android',
          smallWindowMode: value.smallWindowMode,
          smallWindowOpacity: value.smallWindowOpacity,
          showStatsOverlay: value.showStatsOverlay,
          session: s == null
              ? null
              : (
                  remoteId: s.remoteId,
                  displayName: s.displayName,
                  status: s.status,
                  isFailed: s.isFailed,
                  hostDisconnected: s.hostDisconnected,
                  hostUpdate: s.hostUpdate,
                  connectionPhase: s.connectionPhase,
                  connectionDetail: s.connectionDetail,
                  connectionMode: s.connectionMode,
                  lanEndpoint: s.lanAddress.isNotEmpty,
                  isConnected: s.isConnected,
                  traversal: s.traversal,
                  width: s.width,
                  height: s.height,
                  credentialRejected: s.credentialRejected,
                  trustRejectMessage: s.trustRejectMessage,
                  displayLabel: s.displays.activeLabel,
                  nativeSize: s.displays.active?.nativeSize,
                  displaySources: s.displays.sources,
                  virtualPanel: s.displays.showingVirtual(s.selectedDisplay),
                  superScreenEnabled: s.superScreen.enabled,
                  activeDisplayId: s.displays.received,
                  pendingDisplayId: s.displays.pending,
                  displayBinding: s.displays.binding,
                  displayRevision: s.displays.revision,
                  displayFollow: s.displays.follow,
                  displayBusy: s.displays.busy,
                  displayCoreLoaded: value.snapshot.coreLoaded,
                  shellDisplayRevision: (s.displays.revision, s.displays.received ?? s.selectedDisplay),
                  canSwitchDisplay: value.snapshot.coreLoaded && s.displays.next != null &&
                      s.isConnected && !s.watchOnly && !s.viewOnlyLocked,
                  ownedVirtualKeys: s.displays.ownedVirtualKeys,
                  canCreateMoreVirtual: s.displays.canCreateMoreVirtual,
                  canChangeVirtual: value.snapshot.coreLoaded && s.isConnected &&
                      !s.watchOnly && !s.viewOnlyLocked && !s.displays.busy &&
                      (s.displays.canCreateMoreVirtual || s.displays.hasOwnedVirtual),
                  watchOnly: s.watchOnly,
                  shellFileDrag: s.shellFileDragSupported,
                  viewOnlyLocked: s.viewOnlyLocked,
                  supportsRelativeMouse: s.supportsRelativeMouse,
                  trackpadTarget: (s.platform, s.trackpadBackend, s.mouseControl),
                  cursorMode: s.cursorMode,
                  menuCursor: _mayShowMenuCursor(s),
                  cursor: s.cursor,
                  privacyBadge: s.privacyStatusBadge(
                    coreLoaded: value.snapshot.coreLoaded,
                  ),
                  hdrBinding: s.media.hdrRequested ? s.media.binding : null,
                  mobileHdr: value.mobileViewer && s.media.hdrRequested,
                  hdrInput: s.media.hdrInput,
                  bgra: s.media.texture == 'bgra8',
                  hdrUnavailable: s.media.hdrUnavailable,
                  mediaBinding: s.media.binding,
                  microphoneActive: s.media.microphoneActive,
                  microphoneRequested: s.media.microphoneRequested,
                  canToggleMicrophone: value.snapshot.coreLoaded && s.media.canToggleMicrophone,
                  microphoneDetail: s.media.microphoneDetail,
                ),
        );
      }),
    );
    final ctrl = ref.read(farlinkControllerProvider.notifier);
    final session = state.session;
    final waiting = ref.watch(
      farlinkControllerProvider.select((s) => s.waitingControl?.pendingHandle),
    );
    if (waiting == null) {
      _lastTakeoverPrompt = null;
    } else if (!_localDialogOpen && _lastTakeoverPrompt != waiting) {
      _lastTakeoverPrompt = waiting;
      if (!ctrl.awaitingConfirmedTakeover) {
        WidgetsBinding.instance.addPostFrameCallback((_) => unawaited(_confirmWaitingControl(waiting)));
      }
    }
    if (defaultTargetPlatform == TargetPlatform.macOS) {
      ref.listen(
        farlinkControllerProvider.select((value) {
          final current = value.activeSession;
          return (current?.remoteId, current?.width, current?.height);
        }),
        (_, _) => unawaited(_refreshCoveredWindow()),
      );
    }
    // Stop forwarding native deltas and clear the core's click routing now,
    // before the next frame or a delayed native unlock acknowledgement.
    ref.listen(
      farlinkControllerProvider.select((value) => value.activeSession?.cursorMode),
      (previous, next) {
        if (next == 1) _syncPointerLockAndCursor();
      },
    );
    _scheduleDisplayFollowSync();
    WidgetsBinding.instance.addPostFrameCallback((_) {
      if (mounted) _syncPointerLockAndCursor();
    });
    final tokens = FarlinkTokens.of(context);
    ref.listen(
      farlinkControllerProvider.select((value) {
        final current = value.activeKeyboardSession;
        return (current?.androidEditor, current?.hostDisconnected, value.appLocked);
      }),
      (_, _) => _syncAndroidEditor(_focusedViewportId),
    );
    ref.listen(
      farlinkControllerProvider.select((value) {
        final current = value.activeSession;
        return (
          selectedId: value.activeSessionId,
          routedId: current?.remoteId,
          binding: current?.media.binding,
          connected: current?.isConnected,
          watchOnly: current?.watchOnly,
          viewOnlyLocked: current?.viewOnlyLocked,
        );
      }),
      (previous, next) {
        // Watch ownership, not texture or error metadata. Invalidate the
        // surface immediately even if a reconnect reuses both IDs before paint.
        _pointerEpoch++;
        _syncTrackpad(null);
        _desktopPointer = GlobalKey<_RemotePointerSurfaceState>();
        _sentCapture = null;
        _releaseInput();
        _menuCursorTimer?.cancel();
        _menuCursorTimer = null;
        if (previous?.routedId != next.routedId || previous?.binding != next.binding) {
          _invertGameY = false;
          _hdrHighlights = 100;
        }
        ++_lockGeneration;
        if (_pointerLockRequested || _pointerLocked) {
          _pointerLockRequested = _pointerLocked = false;
          unawaited(FarlinkNativeBridge.setPointerLock(false));
        }
        _autoLockEscaped = _wasCursorHiddenByHost = _idleAutoHideSuppressed = false;
        _pointerInsideSurface = false;
        _hiddenDuringActiveMotionSince = null;
        // Invalidate the viewport lease on mode change or a replacement peer,
        // even if the view remains primary and uses the same texture.
        _setViewportFocus(null);
        _syncViewportFocus();
        if (previous?.connected != next.connected) {
          _setClockRunning(next.connected == true);
        }
        if (previous?.watchOnly != next.watchOnly &&
            next.watchOnly != true &&
            _annotating) {
          setState(() => _annotating = false);
        }
      },
    );
    ref.listen(
      farlinkControllerProvider.select((value) {
        final displays = value.activeSession?.displays;
        return (displays?.binding, displays?.error, displays?.virtualError, displays?.followError);
      }),
      (previous, next) {
        if (_menuAnchor != null || previous?.$1 != next.$1) return;
        final sourceError = next.$2;
        final virtualError = next.$3;
        final followError = next.$4;
        if (sourceError != null && sourceError.isNotEmpty && sourceError != previous?.$2) {
          ctrl.emitToast(sessionDisplayActionError(sourceError), isError: true);
        } else if (virtualError != null && virtualError.isNotEmpty && virtualError != previous?.$3) {
          ctrl.emitToast(sessionDisplayActionError(virtualError), isError: true);
        } else if (followError != null && followError.isNotEmpty && followError != previous?.$4) {
          ctrl.emitToast(sessionDisplayActionError(followError), isError: true);
        }
      },
    );
    if (session == null) return const SizedBox.shrink();
    if (_observedEpoch != ctrl.sessionEpoch) {
      _observedEpoch = ctrl.sessionEpoch;
      _cancelAutoReconnect();
      _sessionEverConnected = false;
      _hadNonZeroMediaTraffic = false;
      _mediaStallSeconds = 0;
      _autoReconnectAttempts = 0;
      _lastWindowTitleSynced = null;
      _updateTimer?.cancel();
      _updateTimer = null;
      _update = null;
      _updatePicture = null;
      _originalTexture = null;
    }
    if (session.hostUpdate == null && session.isConnected && _update == null) {
      _handledUpdateEpoch = null;
    }
    if (session.hostUpdate != null && !session.hostDisconnected &&
        _update == null && _handledUpdateEpoch != ctrl.sessionEpoch) {
      _beginHostUpdate(session.hostUpdate!, ref.read(farlinkControllerProvider).activeSession!);
    }
    if (_update case final recovery?) {
      return HostUpdateScreen(
        key: ObjectKey(recovery),
        image: _updatePicture!,
        deviceName: session.displayName,
        reconnecting: recovery.attempts != 0 && !session.isFailed,
        autoReconnect: _canReconnectPasswordlessly(
          ref.read(farlinkControllerProvider).activeSession!,
        ),
        onDisconnect: () => unawaited(ctrl.disconnectActiveSession()),
        texture: _originalTexture == state.activeTextureId ? _originalTexture : null,
        aspectRatio: _originalAspect,
      );
    }
    if (session.isConnected) {
      _sessionEverConnected = true;
      _autoReconnectAttempts = 0;
      _cancelAutoReconnect();
    } else if (session.hostDisconnected || session.status == 'closed') {
      _cancelAutoReconnect();
    } else if (session.status == 'disconnected' || session.status == 'failed') {
      final activeFull = ref.read(farlinkControllerProvider).activeSession;
      if (activeFull != null &&
          activeFull.remoteId == session.remoteId &&
          !activeFull.hostDisconnected) {
        _scheduleAutoReconnectIfEligible(activeFull);
      }
    }
    if (!state.mobileViewer &&
        state.sessionViewId != null &&
        session.displayName.isNotEmpty &&
        _lastWindowTitleSynced != session.displayName) {
      _lastWindowTitleSynced = session.displayName;
      WidgetsBinding.instance.addPostFrameCallback((_) {
        if (mounted && _lastWindowTitleSynced == session.displayName &&
            ref.read(farlinkControllerProvider).sessionViewId == state.sessionViewId) {
          unawaited(FarlinkNativeBridge.setSessionWindowTitle(session.displayName));
        }
      });
    }
    final pointerEpoch = _pointerEpoch;

    // On macOS fullscreen, keep the info-only status bar permanently pinned in
    // the hardware notch strip via native FullscreenNotchBarPanel when a notch
    // is present, or fall back to an in-window pure-black bar on non-notch displays.
    final isMacFullscreen =
        defaultTargetPlatform == TargetPlatform.macOS && state.fullscreen;
    final nativeNotchH =
        isMacFullscreen ? FarlinkNativeBridge.lastMacNotchHeight : 0.0;
    final nativeNotchW =
        isMacFullscreen ? FarlinkNativeBridge.lastMacNotchWidth : 0.0;
    final hasNativeNotchBar = isMacFullscreen && nativeNotchH > 0;
    final showTopBar = hasNativeNotchBar
        ? false
        : (isMacFullscreen ||
              !state.fullscreen ||
              _hotZoneVisible ||
              _pinToolbar);
    final macTitleBar =
        defaultTargetPlatform == TargetPlatform.macOS && !state.fullscreen;
    final windowsTitleBar =
        defaultTargetPlatform == TargetPlatform.windows && !state.fullscreen;
    final macSafeTop = isMacFullscreen
        ? math.max(nativeNotchH, MediaQuery.paddingOf(context).top)
        : 0.0;
    final barHeight = macTitleBar
        ? 2 * _trafficLightCenter + 1
        : hasNativeNotchBar
        ? 0.0
        : isMacFullscreen
        ? (macSafeTop > 0 ? macSafeTop : 32.0)
        : state.smallWindowMode
        ? 32.0
        : state.mobileViewer
        ? 48.0
        : windowsTitleBar
        ? kWindowCaptionHeight
        : 38.0;
    final nativeWidth = session.nativeSize?.width ?? session.width;
    final nativeHeight = session.nativeSize?.height ?? session.height;
    final canResize = (macTitleBar || windowsTitleBar) && !state.smallWindowMode &&
        state.sessionViewId != null && nativeWidth > 0 && nativeHeight > 0;
    if (canResize) {
      final policy = (state.sessionViewId!, nativeWidth / nativeHeight, barHeight, ctrl.lockWindowAspect);
      if (policy != _resizePolicy) {
        _resizePolicy = policy;
        WidgetsBinding.instance.addPostFrameCallback((_) {
          if (!mounted || policy != _resizePolicy) return;
          unawaited(FarlinkNativeBridge.setSessionAspect(
            aspect: policy.$2, chrome: policy.$3, locked: policy.$4,
          ));
        });
      }
    } else {
      _resizePolicy = null;
    }
    if (hasNativeNotchBar) {
      WidgetsBinding.instance.addPostFrameCallback((_) {
        if (mounted) _syncMacNotchBarNow();
      });
    } else if (_lastNotchBarPayloadKey != null) {
      _lastNotchBarPayloadKey = null;
    }
    if ((defaultTargetPlatform == TargetPlatform.macOS ||
            defaultTargetPlatform == TargetPlatform.windows) &&
        ctrl.hasLiveCore &&
        !state.mobileViewer &&
        !state.fullscreen &&
        !state.smallWindowMode &&
        session.width > 0 &&
        session.height > 0) {
      final fitKey = (
        session.remoteId,
        session.width,
        session.height,
        barHeight.round(),
      );
      if (fitKey != _lastFittedRemoteKey) {
        _lastFittedRemoteKey = fitKey;
        final hasSavedFrame = state.sessionViewId != null &&
            ctrl.hasSavedWindowFrame(session.remoteId);
        if (!hasSavedFrame) {
          final saveRestore = state.sessionViewId == null;
          WidgetsBinding.instance.addPostFrameCallback((_) {
            if (!mounted || fitKey != _lastFittedRemoteKey) return;
            unawaited(
              FarlinkNativeBridge.fitWindowToRemoteAspect(
                videoWidth: fitKey.$2,
                videoHeight: fitKey.$3,
                topChromeHeight: barHeight,
                saveRestoreFrame: saveRestore,
              ),
            );
          });
        }
      }
    }
    // Read outside SafeArea: opposite gutters can move the picture without
    // changing its fitted size or the viewport constraints.
    final mobileInsets = state.mobileViewer
        ? MediaQuery.paddingOf(context)
        : null;

    final mac = defaultTargetPlatform == TargetPlatform.macOS;
    final hdrBinding = session.hdrBinding;
    final texture = state.activeTextureId;
    final frame = ref.watch(desktopFrameProvider);
    final panels = defaultTargetPlatform == TargetPlatform.windows &&
            hdrBinding != null && !state.mobileViewer && texture != null
        ? _hdrPanels : null;
    final desktopHdr = !state.mobileViewer && hdrBinding != null && texture != null &&
        session.width > 0 && session.height > 0
        ? _DesktopVideoPlane(
            key: ValueKey((hdrBinding, texture)),
            texture: texture,
            visible: session.hdrInput && (mac ||
                (!_localDialogOpen && !_annotating && !_actualSize &&
                 _zoomScale == 1 && ModalRoute.isCurrentOf(context) != false)),
            panels: panels,
            highlights: _hdrHighlights,
            onResult: (shown) => ctrl.reportHdrOutput(session.remoteId, hdrBinding, shown),
          )
        : null;
    final macPlane = mac && !state.mobileViewer && session.bgra && !session.hdrInput &&
        texture != null && frame == null
        ? _DesktopVideoPlane(
            key: ValueKey(('sdr', session.mediaBinding, texture)),
            texture: texture,
            visible: true,
            panels: null,
            highlights: 0,
            macSdr: true,
          )
        : null;
    final videoTop = state.mobileViewer || hasNativeNotchBar ||
        (state.fullscreen && !isMacFullscreen)
        ? 0.0 : barHeight;
    final hasPreview = !state.mobileViewer && frame != null;
    final hasVideoSize = session.width > 0 && session.height > 0;
    final showProgress = !session.credentialRejected &&
        !session.isFailed &&
        (!session.isConnected ||
            (texture == null && !hasPreview) ||
            !hasVideoSize);
    // A session can already have a picture size while waiting for a texture
    // or reconnecting. Keep its controls and live network readouts mounted.
    final showSessionControls = !showProgress || hasVideoSize;
    final progress = showProgress
        ? _ConnectionProgressOverlay(
            key: ValueKey(session.remoteId),
            mobile: state.mobileViewer,
            android: state.androidViewer,
            lanEndpoint: session.lanEndpoint,
            displayName: session.displayName,
            status: session.status,
            connectionPhase: session.connectionPhase,
            connectionDetail: session.connectionDetail,
            connectionMode: session.connectionMode,
            traversal: session.traversal,
            hasTexture: texture != null,
            onCancel: state.mobileViewer && !state.androidViewer
                ? () => unawaited(_handleMobileBack(ctrl))
                : null,
          )
        : null;
    final androidControl = state.androidViewer && !session.watchOnly;
    final panelView = state.mobileViewer && (session.superScreenEnabled || session.virtualPanel);
    // Only the Linux runner needs a Flutter readback. All other runners
    // freeze the native plane without adding a layer to the frame path.
    Widget captureBoundary(Widget child) =>
        !state.mobileViewer && defaultTargetPlatform == TargetPlatform.linux
            ? RepaintBoundary(key: _frozenViewport, child: child) : child;

    Widget buildViewport(BuildContext context, BoxConstraints constraints) {
      final android = androidControl
          ? _AndroidPicture(
              viewport: constraints.biggest,
              source: Size(session.width.toDouble(), session.height.toDouble()),
              padding: panelView ? EdgeInsets.zero : MediaQuery.viewPaddingOf(context).copyWith(
                top: MediaQuery.paddingOf(context).top,
              ),
              panBasis: _androidPanBasis,
              ime: MediaQuery.viewInsetsOf(context).bottom,
              controls: _androidOcclusion.value,
              scale: _mobileZoomScale,
              focus: _androidFocus,
            )
          : null;
      return Stack(
        key: _surfaceKey,
        fit: StackFit.expand,
        children: [
          // Video surface with zoom/pan & pointer dispatch
          Positioned.fill(
            child: Padding(
              padding: EdgeInsets.only(top: videoTop),

              child: progress ?? captureBoundary(_VideoViewport(
                textureId: state.activeTextureId,
                mobileHdr: session.mobileHdr,
                desktopFrame: frame ?? macPlane ?? (mac && session.hdrInput ? desktopHdr : null),
                isFailed: session.isFailed,
                hostDisconnected: session.hostDisconnected,
                sourceWidth: session.width,
                sourceHeight: session.height,
                credentialRejected: session.credentialRejected,
                trustRejectMessage: session.trustRejectMessage,
                displayName: session.displayName,
                watchOnly: session.watchOnly,
                actualSize: _actualSize,
                annotating: _annotating,
                annotations: _annotations,
                smallWindowMode: state.smallWindowMode,
                mobileInsets: mobileInsets,
                mobileCursor: state.mobileViewer && session.virtualPanel &&
                        !_mobileVirtualMouseVisible && !_mobileTrackpadMode && !session.hostDisconnected
                    ? MobileCursorOverlay(cursor: ctrl.mobileCursor,
                        source: Size(session.width.toDouble(), session.height.toDouble()))
                    : null,
                android: android,
                mobileZoomScale: _mobileZoomScale,
                mobilePanOffset: _mobilePanOffset,
                mobileTrackpadMode: _mobileTrackpadMode,
                mobileShowVirtualCursor:
                    _mobileTrackpadMode || _mobileVirtualMouseVisible,
                mobileVirtualCursor: _mobileVirtualCursor,
                onMobileTransformChanged: (scale, pan) {
                  setState(() {
                    _mobileZoomScale = scale;
                    if (android == null) {
                      _mobilePanOffset = pan;
                    } else {
                      _androidFocus = android.focusFor(pan, scale);
                      _androidPanBasis = android.fitted;
                    }
                  });
                },
                onMobileVirtualCursorChanged: (norm) {
                  setState(() => _mobileVirtualCursor = norm);
                },
                pointerEpoch: pointerEpoch,
                desktopPointer: _desktopPointer,
                shellRemote: session.shellFileDrag && !session.viewOnlyLocked &&
                        _menuAnchor == null && _safetyAnchor == null &&
                        _networkAnchor == null && !_localDialogOpen
                    ? session.remoteId
                    : null,
                shellClipKey: _surfaceKey,
                shellTopInset: state.fullscreen
                    ? (showTopBar ? barHeight : 12)
                    : barHeight,
                shellDisplayRevision: session.shellDisplayRevision,
                shellForSessionWindow: state.sessionViewId != null,
                remoteCursor: _displayCursor(
                  session.cursor, session.cursorMode, session.menuCursor,
                ),
                pointerLocked: _pointerLocked && !_altPointer && session.cursorMode != 1,
                onDesktopHoverChanged: (inside) {
                  if (_pointerInsideSurface == inside) return;
                  _pointerInsideSurface = inside;
                  _syncPointerLockAndCursor();
                },
                onPinchZoom: (normX, normY, scaleDelta, phase) {
                  ctrl.sendTrackpadGesture(
                    kind: 'pinch',
                    phase: phase,
                    normX: normX,
                    normY: normY,
                    delta: scaleDelta,
                  );
                },
                onTrackpadScroll: (normX, normY, dx, dy, phase) {
                  ctrl.sendTrackpadGesture(
                    kind: 'scroll',
                    phase: phase,
                    normX: normX,
                    normY: normY,
                    dx: dx,
                    dy: dy,
                  );
                },
                onAnnotationStroke: (points, color, width) {
                  ctrl.sendRemoteAnnotation(
                    action: 'stroke',
                    color: color.toARGB32(),
                    width: width,
                    points: points,
                  );
                },
                transformController: _transformCtrl,
                onScaleChanged: _updateZoomScale,
                onPointerEvent: (flag, nx, ny, wheel, isHover) {
                  if (!mounted || pointerEpoch != _pointerEpoch) return;
                  final agent = _agentAccess.currentState;
                  // Hovering over the video en route to Pause must not move
                  // the host pointer in the middle of an agent drag.
                  if (agent != null && agent.agent.paired && !agent.agent.paused) {
                    if (isHover) return;
                    agent.pause();
                  }
                  final now = DateTime.now();
                  if (now.difference(_lastLocalPointerActiveAt).inMilliseconds >= 250) {
                    _hiddenDuringActiveMotionSince = null;
                  }
                  _lastLocalPointerActiveAt = now;
                  // A stationary cursor snapshot causes no widget rebuild. Check
                  // sustained motion here too, without polling the whole session.
                  if (_idleAutoHideSuppressed && flag == 0 && !_autoLockEscaped) {
                    _hiddenDuringActiveMotionSince ??= now;
                    if (now.difference(_hiddenDuringActiveMotionSince!).inMilliseconds >= 900) {
                      _syncPointerLockAndCursor();
                    }
                  }
                  if (isRemoteButtonDown(flag) && _canFocusViewport) {
                    // Do not take focus from the Android IME when selecting
                    // a remote field with the keyboard already open.
                    if (!_focusNode.hasPrimaryFocus &&
                        !(androidControl && _androidOcclusion.value.bottom > 0)) {
                      _focusNode.requestFocus();
                    }
                    if (_autoLockEscaped) {
                      _autoLockEscaped = false;
                      _syncPointerLockAndCursor();
                    }
                  }
                  if (isHover && _altHoverGuard != null) return;
                  if (!isHover) {
                    _cancelAltHoverGuard();
                    _resumeSuspendedModifiers();
                  }
                  // While native pointer lock is active, relative deltas arrive
                  // via onRelativeMouseDelta; suppress absolute move warps so
                  // center-locked games never see conflicting absolute moves.
                  if (flag == 0) {
                    // The requested route changes before the unlock reply.
                    if (!_altPointer && _pointerLockRequested) return;
                    if (session.menuCursor) _showMenuCursor();
                  }
                  if (_altPointer && isRemoteButtonDown(flag)) {
                    _altClicked = true;
                    _altButtons.add(flag);
                  }
                  ctrl.sendMouse(
                    actionFlag: flag,
                    normX: nx,
                    normY: ny,
                    wheelY: wheel,
                  );
                  if (_altPointer && _altButtons.remove(flag - 1)) _updateAltPointer();
                },
                onReconnect: () async {
                  final active = ref
                      .read(farlinkControllerProvider)
                      .activeSession;
                  if (active != null && active.remoteId == session.remoteId) {
                    await _reconnect(ctrl, active);
                  }
                },
                onDisconnect: () => unawaited(_handleMobileBack(ctrl)),
              )),
            ),
          ),

          // DirectComposition sits above Flutter. AppKit is composited in
          // the picture itself so Flutter overlays never suppress its output.
          if (!mac && desktopHdr != null)
            Positioned.fill(
              top: videoTop,
              child: IgnorePointer(
                child: Center(
                  child: AspectRatio(
                    aspectRatio: session.width / session.height,
                    child: desktopHdr,
                  ),
                ),
              ),
            ),

          // Mobile landscape immersive overlay (right-side toolbar + drawer + HUD)
          if (showSessionControls && state.mobileViewer && !session.hostDisconnected)
            MobileRemoteControlOverlay(
              key: _mobileControls,
              pictureRect: texture != null && session.isConnected &&
                      session.width > 0 && session.height > 0
                  ? android?.picture
                  : null,
              availableRect: android?.available,
              picturePanned: android?.panned ?? false,
              onDrawerPan: android == null || !session.isConnected
                  ? null
                  : (delta) {
                      // Drag events can arrive more often than frames.
                      final origin = android.originFor(_androidFocus);
                      final pan = android.clampPan(origin + delta, _mobileZoomScale);
                      setState(() {
                        _androidFocus = android.focusFor(pan, _mobileZoomScale);
                        _androidPanBasis = android.fitted;
                      });
                    },
              onOcclusionChanged: androidControl
                  ? (insets) {
                      if (mounted) _androidOcclusion.value = insets;
                    }
                  : null,
              duration: _elapsed,
              zoomScale: session.watchOnly ? _zoomScale : _mobileZoomScale,
              touchTrackpadMode: _mobileTrackpadMode,
              onToggleTouchTrackpadMode: (trackpad) =>
                  setState(() => _mobileTrackpadMode = trackpad),
              virtualCursorNorm: _mobileVirtualCursor,
              onVirtualCursorChanged: (norm) =>
                  setState(() => _mobileVirtualCursor = norm),
              virtualMouseVisible: _mobileVirtualMouseVisible,
              onVirtualMouseVisibleChanged: (visible) =>
                  setState(() => _mobileVirtualMouseVisible = visible),
              onResetZoom: _resetMobileZoom,
              onOpenTextInput: () => _enterRemoteText(ctrl),
              onDisconnect: () => unawaited(_handleMobileBack(ctrl)),
            ),

          // Top HotZone trigger strip for non-macOS desktop fullscreen mode
          if (state.fullscreen && !isMacFullscreen && !state.mobileViewer)
            Positioned(
              top: 0,
              left: 0,
              right: 0,
              height: 12,
              child: MouseRegion(
                onEnter: (_) => _showHotZone(),
                child: const SizedBox.expand(),
              ),
            ),

          // Desktop top bar: macOS fullscreen info-only notch bar, small-window bar, or standard bar
          if (!state.mobileViewer && !hasNativeNotchBar)
            AnimatedPositioned(
              key: panels?.caption,
              duration: const Duration(milliseconds: 160),
              curve: Curves.easeOut,
              top: showTopBar ? 0 : -barHeight,
              left: 0,
              right: 0,
              child: MouseRegion(
                onEnter: (_) {
                  if (!isMacFullscreen) _showHotZone();
                },
                onExit: (_) {
                  if (state.fullscreen && !isMacFullscreen) {
                    _scheduleHideHotZone();
                  }
                },
                child: isMacFullscreen
                    ? _MacFullscreenNotchTopBar(
                        title: session.displayName,
                        status: session.status,
                        traversal: session.traversal,
                        displayLabel: session.displayLabel,
                        privacyBadge: session.privacyBadge,
                        watchOnly: session.watchOnly,
                        height: barHeight,
                        notchClearance: nativeNotchW > 40
                            ? nativeNotchW + 24.0
                            : (macSafeTop > 24 ? 210.0 : 24.0),
                        duration: _elapsed,
                      )
                    : state.smallWindowMode
                    ? _SmallWindowTopBar(
                        title: session.displayName,
                        height: barHeight,
                        leadingInset: macTitleBar ? 84 : 12,
                        popOutSessionWindow: state.sessionViewId != null,
                        windowsTitleBar: windowsTitleBar,
                        opacity: state.smallWindowOpacity,
                        onOpacityChanged: ctrl.setSmallWindowOpacity,
                        onRestore: () => ctrl.setSmallWindowMode(false),
                        onOpenMenu: (anchor) => _openControlCenter(anchor),
                      )
                    : _SessionTopBar(
                        title: session.displayName,
                        status: session.status,
                        traversal: session.traversal,
                        onOpenNetwork: _openNetworkPopover,
                        displayLabel: session.displayLabel,
                        displaySources: session.displaySources,
                        activeDisplayId: session.activeDisplayId,
                        pendingDisplayId: session.pendingDisplayId,
                        onSelectDisplaySource: session.canSwitchDisplay
                            ? (source) {
                                final current = ref.read(
                                  farlinkControllerProvider,
                                );
                                final active = current.activeSession;
                                if (active != null &&
                                    active.remoteId == session.remoteId &&
                                    active.displays.binding ==
                                        session.displayBinding &&
                                    active.displays.revision ==
                                        session.displayRevision) {
                                  ctrl.selectSessionDisplay(
                                    active,
                                    source,
                                    ref.read(sessionDisplayToolProvider),
                                  );
                                }
                              }
                            : null,
                        privacyBadge: session.privacyBadge,
                        microphoneActive: session.microphoneActive,
                        microphoneRequested: session.microphoneRequested,
                        microphoneDetail: session.microphoneDetail,
                        onOpenSafety: _openSafetyPopover,
                        onToggleMicrophone: session.canToggleMicrophone
                            ? () => ctrl.toggleSessionMicrophone(
                                  session.remoteId,
                                  session.mediaBinding,
                                )
                            : null,
                        ownedVirtualKeys: session.ownedVirtualKeys,
                        canCreateMoreVirtual: session.canCreateMoreVirtual,
                        onChangeVirtualDisplay: session.canChangeVirtual
                            ? (displayKey) {
                                final active = ref
                                    .read(farlinkControllerProvider)
                                    .activeSession;
                                if (active == null ||
                                    active.remoteId != session.remoteId ||
                                    active.displays.binding !=
                                        session.displayBinding ||
                                    active.displays.revision !=
                                        session.displayRevision) {
                                  return;
                                }
                                final displays = active.displays;
                                if (displays.busy || (displayKey == null
                                    ? !displays.canCreateMoreVirtual
                                    : !displays.ownedVirtualKeys.contains(displayKey))) {
                                  return;
                                }
                                ctrl.changeSessionVirtualDisplay(
                                  active,
                                  ref.read(sessionDisplayToolProvider),
                                  create: displayKey == null,
                                  displayKey: displayKey,
                                );
                              }
                            : null,
                        windowsTitleBar: windowsTitleBar,
                        macSessionWindow:
                            macTitleBar && state.sessionViewId != null,
                        popOutSessionWindow: state.sessionViewId != null,
                        duration: _elapsed,
                        onWindowsClose: () => unawaited(_handleMobileBack(ctrl)),
                        height: barHeight,
                        leadingInset: macTitleBar ? 84 : 12,
                        mobile: state.mobileViewer,
                        onOpenMenu: (anchor) => _openControlCenter(anchor),
                        onSendText: session.isConnected && !session.watchOnly
                            ? () => _enterRemoteText(ctrl)
                            : null,
                        fullscreen: state.fullscreen,
                        showMenuButton:
                            !state.fullscreen || _hideFullscreenBall,
                        onToggleFullscreen: () =>
                            ctrl.setFullscreen(!state.fullscreen),
                      ),
              ),
            ),

          if (!state.mobileViewer)
            SessionNetworkHudOverlay(
              cardKey: panels?.hud,
              viewport: constraints.biggest,
              visible: showSessionControls && state.showStatsOverlay &&
                  !state.smallWindowMode && !session.hostDisconnected,
              duration: _elapsed,
              onClose: ctrl.toggleStatsOverlay,
            ),

                if (_networkAnchor case final anchor?)
                  Positioned.fill(
                    child: SessionNetworkPanel(
                      cardKey: panels?.network,
                      viewport: constraints.biggest,
                      visible: true,
                      anchor: anchor,
                      duration: _elapsed,
                      onClose: _closeNetworkPopover,
                      onCopyAll: () {
                        final s = _elapsed.value.inSeconds;
                        final clock = [
                          s ~/ 3600,
                          s ~/ 60 % 60,
                          s % 60,
                        ].map((n) => n.toString().padLeft(2, '0')).join(':');
                        Clipboard.setData(
                          ClipboardData(
                            text: ctrl.sessionNetworkSummary(
                              durationText: clock,
                            ),
                          ),
                        );
                        ctrl.emitToast('已复制全部网络信息');
                      },
                    ),
                  ),

          // View-mode dedicated bottom toolbar (`ViewModeToolbarView`)
          if (session.watchOnly && !state.smallWindowMode && !state.mobileViewer)
            Positioned(
              bottom: 18,
              left: 0,
              right: 0,
              child: Center(
                child: ViewModeToolbar(
                  key: panels?.toolbar,
                  zoomPercent: _zoomPercent,
                  viewOnlyLocked: session.viewOnlyLocked,
                  showSmallWindow: !state.mobileViewer,
                  smallWindowMode: state.smallWindowMode,
                  annotating: _annotating,
                  onToggleAnnotation: session.isConnected
                      ? () => setState(() => _annotating = !_annotating)
                      : null,
                  onClearAnnotations: () {
                    _annotations.clear();
                    ctrl.sendRemoteAnnotation(action: 'clear');
                  },
                  onZoomOut: () => _setZoom(_zoomScale - 0.25),
                  onZoomReset: () => _setActualSize(false),
                  onZoomIn: () => _setZoom(_zoomScale + 0.25),
                  onToggleSmallWindow: () =>
                      ctrl.setSmallWindowMode(!state.smallWindowMode),
                  onReturnToControl: () => ctrl.setWatchOnly(false),
                ),
              ),
            ),

          if (!state.mobileViewer &&
              !state.smallWindowMode &&
              state.fullscreen &&
              (isMacFullscreen || !_hideFullscreenBall))
            FloatingBallOverlay(
              key: panels?.ball,
              topInset: (isMacFullscreen && !hasNativeNotchBar) ? barHeight + 8 : 12,
              onOpen: (anchor) => _openControlCenter(anchor, fromBall: true),
            ),

                // Small-window corner opacity badge when dimmed
                if (state.smallWindowMode && state.smallWindowOpacity < 0.99)
                  Positioned(
                    right: 8,
                    bottom: 8,
                    child: Container(
                      padding: const EdgeInsets.symmetric(
                        horizontal: 6,
                        vertical: 2,
                      ),
                      decoration: BoxDecoration(
                        color: tokens.cardBg.withValues(alpha: 0.8),
                        borderRadius: BorderRadius.circular(5),
                      ),
                      child: Text(
                        '${(state.smallWindowOpacity * 100).round()}%',
                        style: TextStyle(
                          fontSize: 10,
                          color: tokens.textPrimary,
                        ),
                      ),
                    ),
                  ),
                if (_safetyAnchor case final anchor?)
                  Positioned.fill(
                    child: SessionSafetyPopover(
                      cardKey: panels?.safety,
                      privacyKey: panels?.privacy,
                      anchor: anchor,
                      onClose: _closeSafetyPopover,
                    ),
                  ),
                if (_menuAnchor case final anchor?)
                  Positioned.fill(
                    child: ControlCenterMenu(
                      hdrPanels: panels,
                      hdrHighlights: _hdrHighlights,
                      onHdrHighlights: (value) => setState(() => _hdrHighlights = value),
                      anchor: anchor,
                      invertGameY: _invertGameY,
                      onToggleGameY: () => setState(() => _invertGameY = !_invertGameY),
                      fromBall: _menuFromBall,
                      dragBarHeight: !state.fullscreen && !state.mobileViewer && showTopBar ? barHeight : 0,
                      onClose: _closeControlCenter,
                      onZoom: (factor) => _setZoom(_zoomScale * factor),
                      actualSize: _actualSize,
                      onActualSize: _setActualSize,
                      onToggleAspect: canResize ? () {
                        setState(() => ctrl.setLockWindowAspect(!ctrl.lockWindowAspect));
                      } : null,
                      onNativeSize: canResize ? () {
                        _setActualSize(false);
                        unawaited(FarlinkNativeBridge.fitWindowToRemoteAspect(
                          videoWidth: nativeWidth, videoHeight: nativeHeight,
                          topChromeHeight: barHeight, saveRestoreFrame: false, nativeSize: true,
                        ));
                      } : null,
                      pinnedToolbar: _pinToolbar,
                      onTogglePinnedToolbar: _togglePinnedToolbar,
                      fullscreenBallHidden: _hideFullscreenBall,
                      onToggleFullscreenBall: () => setState(
                        () => _hideFullscreenBall = !_hideFullscreenBall,
                      ),
                      onRequestDisconnect: () => unawaited(_handleMobileBack(ctrl)),
                    ),
                  ),
          if (!_externalFrame && !state.mobileViewer &&
              (defaultTargetPlatform == TargetPlatform.macOS ||
               defaultTargetPlatform == TargetPlatform.windows) &&
              session.isConnected && session.displayCoreLoaded && texture != null)
            Positioned(
              top: videoTop + 8,
              left: 6,
              right: 6,
              child: Align(
                alignment: Alignment.topCenter,
                child: McpAccess(
                  key: _agentAccess,
                  controller: ctrl,
                  identity: (session.remoteId, session.mediaBinding, texture,
                      session.displayBinding, session.activeDisplayId,
                      session.watchOnly, session.viewOnlyLocked),
                  panelKey: panels?.agent,
                  canPrompt: () => mounted && !_localDialogOpen &&
                      _menuAnchor == null && _networkAnchor == null &&
                      _safetyAnchor == null && !_pointerLocked &&
                      ModalRoute.isCurrentOf(context) != false,
                  onDialog: (visible) {
                    if (!mounted) return;
                    setState(() => _localDialogOpen = visible);
                    if (visible) _releaseInput();
                    _syncViewportFocus();
                    _syncPointerLockAndCursor();
                  },
                ),
              ),
            ),
        ],
      );
    }

    // Measuring the keyboard and side panel must not rebuild the session root.
    final viewportStack = androidControl
        ? ListenableBuilder(
            listenable: _androidOcclusion,
            builder: (_, _) => LayoutBuilder(builder: buildViewport),
          )
        : LayoutBuilder(builder: buildViewport);
    final focusRoot = Focus(
      focusNode: _focusNode,
      autofocus: true,
      onKeyEvent: _handleKeyEvent,
      child: ColoredBox(
        color: const Color(0xFF0A0B0E),
        child: panelView
            ? Padding(
                padding: DisplayPanel.of(View.of(context)).padding,
                child: MediaQuery.removePadding(
                  context: context,
                  removeLeft: true, removeRight: true, removeTop: true, removeBottom: true,
                  child: viewportStack,
                ),
              )
            : state.mobileViewer
            ? SafeArea(
                top: false,
                bottom: false,
                left: true,
                right: true,
                child: viewportStack,
              )
            : SafeArea(top: !isMacFullscreen, child: viewportStack),
      ),
    );
    if (!state.mobileViewer) {
      return Listener(
        onPointerDown: (event) {
          _imeCaret = event.position;
          _androidEditor?.setCaret(_imeCaret);
        },
        child: focusRoot,
      );
    }
    return PopScope(
      canPop: false,
      onPopInvokedWithResult: (didPop, _) {
        if (didPop ||
            (_mobileControls.currentState?.dismissAndroidControl() ?? false)) {
          return;
        }
        unawaited(_handleMobileBack(ctrl));
      },
      child: focusRoot,
    );
  }
}

typedef _RemotePointerDispatch = void Function(
  int flag,
  double x,
  double y,
  double wheel,
  bool isHover,
);

// macOS composites BGRA and HDR on a native video plane. Windows publishes
// the HDR plane's geometry after layout. Only HDR negotiates a host change.
class _DesktopVideoPlane extends StatefulWidget {
  const _DesktopVideoPlane({super.key, required this.texture, required this.visible,
    this.onResult, required this.panels, required this.highlights, this.macSdr = false});
  final bool macSdr;
  final WindowsHdrPanels? panels;
  final int highlights;
  final int texture;
  final bool visible;
  final ValueChanged<bool>? onResult;

  @override
  State<_DesktopVideoPlane> createState() => _DesktopVideoPlaneState();
}

class _DesktopVideoPlaneState extends State<_DesktopVideoPlane> {
  Timer? _probe;
  int _revision = 0;
  int _reported = 0;
  final _waitingForOutput = Stopwatch();
  int? _appKitViewId;
  bool _fallback = false;

  (Rect, bool, int)? _lastLayout;
  Int32List? _lastPanels;

  // Submenus and the floating toolbar can move without rebuilding the
  // viewport. Observe existing frames only. This never requests a frame.
  void _afterFrame(Duration _) {
    if (!mounted) return;
    unawaited(_sync(geometryOnly: true));
    WidgetsBinding.instance.addPostFrameCallback(_afterFrame);
  }

  @override
  void initState() {
    super.initState();
    if (widget.panels != null) WidgetsBinding.instance.addPostFrameCallback(_afterFrame);
  }

  Future<void> _sync({bool geometryOnly = false}) async {
    if (!mounted || _fallback) return;
    final box = context.findRenderObject() as RenderBox?;
    if (box == null || !box.hasSize || box.size.isEmpty) return;
    final panels = widget.panels;
    final int revision;
    int status;
    if (defaultTargetPlatform == TargetPlatform.macOS) {
      revision = ++_revision;
      final id = _appKitViewId;
      status = id == null ? 0 : await FarlinkNativeBridge.macSurfaceStatus(widget.texture, id);
    } else {
      final ratio = View.of(context).devicePixelRatio;
      final rect = box.localToGlobal(Offset.zero) * ratio & (box.size * ratio);
      final layout = (rect, widget.visible, widget.highlights);
      final regions = panels?.measure(ratio, rect);
      if (geometryOnly && layout == _lastLayout && listEquals(_lastPanels, regions)) return;
      _lastLayout = layout;
      _lastPanels = regions;
      revision = ++_revision;
      status = await FarlinkNativeBridge.hdrViewport(
        widget.texture, rect.left.round(), rect.top.round(),
        rect.width.round(), rect.height.round(), widget.visible,
        panels: regions, highlights: widget.highlights,
      );
    }
    if (!mounted || revision != _revision) return;
    // Count only visible startup time. Keep an established surface mounted
    // through menus and geometry changes.
    if (widget.visible && status == 0) {
      _waitingForOutput.start();
      if (_waitingForOutput.elapsed >= const Duration(seconds: 6)) status = -1;
    } else {
      _waitingForOutput
        ..stop()
        ..reset();
    }
    if (widget.visible && status != 0 && status != _reported) {
      _reported = status;
      if (widget.macSdr && status < 0) {
        _probe?.cancel();
        setState(() => _fallback = true);
        return;
      }
      widget.onResult?.call(status > 0);
    }
    _probe?.cancel();
    if (status >= 0) _probe = Timer(Duration(milliseconds: status == 0 ? 300 : 1500), _sync);
  }

  @override
  Widget build(BuildContext context) {
    MediaQuery.sizeOf(context);
    if (_fallback) return Texture(textureId: widget.texture, filterQuality: FilterQuality.medium);
    if (widget.panels == null) WidgetsBinding.instance.addPostFrameCallback((_) => _sync());
    if (defaultTargetPlatform == TargetPlatform.macOS) {
      return AppKitView(
        viewType: 'cn.farlink.app/hdr',
        creationParams: widget.macSdr ? {'sdr': widget.texture} : widget.texture,
        creationParamsCodec: const StandardMessageCodec(),
        hitTestBehavior: PlatformViewHitTestBehavior.transparent,
        onPlatformViewCreated: (id) {
          _appKitViewId = id;
          WidgetsBinding.instance.addPostFrameCallback((_) => _sync());
        },
      );
    }
    return const SizedBox.expand();
  }

  @override
  void dispose() {
    _probe?.cancel();
    if (defaultTargetPlatform == TargetPlatform.windows) {
      unawaited(FarlinkNativeBridge.hdrViewport(widget.texture, 0, 0, 0, 0, false));
    }
    super.dispose();
  }
}

class _AndroidHdrSurface extends StatelessWidget {
  const _AndroidHdrSurface(this.textureId);
  final int textureId;

  @override
  Widget build(BuildContext context) => PlatformViewLink(
    key: ValueKey(textureId),
    viewType: 'cn.farlink.app/hdr',
    surfaceFactory: (_, controller) => AndroidViewSurface(
      controller: controller as AndroidViewController,
      hitTestBehavior: PlatformViewHitTestBehavior.transparent,
      gestureRecognizers: const {},
    ),
    onCreatePlatformView: (params) => PlatformViewsService.initExpensiveAndroidView(
      id: params.id,
      viewType: params.viewType,
      layoutDirection: TextDirection.ltr,
      creationParamsCodec: const StandardMessageCodec(),
      creationParams: textureId,
    )
      ..addOnPlatformViewCreatedListener(params.onPlatformViewCreated)
      ..create(),
  );
}

class _VideoViewport extends StatelessWidget {
  const _VideoViewport({
    required this.textureId,
    required this.mobileHdr,
    required this.desktopFrame,
    required this.isFailed,
    required this.hostDisconnected,
    required this.sourceWidth,
    required this.sourceHeight,
    required this.credentialRejected,
    this.trustRejectMessage,
    required this.displayName,
    required this.watchOnly,
    required this.actualSize,
    required this.annotating,
    required this.annotations,
    required this.smallWindowMode,
    required this.mobileInsets,
    required this.mobileCursor,
    required this.android,
    required this.mobileZoomScale,
    required this.mobilePanOffset,
    required this.mobileTrackpadMode,
    required this.mobileShowVirtualCursor,
    required this.mobileVirtualCursor,
    required this.onMobileTransformChanged,
    required this.onMobileVirtualCursorChanged,
    required this.pointerEpoch,
    required this.desktopPointer,
    required this.shellRemote,
    required this.shellClipKey,
    required this.shellTopInset,
    required this.shellDisplayRevision,
    this.shellForSessionWindow = false,
    this.remoteCursor = RemoteCursorState.initial,
    this.pointerLocked = false,
    this.onDesktopHoverChanged,
    this.onPinchZoom,
    this.onTrackpadScroll,
    this.onAnnotationStroke,
    required this.transformController,
    required this.onScaleChanged,
    required this.onPointerEvent,
    required this.onReconnect,
    required this.onDisconnect,
  });

  final int? textureId;
  final bool mobileHdr;
  final Widget? desktopFrame;
  final bool isFailed;
  final bool hostDisconnected;
  final int sourceWidth;
  final int sourceHeight;
  final bool credentialRejected;
  final String? trustRejectMessage;
  final String displayName;
  final bool watchOnly;
  final bool actualSize;
  final bool annotating;
  final ViewAnnotations annotations;
  final bool smallWindowMode;
  final EdgeInsets? mobileInsets;
  final Widget? mobileCursor;
  final _AndroidPicture? android;
  final double mobileZoomScale;
  final Offset mobilePanOffset;
  final bool mobileTrackpadMode;
  final bool mobileShowVirtualCursor;
  final Offset mobileVirtualCursor;
  final void Function(double scale, Offset pan) onMobileTransformChanged;
  final ValueChanged<Offset> onMobileVirtualCursorChanged;
  final int pointerEpoch;
  final GlobalKey<_RemotePointerSurfaceState> desktopPointer;
  final String? shellRemote;
  final GlobalKey shellClipKey;
  final double shellTopInset;
  final (int?, int) shellDisplayRevision;
  final bool shellForSessionWindow;
  final RemoteCursorState remoteCursor;
  final bool pointerLocked;
  final ValueChanged<bool>? onDesktopHoverChanged;
  final void Function(double normX, double normY, double scaleDelta, int phase)?
      onPinchZoom;
  final void Function(double normX, double normY, double dx, double dy, int phase)?
      onTrackpadScroll;
  final void Function(List<Offset> points, Color color, double width)?
      onAnnotationStroke;
  final TransformationController transformController;
  final ValueChanged<double> onScaleChanged;
  final _RemotePointerDispatch onPointerEvent;
  final VoidCallback onReconnect;
  final VoidCallback onDisconnect;

  @override
  Widget build(BuildContext context) {
    // Independent small-window error view (`ControlDeviceSmallWindowErrorView`)
    if (credentialRejected || isFailed) {
      final endedByHost = hostDisconnected && !credentialRejected;
      return Center(
        child: Padding(
          padding: const EdgeInsets.all(16),
          child: Column(
            mainAxisSize: MainAxisSize.min,
            children: [
              Icon(
                endedByHost ? LucideIcons.monitorOff : LucideIcons.wifiOff,
                size: 28,
                color: endedByHost
                    ? const Color(0xFF94A3B8)
                    : const Color(0xFFEF4444),
              ),
              const SizedBox(height: 10),
              Text(
                credentialRejected
                    ? '身份验证失败'
                    : endedByHost
                    ? '对方已结束本次远程会话'
                    : smallWindowMode
                    ? '画面已断开'
                    : '与 $displayName 的连接已中断',
                style: const TextStyle(
                  fontSize: 13,
                  fontWeight: FontWeight.w600,
                  color: Color(0xFFF3F4F6),
                ),
              ),
              if (trustRejectMessage case final reason? when !endedByHost) ...[
                const SizedBox(height: 6),
                Text(
                  reason,
                  textAlign: TextAlign.center,
                  style: const TextStyle(
                    fontSize: 11.5,
                    color: Color(0xFFD1D5DB),
                  ),
                ),
              ],
              const SizedBox(height: 12),
              Row(
                mainAxisSize: MainAxisSize.min,
                children: [
                  if (!endedByHost) ...[
                    ShadButton(
                      size: ShadButtonSize.sm,
                      onPressed: onReconnect,
                      child: const Text('重新连接'),
                    ),
                    const SizedBox(width: 8),
                  ],
                  ShadButton.outline(
                    size: ShadButtonSize.sm,
                    onPressed: onDisconnect,
                    child: const Text('返回列表'),
                  ),
                ],
              ),
            ],
          ),
        ),
      );
    }

    return LayoutBuilder(
      builder: (context, constraints) {
        final source = Size(sourceWidth.toDouble(), sourceHeight.toDouble());
        final fitted = applyBoxFit(
          BoxFit.contain,
          source,
          constraints.biggest,
        ).destination;
        if (fitted.isEmpty) return const SizedBox.shrink();
        final dpr = MediaQuery.devicePixelRatioOf(context);
        final pixelScale = actualSize
            ? source.width / (dpr * fitted.width)
            : 1.0;
        final insets = mobileInsets;
        if (insets != null && !watchOnly) {
          return ClipRect(
            child: _MobileZoomPointerViewport(
              key: ValueKey(pointerEpoch),
              textureId: textureId!,
              hdr: mobileHdr,
              viewportSize: constraints.biggest,
              fittedSize: android?.fitted ?? fitted,
              android: android,
              insets: insets,
              zoomScale: mobileZoomScale,
              panOffset: android?.picture.topLeft ?? mobilePanOffset,
              trackpadMode: mobileTrackpadMode,
              showVirtualCursor: mobileShowVirtualCursor,
              displayCursor: mobileCursor,
              virtualCursorNorm: mobileVirtualCursor,
              onTransformChanged: onMobileTransformChanged,
              onVirtualCursorChanged: onMobileVirtualCursorChanged,
              send: onPointerEvent,
            ),
          );
        }
        final video = mobileHdr
            ? _AndroidHdrSurface(textureId!)
            : desktopFrame ?? Texture(textureId: textureId!, filterQuality: FilterQuality.medium);
        final picture = Center(
          child: SizedBox.fromSize(
            size: fitted,
            child: watchOnly
                ? Stack(
                    fit: StackFit.expand,
                    children: [
                      video,
                      ?mobileCursor,
                      ViewAnnotationSurface(
                        model: annotations,
                        enabled: annotating,
                        onStrokeCompleted: onAnnotationStroke,
                      ),
                    ],
                  )
                : _RemotePointerSurface(
                    key: desktopPointer,
                    video: video,
                    size: fitted,
                    shellRemote: shellRemote,
                    shellClipKey: shellClipKey,
                    shellTopInset: shellTopInset,
                    shellDisplayRevision: shellDisplayRevision,
                    shellForSessionWindow: shellForSessionWindow,
                    remoteCursor: remoteCursor,
                    pointerLocked: pointerLocked,
                    onHoverChanged: onDesktopHoverChanged,
                    onPinchZoom: onPinchZoom != null
                        ? (pos, delta, phase) {
                            final nx = fitted.width > 0
                                ? (pos.dx / fitted.width).clamp(0.0, 1.0)
                                : 0.5;
                            final ny = fitted.height > 0
                                ? (pos.dy / fitted.height).clamp(0.0, 1.0)
                                : 0.5;
                            onPinchZoom!(nx, ny, delta, phase);
                          }
                        : null,
                    onTrackpadScroll: onTrackpadScroll != null
                        ? (pos, dx, dy, phase) {
                            final nx = fitted.width > 0
                                ? (pos.dx / fitted.width).clamp(0.0, 1.0)
                                : 0.5;
                            final ny = fitted.height > 0
                                ? (pos.dy / fitted.height).clamp(0.0, 1.0)
                                : 0.5;
                            onTrackpadScroll!(nx, ny, dx, dy, phase);
                          }
                        : null,
                    mobileLayout: null,
                    send: onPointerEvent,
                  ),
          ),
        );
        final scaled = pixelScale == 1
            ? picture
            : Transform.scale(scale: pixelScale, child: picture);
        if (!watchOnly) return ClipRect(child: scaled);
        final margin = pixelScale > 1
            ? EdgeInsets.symmetric(
                horizontal:
                    math.max(
                      0,
                      fitted.width * pixelScale - constraints.maxWidth,
                    ) /
                    2,
                vertical:
                    math.max(
                      0,
                      fitted.height * pixelScale - constraints.maxHeight,
                    ) /
                    2,
              )
            : EdgeInsets.zero;
        return InteractiveViewer(
          transformationController: transformController,
          minScale: 0.5,
          maxScale: 4.0,
          boundaryMargin: margin,
          panEnabled: !annotating,
          scaleEnabled: !annotating,
          onInteractionUpdate: (_) =>
              onScaleChanged(transformController.value.getMaxScaleOnAxis()),
          child: scaled,
        );
      },
    );
  }
}

// Both the video and the floating controls are laid out in this Stack's local
// logical pixels. Horizontal cutouts have already been consumed by SafeArea.
class _AndroidPicture {
  _AndroidPicture({
    required Size viewport,
    required Size source,
    required EdgeInsets padding,
    required Size? panBasis,
    required double ime,
    required EdgeInsets controls,
    required this.scale,
    required Offset focus,
  }) {
    // Fit only to the permanent viewport. Transient UI updates the gesture
    // limits below, never the texture transform or its coordinate system.
    final top = math.min(viewport.height, padding.top);
    final frame = Rect.fromLTRB(
      0, top, viewport.width, math.max(top, viewport.height - padding.bottom),
    );
    _center = frame.center;
    fitted = applyBoxFit(BoxFit.contain, source, frame.size).destination;
    final size = fitted * scale;
    final origin = originFor(focus);
    // Refit after rotation or a change of source aspect ratio only.
    picture = (panBasis != null && panBasis != fitted
        ? _limit(origin, frame, size)
        : origin) & size;
    final bottom = math.max(top, math.min(frame.bottom,
        viewport.height - ime - controls.bottom));
    available = Rect.fromLTRB(
      0,
      math.min(top + controls.top, bottom),
      math.max(0.0, viewport.width - controls.right),
      bottom,
    );
    // A floating IME reports no inset. Its position is unknown, so let the
    // user move a covered field out from under it in either direction.
    _floatingIme = ime == 0 && controls.bottom > 0 &&
        controls.bottom <= MobileUuKeyboardPanel.imeBarHeight + padding.bottom;
    panAtFit = panned || _floatingIme || ime > 0 || controls.bottom > 0 ||
        picture.right > available.right + .01;
  }

  final double scale;
  late final Offset _center;
  late final Rect available;
  late final Size fitted;
  late final Rect picture;
  late final bool panAtFit;
  late final bool _floatingIme;
  bool get panned => (picture.center - _center).distanceSquared > .01;

  Offset originFor(Offset focus) => _center -
      Offset(fitted.width * scale * focus.dx, fitted.height * scale * focus.dy);

  Offset focusFor(Offset origin, double scale) {
    if (fitted.isEmpty) return const Offset(.5, .5);
    final delta = _center - origin;
    return Offset(
      delta.dx / (fitted.width * scale),
      delta.dy / (fitted.height * scale),
    );
  }

  Offset _limit(Offset origin, Rect area, Size size, {Offset? keep, bool floating = false}) {
    double limit(double value, double start, double end, double extent, double? prior) {
      var low = math.min(start, end - extent);
      var high = math.max(start, end - extent);
      if (floating) {
        final margin = math.min(extent, end - start) / 2;
        low -= margin;
        high += margin;
      }
      // If a control closed while panned, allow a gradual drag back instead
      // of jumping to the new limit on the next pixel of movement.
      if (prior != null) {
        low = math.min(low, prior);
        high = math.max(high, prior);
      }
      return value.clamp(low, high);
    }
    return Offset(
      limit(origin.dx, area.left, area.right, size.width, keep?.dx),
      limit(origin.dy, area.top, area.bottom, size.height, keep?.dy),
    );
  }

  Offset clampPan(Offset origin, double nextScale) => _limit(
    origin, available, fitted * nextScale,
    keep: nextScale == scale ? picture.topLeft : null,
    floating: _floatingIme,
  );
}

enum _MobileTwoFingerGesture { undecided, scrollWheel, pinchZoom }

/// Mobile interactive viewport supporting:
/// - Direct touch or virtual cursor trackpad single-finger control
/// - Two-finger vertical & horizontal swipe -> remote vertical/horizontal wheel
/// - Two-finger pinch -> focal-anchored zoom (0.5x–4x on Android, 1x–4x on iOS)
/// - Two-finger tap -> remote right-click
class _MobileZoomPointerViewport extends StatefulWidget {
  const _MobileZoomPointerViewport({
    super.key,
    required this.textureId,
    required this.hdr,
    required this.viewportSize,
    required this.fittedSize,
    required this.android,
    required this.insets,
    required this.zoomScale,
    required this.panOffset,
    required this.trackpadMode,
    required this.showVirtualCursor,
    required this.displayCursor,
    required this.virtualCursorNorm,
    required this.onTransformChanged,
    required this.onVirtualCursorChanged,
    required this.send,
  });

  final int textureId;
  final bool hdr;
  final Size viewportSize;
  final Size fittedSize;
  final _AndroidPicture? android;
  final EdgeInsets insets;
  final double zoomScale;
  final Offset panOffset;
  final bool trackpadMode;
  final bool showVirtualCursor;
  final Widget? displayCursor;
  final Offset virtualCursorNorm;
  final void Function(double scale, Offset pan) onTransformChanged;
  final ValueChanged<Offset> onVirtualCursorChanged;
  final _RemotePointerDispatch send;

  @override
  State<_MobileZoomPointerViewport> createState() =>
      _MobileZoomPointerViewportState();
}

class _MobileZoomPointerViewportState
    extends State<_MobileZoomPointerViewport> {
  static const Duration _kTwoFingerGrace = Duration(milliseconds: 50);
  static const Duration _kZoomedLongPressDelay = Duration(milliseconds: 300);
  static const double _kMobileWheelGain = 2.0;

  int? _primaryPointer;
  int _buttons = 0;
  bool _primaryIsTouch = true;
  bool _useCurrentTransform = false;
  bool _trackpadMoved = false;
  Offset? _pendingTrackpadCursor;
  // Lock the gesture's meaning at Down. A panel closing during a pan must
  // never turn its remaining movement into a remote mouse down.
  bool _panGesture = false;
  bool _singleFingerPanning = false;
  bool _zoomedLongPressDragging = false;
  Timer? _zoomedLongPressTimer;
  Offset? _singleFingerPanStartPos;
  Offset _singleFingerPanStartOffset = Offset.zero;
  Timer? _pendingTouchDownTimer;
  Offset? _pendingTouchDownNorm;
  int _pendingTouchDownButtons = 0;
  bool _hasPendingTouchDown = false;
  Offset? _lastPrimaryPos;
  Offset? _lastValidNorm;
  Duration? _firstTouchDownStamp;

  final Map<int, Offset> _touchPoints = <int, Offset>{};
  final Map<int, Offset> _touchStartPoints = <int, Offset>{};
  bool _twoFingerActive = false;
  _MobileTwoFingerGesture _twoFingerGesture = _MobileTwoFingerGesture.undecided;
  Offset? _twoFingerStartMid;
  Offset? _twoFingerLastMid;
  double _twoFingerStartDist = 0;
  double _twoFingerMaxDrift = 0;
  double _pinchStartScale = 1.0;
  Offset _pinchStartPan = Offset.zero;

  @override
  void dispose() {
    _pendingTouchDownTimer?.cancel();
    _pendingTouchDownTimer = null;
    _zoomedLongPressTimer?.cancel();
    _zoomedLongPressTimer = null;
    super.dispose();
  }

  void _cancelZoomedLongPress() {
    _zoomedLongPressTimer?.cancel();
    _zoomedLongPressTimer = null;
    _zoomedLongPressDragging = false;
  }

  @override
  void didUpdateWidget(covariant _MobileZoomPointerViewport oldWidget) {
    super.didUpdateWidget(oldWidget);
    _pendingTrackpadCursor = null;
    if (widget.viewportSize == oldWidget.viewportSize &&
        widget.fittedSize == oldWidget.fittedSize &&
        widget.insets == oldWidget.insets &&
        widget.android?.available == oldWidget.android?.available) {
      return;
    }
    if (_primaryPointer != null) {
      _flushPendingTouchDown();
      _useCurrentTransform = true;
      if (_panGesture) {
        _singleFingerPanStartPos = _lastPrimaryPos;
        _singleFingerPanStartOffset = widget.panOffset;
      }
    }
    if (widget.android != null && _twoFingerActive && _touchPoints.length == 2) {
      _useCurrentTransform = true;
      _twoFingerStartMid = _twoFingerLastMid = _midpoint();
      _twoFingerStartDist = math.max(1.0, _pairDistance());
      _pinchStartScale = widget.zoomScale;
      _pinchStartPan = widget.panOffset;
      _touchStartPoints.addAll(_touchPoints);
    }
  }

  void _cancelPendingTouchDown() {
    _pendingTouchDownTimer?.cancel();
    _pendingTouchDownTimer = null;
    _hasPendingTouchDown = false;
    _pendingTouchDownNorm = null;
    _pendingTouchDownButtons = 0;
  }

  void _flushPendingTouchDown() {
    _pendingTouchDownTimer?.cancel();
    _pendingTouchDownTimer = null;
    if (!_hasPendingTouchDown) return;
    final norm = _pendingTouchDownNorm;
    final buttons = _pendingTouchDownButtons;
    _hasPendingTouchDown = false;
    _pendingTouchDownNorm = null;
    _pendingTouchDownButtons = 0;
    if (mounted && norm != null && buttons != 0) {
      _buttonsChanged(buttons, norm);
    }
  }

  // The overlay clamps its arrow to the visible picture. Start each input
  // there, even when a layout change moved the old cursor behind the IME.
  // Multiple moves can arrive between two paints.
  Offset _trackpadTarget([Offset delta = Offset.zero]) {
    final android = widget.android;
    final picture = _pictureRect;
    var cursor = widget.virtualCursorNorm;
    if (android != null) {
      final visible = android.available.intersect(picture);
      if (visible.isEmpty) return cursor;
      cursor = _pendingTrackpadCursor ?? Offset(
        cursor.dx.clamp(
          (visible.left - picture.left) / picture.width,
          (visible.right - picture.left) / picture.width,
        ),
        cursor.dy.clamp(
          (visible.top - picture.top) / picture.height,
          (visible.bottom - picture.top) / picture.height,
        ),
      );
    }
    final next = Offset(
      (cursor.dx + delta.dx / picture.width).clamp(0.0, 1.0),
      (cursor.dy + delta.dy / picture.height).clamp(0.0, 1.0),
    );
    if (android != null) {
      _pendingTrackpadCursor = next;
      if (delta != Offset.zero) {
        // Continue moving across a zoomed desktop by scrolling the picture
        // under the pointer when it reaches a clear edge.
        final area = android.available;
        final point = picture.topLeft +
            Offset(next.dx * picture.width, next.dy * picture.height);
        final edge = Offset(
          point.dx.clamp(area.left, area.right),
          point.dy.clamp(area.top, area.bottom),
        );
        if (point != edge) {
          final pan = android.clampPan(picture.topLeft + (edge - point), widget.zoomScale);
          widget.onTransformChanged(widget.zoomScale, pan);
        }
      }
    }
    if (delta != Offset.zero || next != widget.virtualCursorNorm) {
      widget.onVirtualCursorChanged(next);
    }
    return next;
  }

  void _emitTwoFingerScroll(Offset step) {
    final norm = widget.trackpadMode && widget.android != null
        ? _trackpadTarget()
        : _lastValidNorm ?? widget.virtualCursorNorm;
    final scaledDx = step.dx * _kMobileWheelGain;
    final scaledDy = step.dy * _kMobileWheelGain;
    final ax = scaledDx.abs();
    final ay = scaledDy.abs();
    if (ay >= ax * 1.5) {
      if (scaledDy != 0) _sendNorm(7, norm, scaledDy);
    } else if (ax >= ay * 1.5) {
      if (scaledDx != 0) _sendNorm(8, norm, scaledDx);
    } else {
      if (scaledDy != 0) _sendNorm(7, norm, scaledDy);
      if (scaledDx != 0) _sendNorm(8, norm, scaledDx);
    }
  }

  Offset get _pictureOrigin => widget.android != null ? Offset.zero : Offset(
    (widget.viewportSize.width - widget.fittedSize.width) / 2,
    (widget.viewportSize.height - widget.fittedSize.height) / 2,
  );

  Rect get _pictureRect => widget.android?.picture ?? Rect.fromLTWH(
    _pictureOrigin.dx + widget.panOffset.dx,
    _pictureOrigin.dy + widget.panOffset.dy,
    widget.fittedSize.width * widget.zoomScale,
    widget.fittedSize.height * widget.zoomScale,
  );

  Offset? _resolveLocalPosition(PointerEvent event) {
    if (!mounted) return null;
    if (event.kind != PointerDeviceKind.touch) {
      return event.localPosition.isFinite ? event.localPosition : null;
    }
    final Offset point;
    if (_useCurrentTransform) {
      final box = context.findRenderObject();
      if (box is! RenderBox ||
          !box.attached ||
          !box.hasSize ||
          box.size.isEmpty) {
        return null;
      }
      final det = box.getTransformTo(null).determinant();
      if (!det.isFinite || det == 0) return null;
      point = box.globalToLocal(event.position);
    } else {
      point = event.localPosition;
    }
    return point.isFinite ? point : null;
  }

  Offset _viewportToNorm(Offset vp) {
    final picture = _pictureRect;
    final norm = Offset(
      ((vp.dx - picture.left) / picture.width).clamp(0.0, 1.0),
      ((vp.dy - picture.top) / picture.height).clamp(0.0, 1.0),
    );
    _lastValidNorm = norm;
    return norm;
  }

  Offset _clampPan(Offset pan, double scale) {
    if (widget.android case final android?) return android.clampPan(pan, scale);
    if (scale <= 1.01) return Offset.zero;
    final scaledW = widget.fittedSize.width * scale;
    final scaledH = widget.fittedSize.height * scale;
    final origin = _pictureOrigin;
    final minX = math.min(0.0, widget.viewportSize.width - origin.dx - scaledW);
    final maxX = math.max(0.0, -origin.dx);
    final minY =
        math.min(0.0, widget.viewportSize.height - origin.dy - scaledH);
    final maxY = math.max(0.0, -origin.dy);
    return Offset(
      pan.dx.clamp(minX, maxX),
      pan.dy.clamp(minY, maxY),
    );
  }

  void _sendNorm(int flag, Offset norm, [double wheel = 0]) {
    widget.send(flag, norm.dx, norm.dy, wheel, flag == 0 && _buttons == 0);
  }

  void _buttonsChanged(int next, Offset norm) {
    for (final (mask, down) in remoteMouseButtons) {
      if (((_buttons ^ next) & mask) != 0) {
        _sendNorm((next & mask) != 0 ? down : down + 1, norm);
      }
    }
    _buttons = next;
  }

  Offset _midpoint() {
    if (_touchPoints.isEmpty) return Offset.zero;
    var sx = 0.0;
    var sy = 0.0;
    for (final p in _touchPoints.values) {
      sx += p.dx;
      sy += p.dy;
    }
    return Offset(sx / _touchPoints.length, sy / _touchPoints.length);
  }

  double _pairDistance() {
    if (_touchPoints.length < 2) return 0;
    final it = _touchPoints.values.iterator;
    it.moveNext();
    final a = it.current;
    it.moveNext();
    final b = it.current;
    return (a - b).distance;
  }

  bool _available(Offset position) =>
      widget.android?.available.contains(position) ?? true;

  void _onPointerDown(PointerDownEvent event) {
    final pos = _resolveLocalPosition(event);
    if (pos == null || !_available(pos)) return;
    final outsidePicture = !_pictureRect.contains(pos);
    if (event.kind == PointerDeviceKind.touch) {
      if (_touchPoints.isEmpty && !widget.trackpadMode && outsidePicture &&
          (widget.android == null ||
              (widget.zoomScale == 1 && !widget.android!.panAtFit))) {
        return;
      }
      if (_touchPoints.isEmpty) {
        _firstTouchDownStamp = event.timeStamp;
      }
      final withinTwoFingerWindow =
          !_useCurrentTransform &&
          _firstTouchDownStamp != null &&
          (event.timeStamp - _firstTouchDownStamp!).inMilliseconds <= 450;
      if (_touchPoints.isNotEmpty &&
          !_twoFingerActive &&
          !withinTwoFingerWindow) {
        return;
      }
      _touchPoints[event.pointer] = pos;
      _touchStartPoints[event.pointer] = pos;

      if (_touchPoints.length >= 2) {
        if (!_twoFingerActive) {
          _cancelPendingTouchDown();
          _cancelZoomedLongPress();
          if (_buttons != 0) {
            _buttonsChanged(0, _lastValidNorm ?? _viewportToNorm(pos));
          }
          _primaryPointer = null;
          _singleFingerPanning = false;
          _singleFingerPanStartPos = null;
          _twoFingerActive = true;
          _twoFingerGesture = _MobileTwoFingerGesture.undecided;
          final mid = _midpoint();
          _twoFingerStartMid = mid;
          _twoFingerLastMid = mid;
          _twoFingerStartDist = math.max(1.0, _pairDistance());
          _twoFingerMaxDrift = 0;
          _pinchStartScale = widget.zoomScale;
          _pinchStartPan = widget.panOffset;
        }
        return;
      }
    } else if (!_pictureRect.contains(pos)) {
      return;
    }

    if (_primaryPointer != null) return;
    _primaryPointer = event.pointer;
    _primaryIsTouch = event.kind == PointerDeviceKind.touch;
    _lastPrimaryPos = pos;
    _trackpadMoved = false;
    _singleFingerPanning = false;
    _singleFingerPanStartPos = pos;
    _singleFingerPanStartOffset = widget.panOffset;

    // A shrunken desktop or a keyboard at 1x also needs single-finger pan.
    // A hold still starts a remote drag, and a short tap still clicks.
    final android = widget.android;
    _panGesture = _primaryIsTouch && !widget.trackpadMode &&
        (android == null
            ? widget.zoomScale > 1.01
            : widget.zoomScale != 1 || android.panAtFit);
    if (_primaryIsTouch && widget.trackpadMode) return;
    if (_panGesture) {
      _cancelZoomedLongPress();
      // A small or previously panned picture can be completely behind the
      // keyboard. Empty space can pan it back but never inject an edge tap.
      if (outsidePicture) {
        _singleFingerPanning = true;
        return;
      }
      final holdPointer = event.pointer;
      final holdPos = pos;
      _zoomedLongPressTimer = Timer(_kZoomedLongPressDelay, () {
        if (!mounted ||
            _primaryPointer != holdPointer ||
            _singleFingerPanning ||
            _twoFingerActive) {
          return;
        }
        _zoomedLongPressDragging = true;
        HapticFeedback.mediumImpact();
        final norm = _viewportToNorm(_lastPrimaryPos ?? holdPos);
        _buttonsChanged(kPrimaryButton, norm);
      });
      return;
    }

    final norm = _viewportToNorm(pos);
    final nextButtons = _primaryIsTouch
        ? (event.buttons != 0 ? event.buttons : kPrimaryButton)
        : event.buttons;
    if (_primaryIsTouch) {
      // Brief grace window so two-finger scroll/pinch landing skew (~10-45ms)
      // never jumps the remote cursor or triggers a stray click before finger 2 lands.
      _cancelPendingTouchDown();
      _hasPendingTouchDown = true;
      _pendingTouchDownNorm = norm;
      _pendingTouchDownButtons = nextButtons;
      _pendingTouchDownTimer = Timer(_kTwoFingerGrace, _flushPendingTouchDown);
      return;
    }
    _buttonsChanged(nextButtons, norm);
  }

  void _onPointerMove(PointerMoveEvent event) {
    final pos = _resolveLocalPosition(event);
    if (pos == null) return;
    if (event.kind == PointerDeviceKind.touch) {
      if (_touchPoints.containsKey(event.pointer)) {
        _touchPoints[event.pointer] = pos;
      }
      if (_twoFingerActive) {
        if (_touchPoints.length < 2) return;
        final mid = _midpoint();
        final prevMid = _twoFingerLastMid ?? mid;
        final midStep = mid - prevMid;
        _twoFingerLastMid = mid;
        final curDist = math.max(1.0, _pairDistance());
        var justLockedScroll = false;
        final totalMidVec = mid - (_twoFingerStartMid ?? mid);

        if (_twoFingerGesture == _MobileTwoFingerGesture.undecided) {
          final distDelta = (curDist - _twoFingerStartDist).abs();
          final scaleRatio = curDist / _twoFingerStartDist;
          final totalMidMove = totalMidVec.distance;
          _twoFingerMaxDrift = math.max(
            _twoFingerMaxDrift,
            math.max(totalMidMove, distDelta),
          );

          // Check whether both fingers are moving in the same direction (scroll)
          // vs opposite/diverging directions (pinch zoom).
          var fingersAligned = true;
          if (_touchPoints.length >= 2) {
            final ids = _touchPoints.keys.take(2).toList(growable: false);
            final d1 = _touchPoints[ids[0]]! -
                (_touchStartPoints[ids[0]] ?? _touchPoints[ids[0]]!);
            final d2 = _touchPoints[ids[1]]! -
                (_touchStartPoints[ids[1]] ?? _touchPoints[ids[1]]!);
            if (d1.distance >= 4.0 && d2.distance >= 4.0) {
              final dot = d1.dx * d2.dx + d1.dy * d2.dy;
              fingersAligned = dot > 0;
            }
          }

          if ((!fingersAligned && distDelta >= 10) ||
              (distDelta >= 12 &&
                  (scaleRatio >= 1.07 || scaleRatio <= 0.93) &&
                  distDelta >= totalMidMove * 0.45) ||
              distDelta >= 20) {
            _twoFingerGesture = _MobileTwoFingerGesture.pinchZoom;
          } else if (fingersAligned &&
              totalMidMove >= 8.0 &&
              distDelta < 9.0 &&
              (scaleRatio - 1.0).abs() < 0.06) {
            _twoFingerGesture = _MobileTwoFingerGesture.scrollWheel;
            justLockedScroll = true;
            // Move remote cursor ONCE to the two-finger midpoint at scroll start
            // so the window under the fingers receives the scroll, then keep
            // the cursor stationary for all subsequent wheel ticks.
            final startMid = _twoFingerStartMid ?? mid;
            final midNorm = widget.trackpadMode
                ? _trackpadTarget()
                : _viewportToNorm(startMid);
            _sendNorm(0, midNorm);
          }
        }

        if (_twoFingerGesture == _MobileTwoFingerGesture.pinchZoom) {
          final rawScale = (_pinchStartScale * (curDist / _twoFingerStartDist))
              .clamp(widget.android == null ? 1.0 : 0.5, 4.0);
          final nextScale = (rawScale - 1).abs() <= .01 ? 1.0 : rawScale;
          final startMid = _twoFingerStartMid ?? mid;
          final anchorPic =
              (startMid - _pictureOrigin - _pinchStartPan) / _pinchStartScale;
          final rawPan = mid - _pictureOrigin - anchorPic * nextScale;
          final clampedPan = _clampPan(rawPan, nextScale);
          widget.onTransformChanged(nextScale, clampedPan);
        } else if (_twoFingerGesture == _MobileTwoFingerGesture.scrollWheel) {
          _emitTwoFingerScroll(justLockedScroll ? totalMidVec : midStep);
        }
        return;
      }
    }

    if (_primaryPointer != event.pointer) return;
    final prev = _lastPrimaryPos ?? pos;
    final delta = pos - prev;
    _lastPrimaryPos = pos;

    if (_primaryIsTouch && widget.trackpadMode) {
      if (!_trackpadMoved &&
          (pos - (_touchStartPoints[event.pointer] ?? pos)).distance >= 4) {
        _trackpadMoved = true;
      }
      if (_trackpadMoved) {
        _sendNorm(0, _trackpadTarget(delta));
      }
      return;
    }

    // Long-press-drag moves the remote mouse with the left button held.
    // Immediate drag pans without moving the remote mouse.
    if (_panGesture) {
      if (_zoomedLongPressDragging) {
        final norm = _viewportToNorm(pos);
        _sendNorm(0, norm);
        return;
      }
      final start = _singleFingerPanStartPos ?? pos;
      final totalDrag = pos - start;
      if (!_singleFingerPanning && totalDrag.distance >= 6) {
        _cancelZoomedLongPress();
        _singleFingerPanning = true;
      }
      if (_singleFingerPanning) {
        final clamped = _clampPan(
          _singleFingerPanStartOffset + totalDrag,
          widget.zoomScale,
        );
        widget.onTransformChanged(widget.zoomScale, clamped);
      }
      return;
    }

    if (_hasPendingTouchDown) {
      final start = _touchStartPoints[event.pointer] ?? pos;
      if ((pos - start).distance < 6) {
        return;
      }
      _flushPendingTouchDown();
    }

    final norm = _viewportToNorm(pos);
    if (widget.showVirtualCursor && !widget.trackpadMode) {
      widget.onVirtualCursorChanged(norm);
    }
    final nextButtons = _primaryIsTouch && event.buttons == 0
        ? kPrimaryButton
        : event.buttons;
    _buttonsChanged(nextButtons, norm);
    _sendNorm(0, norm);
  }

  void _onPointerEnd(PointerEvent event) {
    if (event.kind == PointerDeviceKind.touch) {
      _touchPoints.remove(event.pointer);
      _touchStartPoints.remove(event.pointer);
      if (_touchPoints.isEmpty) _firstTouchDownStamp = null;

      if (_twoFingerActive) {
        if (event is PointerCancelEvent) {
          _twoFingerGesture = _MobileTwoFingerGesture.scrollWheel;
        }
        if (_touchPoints.isEmpty) {
          if (mounted &&
              _twoFingerGesture == _MobileTwoFingerGesture.undecided &&
              _twoFingerMaxDrift < 14.0) {
            final mid = _twoFingerLastMid ?? _twoFingerStartMid;
            if (mid != null) {
              final norm = widget.trackpadMode
                  ? _trackpadTarget()
                  : _viewportToNorm(mid);
              _sendNorm(0, norm);
              _sendNorm(3, norm);
              _sendNorm(4, norm);
            }
          }
          _twoFingerActive = false;
          _twoFingerGesture = _MobileTwoFingerGesture.undecided;
          _twoFingerStartMid = null;
          _twoFingerLastMid = null;
          _twoFingerStartDist = 0;
          _twoFingerMaxDrift = 0;
          _primaryPointer = null;
          _buttons = 0;
          _useCurrentTransform = false;
          _singleFingerPanning = false;
          _singleFingerPanStartPos = null;
          _lastPrimaryPos = null;
          _lastValidNorm = null;
        }
        return;
      }
    }

    if (_primaryPointer != event.pointer) return;
    if (mounted) {
      if (_primaryIsTouch && widget.trackpadMode) {
        if (!_trackpadMoved && event is PointerUpEvent) {
          final cursor = _trackpadTarget();
          _sendNorm(0, cursor);
          _sendNorm(1, cursor);
          _sendNorm(2, cursor);
        }
      } else if (_panGesture) {
        final wasDragging = _zoomedLongPressDragging;
        _cancelZoomedLongPress();
        if (wasDragging) {
          final pos = _resolveLocalPosition(event);
          final norm = pos != null ? _viewportToNorm(pos) : _lastValidNorm;
          if (norm != null && _buttons != 0) {
            _buttonsChanged(0, norm);
          } else {
            _buttons = 0;
          }
        } else if (!_singleFingerPanning && event is PointerUpEvent) {
          final pos = _resolveLocalPosition(event) ?? _singleFingerPanStartPos;
          if (pos != null) {
            final norm = _viewportToNorm(pos);
            _sendNorm(1, norm);
            _sendNorm(2, norm);
          }
        }
      } else if (_hasPendingTouchDown) {
        if (event is PointerUpEvent) {
          final pos = _resolveLocalPosition(event);
          final norm = pos != null ? _viewportToNorm(pos) : _pendingTouchDownNorm;
          _flushPendingTouchDown();
          if (norm != null && _buttons != 0) {
            _buttonsChanged(0, norm);
          }
        } else {
          _cancelPendingTouchDown();
        }
      } else if (_buttons != 0) {
        final pos = _resolveLocalPosition(event);
        final norm = pos != null ? _viewportToNorm(pos) : _lastValidNorm;
        if (norm != null) {
          _buttonsChanged(0, norm);
        } else {
          _buttons = 0;
        }
      }
    } else {
      _cancelPendingTouchDown();
    }
    _primaryPointer = null;
    _buttons = 0;
    _useCurrentTransform = false;
    _trackpadMoved = false;
    _singleFingerPanning = false;
    _singleFingerPanStartPos = null;
    _lastPrimaryPos = null;
    _lastValidNorm = null;
  }

  @override
  Widget build(BuildContext context) {
    final origin = _pictureOrigin;
    final matrix = Matrix4.identity()
      ..translateByDouble(
        origin.dx + widget.panOffset.dx,
        origin.dy + widget.panOffset.dy,
        0,
        1,
      )
      ..scaleByDouble(widget.zoomScale, widget.zoomScale, 1, 1);

    return Listener(
      behavior: HitTestBehavior.opaque,
      onPointerHover: (event) {
        final pos = event.localPosition;
        if (!pos.isFinite || !_available(pos) || !_pictureRect.contains(pos)) {
          return;
        }
        _sendNorm(0, _viewportToNorm(pos));
      },
      onPointerDown: _onPointerDown,
      onPointerMove: _onPointerMove,
      onPointerUp: _onPointerEnd,
      onPointerCancel: _onPointerEnd,
      onPointerSignal: (event) {
        if (event is PointerScrollEvent &&
            _available(event.localPosition) &&
            _pictureRect.contains(event.localPosition)) {
          final norm = _viewportToNorm(event.localPosition);
          if (event.scrollDelta.dy != 0) {
            _sendNorm(7, norm, -event.scrollDelta.dy * 1.4);
          }
          if (event.scrollDelta.dx != 0) {
            _sendNorm(8, norm, -event.scrollDelta.dx * 1.4);
          }
        }
      },
      onPointerPanZoomUpdate: (event) {
        if (!_available(event.localPosition) ||
            !_pictureRect.contains(event.localPosition)) {
          return;
        }
        if ((event.scale - 1.0).abs() >= 0.01) return;
        final norm = _viewportToNorm(event.localPosition);
        if (event.localPanDelta.dy != 0) {
          _sendNorm(7, norm, event.localPanDelta.dy);
        }
        if (event.localPanDelta.dx != 0) {
          _sendNorm(8, norm, event.localPanDelta.dx);
        }
      },
      child: Stack(
        fit: StackFit.expand,
        children: [
          Transform(
            alignment: Alignment.topLeft,
            transform: matrix,
            child: Align(
              alignment: Alignment.topLeft,
              child: SizedBox.fromSize(
                size: widget.fittedSize,
                child: Stack(
                  fit: StackFit.expand,
                  children: [
                    if (widget.hdr)
                      _AndroidHdrSurface(widget.textureId)
                    else
                      Texture(textureId: widget.textureId, filterQuality: FilterQuality.medium),
                    ?widget.displayCursor,
                    // AndroidVirtualMouse paints the arrow in overlay space.
                    // Keep sending cursor updates, but never scale a second
                    // cursor with the video.
                    if (widget.android == null && widget.showVirtualCursor)
                      Positioned(
                        left:
                            widget.virtualCursorNorm.dx *
                                widget.fittedSize.width -
                            7,
                        top:
                            widget.virtualCursorNorm.dy *
                                widget.fittedSize.height -
                            7,
                        child: IgnorePointer(
                          child: Container(
                            width: 14,
                            height: 14,
                            decoration: BoxDecoration(
                              shape: BoxShape.circle,
                              color: const Color(0xCCFFFFFF),
                              border: Border.all(
                                color: const Color(0xFF111827),
                                width: 1.5,
                              ),
                            ),
                          ),
                        ),
                      ),
                  ],
                ),
              ),
            ),
          ),
        ],
      ),
    );
  }
}

typedef _MobilePictureLayout = ({
  Size viewport,
  EdgeInsets insets,
  double scale,
});

class _RemotePointerSurface extends StatefulWidget {
  const _RemotePointerSurface({
    super.key,
    required this.video,
    required this.size,
    required this.mobileLayout,
    required this.send,
    required this.shellRemote,
    required this.shellClipKey,
    required this.shellTopInset,
    required this.shellDisplayRevision,
    this.shellForSessionWindow = false,
    this.remoteCursor = RemoteCursorState.initial,
    this.pointerLocked = false,
    this.onHoverChanged,
    this.onPinchZoom,
    this.onTrackpadScroll,
  });
  final Widget video;
  final Size size;
  final _MobilePictureLayout? mobileLayout;
  final _RemotePointerDispatch send;
  final String? shellRemote;
  final GlobalKey shellClipKey;
  final double shellTopInset;
  final (int?, int) shellDisplayRevision;
  final bool shellForSessionWindow;
  final RemoteCursorState remoteCursor;
  final bool pointerLocked;
  final ValueChanged<bool>? onHoverChanged;
  final void Function(Offset localPosition, double scaleDelta, int phase)?
      onPinchZoom;
  final void Function(Offset localPosition, double dx, double dy, int phase)?
      onTrackpadScroll;

  @override
  State<_RemotePointerSurface> createState() => _RemotePointerSurfaceState();
}

class _RemotePointerSurfaceState extends State<_RemotePointerSurface> {
  int? _pointer;
  int _buttons = 0;
  bool _useCurrentTouchTransform = false;
  Offset? _lastTouchPoint;
  Size? _lastTouchSize;
  final Map<int, Offset> _touchPoints = <int, Offset>{};
  Duration? _firstTouchDownStamp;
  bool _twoFingerActive = false;
  bool _twoFingerScrolled = false;
  Offset? _twoFingerStartMid;
  Offset? _twoFingerLastMid;
  final int _shellToken = FarlinkNativeBridge.allocateShellToken();
  bool _shellUpdateQueued = false;
  bool _shellBound = false;
  bool _shellExportPointer = false;
  bool _shellRouteVisible = true;
  (String, Rect, Rect)? _shellGeometry;
  double _lastPanZoomScale = 1.0;
  double _pinchZoomAccum = 0.0;
  Offset _panZoomAccum = Offset.zero;
  // 0 = undecided, 1 = scroll, 2 = pinch (strictly mutually exclusive per gesture)
  int _panZoomMode = 0;
  bool _pinchModifierHeld = false;
  Duration? _lastPanZoomStamp;
  Duration? _lastPanMoveStamp;
  double _panVelX = 0.0;
  double _panVelY = 0.0;
  Offset _inertiaPosition = Offset.zero;
  Timer? _inertiaTimer;
  DateTime? _lastInertiaTickAt;
  bool _nativeContacts = false;

  void setNativeContacts(bool active) {
    _nativeContacts = active;
    if (!active) return;
    _stopTrackpadInertia();
    if (_pinchModifierHeld) {
      widget.onPinchZoom?.call(Offset.zero, 0, 2);
    } else if (_panZoomMode == 1) {
      widget.onTrackpadScroll?.call(Offset.zero, 0, 0, 2);
    }
    _pinchModifierHeld = false;
    _panZoomMode = 0;
    _panVelX = _panVelY = 0;
  }

  void _stopTrackpadInertia({bool emitPhaseEnd = true}) {
    final timer = _inertiaTimer;
    if (timer == null) return;
    timer.cancel();
    _inertiaTimer = null;
    _lastInertiaTickAt = null;
    if (emitPhaseEnd && mounted && widget.onTrackpadScroll != null) {
      widget.onTrackpadScroll!(_inertiaPosition, 0, 0, 2);
    }
  }

  void _startTrackpadInertia(Offset position) {
    final speed = Offset(_panVelX, _panVelY).distance;
    if (!speed.isFinite || speed < 90.0) {
      widget.onTrackpadScroll?.call(position, 0, 0, 2);
      return;
    }
    _inertiaTimer?.cancel();
    _inertiaPosition = position;
    _lastInertiaTickAt = DateTime.now();
    _inertiaTimer = Timer.periodic(const Duration(milliseconds: 8), (timer) {
      if (!mounted) {
        timer.cancel();
        _inertiaTimer = null;
        return;
      }
      final now = DateTime.now();
      final prev = _lastInertiaTickAt ?? now;
      _lastInertiaTickAt = now;
      final dtSec =
          (now.difference(prev).inMicroseconds / 1000000.0).clamp(0.002, 0.05);
      final stepX = _panVelX * dtSec;
      final stepY = _panVelY * dtSec;
      // Native macOS NSScrollView momentum time constant (~325 ms).
      final decay = math.exp(-dtSec / 0.325);
      _panVelX *= decay;
      _panVelY *= decay;
      if (widget.onTrackpadScroll != null) {
        if (stepX.abs() >= 0.08 || stepY.abs() >= 0.08) {
          widget.onTrackpadScroll!(
            _inertiaPosition,
            stepX * 1.8,
            stepY * 1.8,
            1,
          );
        }
      } else {
        const trackpadGain = 2.4;
        if (stepY.abs() >= 0.08) {
          _send(7, _inertiaPosition, stepY * trackpadGain);
        }
        if (stepX.abs() >= 0.08) {
          _send(8, _inertiaPosition, stepX * trackpadGain);
        }
      }
      if (Offset(_panVelX, _panVelY).distance < 18.0) {
        _stopTrackpadInertia(emitPhaseEnd: true);
      }
    });
  }


  Future<bool> _shellCommand(String op, [Map<String, Object> fields = const {}]) async {
    final core = FarlinkCoreFfi.activeInstance;
    final handle = core?.rawHandle;
    final command = core?.shellDragCommandAddress;
    if (handle == null || command == null) return false;
    return FarlinkNativeBridge.shellDragView(
      coreHandleAddress: handle.address,
      commandAddress: command,
      request: {'op': op, 'token': _shellToken, ...fields},
      forSessionWindow: widget.shellForSessionWindow,
    );
  }

  void _clearShell() {
    if (_shellGeometry == null) return;
    _shellBound = false;
    _shellGeometry = null;
    unawaited(_shellCommand('clear'));
  }

  void _scheduleShellGeometry() {
    if (!_shellRouteVisible || widget.shellRemote == null || _shellUpdateQueued) return;
    _shellUpdateQueued = true;
    WidgetsBinding.instance.addPostFrameCallback((_) {
      _shellUpdateQueued = false;
      if (mounted) _updateShellGeometry();
    });
  }

  void _updateShellGeometry() {
    final remote = widget.shellRemote;
    final box = context.findRenderObject();
    final clip = widget.shellClipKey.currentContext?.findRenderObject();
    if (!_shellRouteVisible || remote == null || box is! RenderBox || clip is! RenderBox ||
        !box.hasSize || !clip.hasSize) {
      _clearShell();
      return;
    }
    final picture = Rect.fromPoints(
      box.localToGlobal(Offset.zero),
      box.localToGlobal(box.size.bottomRight(Offset.zero)),
    );
    final clipOrigin = clip.localToGlobal(Offset.zero);
    final visible = (clipOrigin & clip.size).intersect(Rect.fromLTRB(
      clipOrigin.dx, clipOrigin.dy + widget.shellTopInset,
      clipOrigin.dx + clip.size.width, clipOrigin.dy + clip.size.height,
    ));
    if (picture.isEmpty || !picture.isFinite || visible.isEmpty || !visible.isFinite) {
      _clearShell();
      return;
    }
    final geometry = (remote, picture, visible);
    if (_shellBound && geometry == _shellGeometry) return;
    _shellGeometry = geometry;
    List<double> bounds(Rect rect) => [rect.left, rect.top, rect.width, rect.height];
    unawaited(_shellCommand('viewport', {
      'remote': remote,
      'picture': bounds(picture),
      'visible': bounds(visible),
    }).then((bound) {
      if (!mounted) return;
      if (_shellGeometry == geometry) {
        _shellBound = bound;
        if (!bound) _shellGeometry = null;
      }
    }));
  }

  @override
  void dispose() {
    _stopTrackpadInertia(emitPhaseEnd: false);
    if (_pinchModifierHeld) {
      _pinchModifierHeld = false;
      widget.onPinchZoom?.call(Offset.zero, 0, 2);
    }
    _clearShell();
    super.dispose();
  }

  MouseCursor _resolveMouseCursor() {
    if (widget.pointerLocked ||
        widget.remoteCursor.embedded ||
        !widget.remoteCursor.visible) {
      return SystemMouseCursors.none;
    }
    if (widget.remoteCursor.hasCustomImage) {
      // Let native setRemoteCursor own the custom host bitmap without Flutter
      // overriding it with a system arrow on hover.
      return MouseCursor.defer;
    }
    return switch (widget.remoteCursor.shape) {
      'pointer' => SystemMouseCursors.click,
      'text' => SystemMouseCursors.text,
      'move' => SystemMouseCursors.move,
      'grab' => SystemMouseCursors.grab,
      'grabbing' => SystemMouseCursors.grabbing,
      'ew_resize' => SystemMouseCursors.resizeLeftRight,
      'ns_resize' => SystemMouseCursors.resizeUpDown,
      'nesw_resize' => SystemMouseCursors.resizeUpRightDownLeft,
      'nwse_resize' => SystemMouseCursors.resizeUpLeftDownRight,
      'all_scroll' => SystemMouseCursors.allScroll,
      'crosshair' => SystemMouseCursors.precise,
      'wait' => SystemMouseCursors.wait,
      'progress' => SystemMouseCursors.progress,
      'not_allowed' => SystemMouseCursors.forbidden,
      'help' => SystemMouseCursors.help,
      'none' => SystemMouseCursors.none,
      _ => SystemMouseCursors.basic,
    };
  }

  @override
  void didUpdateWidget(covariant _RemotePointerSurface oldWidget) {
    super.didUpdateWidget(oldWidget);
    if (widget.shellRemote != oldWidget.shellRemote ||
        widget.shellDisplayRevision != oldWidget.shellDisplayRevision) {
      _clearShell();
    }
    if (_pointer != null &&
        widget.mobileLayout != null &&
        (widget.size != oldWidget.size ||
            widget.mobileLayout != oldWidget.mobileLayout)) {
      _useCurrentTouchTransform = true;
    }
  }

  Offset? _capturedLocation(PointerEvent event) {
    if (!mounted) return null;
    if (event.kind != PointerDeviceKind.touch || widget.mobileLayout == null) {
      return event.localPosition;
    }
    // Flutter keeps the hit-test transform from Down for a captured gesture.
    // Only remap mobile touch events if the picture moved during this gesture.
    final Offset point;
    if (_useCurrentTouchTransform) {
      final box = context.findRenderObject();
      if (box is! RenderBox ||
          !box.attached ||
          !box.hasSize ||
          box.size.isEmpty) {
        return null;
      }
      // globalToLocal returns zero when its transform cannot be inverted.
      // Don't turn that failure into an actual command at the picture corner.
      final determinant = box.getTransformTo(null).determinant();
      if (!determinant.isFinite || determinant == 0) return null;
      point = box.globalToLocal(event.position);
    } else {
      point = event.localPosition;
    }
    if (!point.isFinite) return null;
    _lastTouchPoint = point;
    _lastTouchSize = widget.size;
    return point;
  }

  void _send(int flag, Offset location, [double wheel = 0, Size? size]) {
    final picture = size ?? widget.size;
    widget.send(
      flag,
      (location.dx / picture.width).clamp(0, 1),
      (location.dy / picture.height).clamp(0, 1),
      wheel,
      flag == 0 && _buttons == 0,
    );
  }

  void _buttonsChanged(int next, Offset location, [Size? lastSafeSize]) {
    for (final (mask, down) in remoteMouseButtons) {
      if (((_buttons ^ next) & mask) != 0) {
        _send((next & mask) != 0 ? down : down + 1, location, 0, lastSafeSize);
      }
    }
    _buttons = next;
  }

  Offset _touchMidpoint() {
    if (_touchPoints.isEmpty) return Offset.zero;
    double sx = 0;
    double sy = 0;
    for (final p in _touchPoints.values) {
      sx += p.dx;
      sy += p.dy;
    }
    return Offset(sx / _touchPoints.length, sy / _touchPoints.length);
  }

  void _finish(PointerEvent event) {
    if (event.kind == PointerDeviceKind.touch) {
      _touchPoints.remove(event.pointer);
      if (_touchPoints.isEmpty) _firstTouchDownStamp = null;
      if (_twoFingerActive) {
        if (event is PointerCancelEvent) _twoFingerScrolled = true;
        if (_touchPoints.isEmpty) {
          if (mounted && !_twoFingerScrolled) {
            final mid = _twoFingerLastMid ?? _twoFingerStartMid;
            if (mid != null) {
              _send(0, mid);
              _send(3, mid);
              _send(4, mid);
            }
          }
          _twoFingerActive = false;
          _twoFingerScrolled = false;
          _twoFingerStartMid = null;
          _twoFingerLastMid = null;
          _pointer = null;
          _buttons = 0;
          _useCurrentTouchTransform = false;
          _lastTouchPoint = null;
          _lastTouchSize = null;
        }
        return;
      }
    }
    if (_pointer != event.pointer) return;
    if (_shellExportPointer) {
      _shellExportPointer = false;
      _pointer = null;
      return;
    }
    if (mounted) {
      final location = _capturedLocation(event);
      if (location != null) {
        _buttonsChanged(0, location);
      } else if (_lastTouchPoint case final last?) {
        // Release at the last dispatched position, not a stale transform.
        _buttonsChanged(0, last, _lastTouchSize);
      }
    }
    _pointer = null;
    _buttons = 0;
    _useCurrentTouchTransform = false;
    _lastTouchPoint = null;
    _lastTouchSize = null;
  }

  @override
  Widget build(BuildContext context) {
    _shellRouteVisible = ModalRoute.isCurrentOf(context) != false;
    if (_shellRouteVisible) {
      _scheduleShellGeometry();
    } else {
      _clearShell();
    }
    return RemoteDesktopMouseRegion(
      cursor: _resolveMouseCursor(),
      onEnter: (_) => widget.onHoverChanged?.call(true),
      onExit: (_) => widget.onHoverChanged?.call(false),
      child: Listener(
        behavior: HitTestBehavior.opaque,
        onPointerHover: (event) {
          // A focus or layout change can synthesize a hover at an old point.
          // It is not input and must not move the host pointer back there.
          if (event.synthesized) return;
          widget.onHoverChanged?.call(true);
          _send(0, event.localPosition);
        },
      onPointerDown: (event) {
        _stopTrackpadInertia();
        final location = _capturedLocation(event);
        if (location == null) return;
        if (event.kind == PointerDeviceKind.touch) {
          if (_touchPoints.isEmpty) {
            _firstTouchDownStamp = event.timeStamp;
          }
          final withinTwoFingerWindow =
              !_useCurrentTouchTransform &&
              _firstTouchDownStamp != null &&
              (event.timeStamp - _firstTouchDownStamp!).inMilliseconds <= 250;
          if (_touchPoints.isNotEmpty &&
              !_twoFingerActive &&
              !withinTwoFingerWindow) {
            // Preserve the captured single-finger contact after layout shifts or long holds.
            return;
          }
          _touchPoints[event.pointer] = location;
          if (_touchPoints.length >= 2) {
            if (!_twoFingerActive) {
              // Cancel any single-finger press before switching to 2-finger gesture.
              if (_buttons != 0) {
                _buttonsChanged(0, _lastTouchPoint ?? location, _lastTouchSize);
              }
              _pointer = null;
              _twoFingerActive = true;
              _twoFingerScrolled = false;
              final mid = _touchMidpoint();
              _twoFingerStartMid = mid;
              _twoFingerLastMid = mid;
            }
            return;
          }
        }
        if (_pointer != null) return;
        _pointer = event.pointer;
        if (_shellBound &&
            !widget.pointerLocked &&
            event.kind == PointerDeviceKind.mouse &&
            !HardwareKeyboard.instance.isAltPressed &&
            !HardwareKeyboard.instance.isControlPressed &&
            !HardwareKeyboard.instance.isMetaPressed &&
            (event.buttons == kPrimaryMouseButton ||
                event.buttons == kSecondaryMouseButton)) {
          // Arm native out-of-window shell export monitoring only on unmodified
          // mouse drags so Alt+click / Ctrl+click / Meta+click always reach the
          // remote host without being swallowed.
          unawaited(_shellCommand('arm', {
            'x': (location.dx / widget.size.width).clamp(0, 1),
            'y': (location.dy / widget.size.height).clamp(0, 1),
            'secondary': event.buttons == kSecondaryMouseButton,
          }));
        }
        if (event.kind == PointerDeviceKind.touch) {
          final touchButtons =
              event.buttons != 0 ? event.buttons : kPrimaryButton;
          _buttonsChanged(touchButtons, location);
          return;
        }
        _buttonsChanged(event.buttons, location);
      },
      onPointerMove: (event) {
        final location = _capturedLocation(event);
        if (location == null) return;
        if (event.kind == PointerDeviceKind.touch) {
          if (_touchPoints.containsKey(event.pointer)) {
            _touchPoints[event.pointer] = location;
          }
          if (_twoFingerActive) {
            final mid = _touchMidpoint();
            final prev = _twoFingerLastMid ?? mid;
            final delta = mid - prev;
            _twoFingerLastMid = mid;
            final start = _twoFingerStartMid ?? mid;
            if (!_twoFingerScrolled && (mid - start).distance >= 12) {
              _twoFingerScrolled = true;
            }
            if (_twoFingerScrolled) {
              if (delta.dy != 0) _send(7, mid, delta.dy);
              if (delta.dx != 0) _send(8, mid, delta.dx);
            }
            return;
          }
        }
        if (_pointer != event.pointer || _shellExportPointer) return;
        final nextButtons =
            event.kind == PointerDeviceKind.touch && event.buttons == 0
            ? kPrimaryButton
            : event.buttons;
        _buttonsChanged(nextButtons, location);
        _send(0, location);
      },
      onPointerUp: _finish,
      onPointerCancel: _finish,
      onPointerSignal: (event) {
        _stopTrackpadInertia();
        if (event is PointerScrollEvent) {
          if (event.scrollDelta.dy != 0) {
            _send(7, event.localPosition, -event.scrollDelta.dy * 1.4);
          }
          if (event.scrollDelta.dx != 0) {
            _send(8, event.localPosition, -event.scrollDelta.dx * 1.4);
          }
        }
      },
      onPointerPanZoomStart: (_) {
        _stopTrackpadInertia();
        _lastPanZoomScale = 1.0;
        _pinchZoomAccum = 0.0;
        _panZoomAccum = Offset.zero;
        _panZoomMode = 0;
        _lastPanZoomStamp = null;
        _lastPanMoveStamp = null;
        _panVelX = 0.0;
        _panVelY = 0.0;
      },
      onPointerPanZoomEnd: (event) {
        if (_pinchModifierHeld) {
          _pinchModifierHeld = false;
          widget.onPinchZoom?.call(event.localPosition, 0, 2);
        } else if (_panZoomMode == 1) {
          final pausedMs = _lastPanMoveStamp != null
              ? (event.timeStamp - _lastPanMoveStamp!).inMilliseconds
              : 999;
          if (pausedMs <= 55 && Offset(_panVelX, _panVelY).distance >= 90.0) {
            _startTrackpadInertia(event.localPosition);
          } else {
            _panVelX = 0.0;
            _panVelY = 0.0;
            widget.onTrackpadScroll?.call(event.localPosition, 0, 0, 2);
          }
        }
        _lastPanZoomScale = 1.0;
        _pinchZoomAccum = 0.0;
        _panZoomAccum = Offset.zero;
        _panZoomMode = 0;
        _lastPanZoomStamp = null;
        _lastPanMoveStamp = null;
      },
      onPointerPanZoomUpdate: (event) {
        if (_nativeContacts) return;
        // Allow two-finger pinch-in (缩小) to preempt an early micro-scroll
        // lock: spread fingers naturally shift their midpoint >= 4px before
        // NSMagnification crosses 2%, which previously trapped pinch-out in
        // scroll mode until pinch-in was triggered first (06-07).
        final scaleDelta = event.scale - _lastPanZoomScale;
        _lastPanZoomScale = event.scale;
        if (_panZoomMode != 2 && (event.scale - 1.0).abs() >= 0.018) {
          if (_panZoomMode == 1) {
            widget.onTrackpadScroll?.call(event.localPosition, 0, 0, 2);
          }
          _panZoomMode = 2;
          _panVelX = 0.0;
          _panVelY = 0.0;
          if (!_pinchModifierHeld) {
            _pinchModifierHeld = true;
            widget.onPinchZoom?.call(event.localPosition, 0, 0);
          }
          final initialDelta = (event.scale - 1.0).clamp(-0.5, 0.5);
          if (initialDelta.abs() >= 0.004) {
            _pinchZoomAccum = 0.0;
            widget.onPinchZoom?.call(event.localPosition, initialDelta, 1);
          }
          return;
        }
        if (_panZoomMode == 0) {
          _panZoomAccum += event.localPanDelta;
          if (_panZoomAccum.distance >= 4.0) {
            _panZoomMode = 1;
            widget.onTrackpadScroll?.call(event.localPosition, 0, 0, 0);
          } else {
            return;
          }
        }
        if (_panZoomMode == 2) {
          if (scaleDelta.abs() > 0.0003) {
            _pinchZoomAccum += scaleDelta;
            if (_pinchZoomAccum.abs() >= 0.004) {
              final mag = _pinchZoomAccum.clamp(-0.5, 0.5);
              _pinchZoomAccum = 0.0;
              widget.onPinchZoom?.call(event.localPosition, mag, 1);
            }
          }
          return;
        }
        final prevStamp = _lastPanZoomStamp;
        _lastPanZoomStamp = event.timeStamp;
        if (event.localPanDelta.dx != 0 || event.localPanDelta.dy != 0) {
          _lastPanMoveStamp = event.timeStamp;
          final dtSec = prevStamp != null
              ? ((event.timeStamp - prevStamp).inMicroseconds / 1000000.0)
                  .clamp(0.003, 0.08)
              : (1.0 / 60.0);
          final instVx = (event.localPanDelta.dx / dtSec).clamp(-4800.0, 4800.0);
          final instVy = (event.localPanDelta.dy / dtSec).clamp(-4800.0, 4800.0);
          _panVelX = _panVelX == 0.0 ? instVx : (_panVelX * 0.45 + instVx * 0.55);
          _panVelY = _panVelY == 0.0 ? instVy : (_panVelY * 0.45 + instVy * 0.55);
        }
        if (widget.onTrackpadScroll != null) {
          if (event.localPanDelta.dx != 0 || event.localPanDelta.dy != 0) {
            widget.onTrackpadScroll!(
              event.localPosition,
              event.localPanDelta.dx * 1.8,
              event.localPanDelta.dy * 1.8,
              1,
            );
          }
          return;
        }
        const trackpadGain = 2.4;
        if (event.localPanDelta.dy != 0) {
          _send(7, event.localPosition, event.localPanDelta.dy * trackpadGain);
        }
        if (event.localPanDelta.dx != 0) {
          _send(8, event.localPosition, event.localPanDelta.dx * trackpadGain);
        }
      },
        child: widget.video,
      ),
    );
  }
}

class _SendTextDialog extends StatefulWidget {
  const _SendTextDialog();
  @override
  State<_SendTextDialog> createState() => _SendTextDialogState();
}

class _SendTextDialogState extends State<_SendTextDialog> {
  final _input = TextEditingController();
  @override
  void dispose() {
    _input.dispose();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) => ShadDialog(
    title: const Text('发送文字'),
    actions: [
      ShadButton.outline(
        onPressed: () => Navigator.of(context).pop(),
        child: const Text('取消'),
      ),
      ShadButton(
        onPressed: () => Navigator.of(context).pop(_input.text),
        child: const Text('发送'),
      ),
    ],
    child: ShadInput(
      controller: _input,
      autofocus: true,
      onSubmitted: (value) => Navigator.of(context).pop(value),
    ),
  );
}

class _SessionTopBar extends StatelessWidget {
  const _SessionTopBar({
    required this.title,
    required this.status,
    required this.traversal,
    required this.height,
    required this.leadingInset,
    required this.mobile,
    required this.onOpenMenu,
    required this.onOpenNetwork,
    required this.displayLabel,
    required this.displaySources,
    required this.activeDisplayId,
    required this.pendingDisplayId,
    required this.onSelectDisplaySource,
    required this.privacyBadge,
    required this.microphoneActive,
    required this.microphoneRequested,
    required this.microphoneDetail,
    required this.onOpenSafety,
    required this.onToggleMicrophone,
    required this.ownedVirtualKeys,
    required this.canCreateMoreVirtual,
    required this.onChangeVirtualDisplay,
    required this.windowsTitleBar,
    required this.macSessionWindow,
    required this.popOutSessionWindow,
    required this.duration,
    required this.onWindowsClose,
    required this.onSendText,
    required this.fullscreen,
    required this.showMenuButton,
    required this.onToggleFullscreen,
  });

  final String title;
  final String status;
  final String traversal;
  final double height;
  final double leadingInset;
  final bool mobile;
  final void Function(BuildContext) onOpenMenu;
  final void Function(BuildContext) onOpenNetwork;
  final String displayLabel;
  final List<SessionDisplaySource> displaySources;
  final int? activeDisplayId;
  final int? pendingDisplayId;
  final ValueChanged<SessionDisplaySource>? onSelectDisplaySource;
  final PrivacyStatusBadge privacyBadge;
  final bool microphoneActive;
  final bool microphoneRequested;
  final String? microphoneDetail;
  final void Function(BuildContext) onOpenSafety;
  final VoidCallback? onToggleMicrophone;
  final List<String> ownedVirtualKeys;
  final bool canCreateMoreVirtual;
  final ValueChanged<String?>? onChangeVirtualDisplay;
  final bool windowsTitleBar;
  final bool macSessionWindow;
  final bool popOutSessionWindow;
  final ValueListenable<Duration> duration;
  final VoidCallback onWindowsClose;
  final VoidCallback? onSendText;
  final bool fullscreen;
  final bool showMenuButton;
  final VoidCallback onToggleFullscreen;

  bool get _macWindowed =>
      !kIsWeb && !mobile && !fullscreen &&
      defaultTargetPlatform == TargetPlatform.macOS;

  @override
  Widget build(BuildContext context) => LayoutBuilder(builder: _buildBar);

  Widget _buildBar(BuildContext context, BoxConstraints constraints) {
    final macPureBlackBar =
        !kIsWeb && defaultTargetPlatform == TargetPlatform.macOS && fullscreen;
    final tokens = macPureBlackBar
        ? FarlinkTokens.forPalette(
            Brightness.dark,
            FarlinkTokens.accentOf(context),
          )
        : FarlinkTokens.of(context);
    final mac = _macWindowed;
    final light = ShadTheme.of(context).brightness == Brightness.light;
    final rightInset = windowsTitleBar ? 0.0 : mac ? 6.0 : 12.0;
    // An asynchronous window restore can briefly put the normal bar at 440 px.
    // Larger type also needs more height than the fixed title bar provides.
    final scaledText = MediaQuery.textScalerOf(context).scale(12);
    final labelBudget =
        (windowsTitleBar ? 700.0 : 550.0) + 16 * math.max(0.0, scaledText - 12);
    final compact =
        !mobile &&
        (constraints.maxWidth - leadingInset - rightInset < labelBudget ||
            scaledText > 15);
    final showTitle = mobile || !compact || constraints.maxWidth >= 620;
    final safetyByTitle = mac && showTitle;
    final activeTabColor = mac && light ? const Color(0xFF666666) : tokens.textPrimary;
    final connectedColor = mac && light ? const Color(0xFF00B982) : tokens.onlineGreen;
    final networkStatus = switch (status) {
      'connected' when traversal == 'lan' => '局域网',
      'connected' when traversal == 'direct' => '直连',
      'connected' when traversal == 'relay' => '中转',
      'connected' => '已连接',
      'connecting' => '连接中',
      _ => '已断开',
    };
    final networkButton = Builder(
      builder: (btnCtx) => Semantics(
        label: '网络状态',
        button: true,
        child: ShadButton.ghost(
          key: const ValueKey('session-network-toggle'),
          size: ShadButtonSize.sm,
          width: compact ? 28 : null,
          height: mobile ? 48 : 24,
          padding: compact
              ? const EdgeInsets.symmetric(horizontal: 3)
              : mac
              ? const EdgeInsets.only(left: 10, right: 6)
              : const EdgeInsets.symmetric(horizontal: 6),
          onPressed: () => onOpenNetwork(btnCtx),
        child: compact
            ? _topBarTooltip(
                '网络状态：$networkStatus',
                Icon(
                  LucideIcons.network,
                  size: 14,
                  color: mac ? tokens.textSecondary : tokens.textPrimary,
                  semanticLabel: '网络状态：$networkStatus',
                ),
              )
            : Row(
                mainAxisSize: MainAxisSize.min,
                children: [
                  Row(
                    mainAxisSize: MainAxisSize.min,
                    crossAxisAlignment: CrossAxisAlignment.end,
                    children: [
                      for (final h in [5.0, 8.0, 11.0])
                        Container(
                          width: 2, height: h, margin: const EdgeInsets.only(right: 2),
                          decoration: BoxDecoration(
                            color: status == 'connected' ? connectedColor : tokens.warning,
                            borderRadius: BorderRadius.circular(1),
                          ),
                        ),
                    ],
                  ),
                  if (!mobile) ...[
                    SizedBox(width: mac ? 10 : 6),
                    ValueListenableBuilder<Duration>(
                      valueListenable: duration,
                      builder: (_, value, _) {
                        final s = value.inSeconds;
                        final clock = [
                          s ~/ 3600,
                          s ~/ 60 % 60,
                          s % 60,
                        ].map((n) => n.toString().padLeft(2, '0')).join(':');
                        return Text(
                          clock,
                          style: TextStyle(
                            fontSize: mac ? 11.5 : 12,
                            letterSpacing: mac ? 0.4 : null,
                            color: tokens.textSecondary,
                            fontFeatures: const [FontFeature.tabularFigures()],
                          ),
                        );
                      },
                    ),
                  ],
                ],
              ),
        ),
      ),
    );
    return Container(
      height: height,
      padding: EdgeInsets.only(left: leadingInset, right: rightInset),
      decoration: BoxDecoration(
        color: macPureBlackBar
            ? const Color(0xFF000000)
            : light
            ? (mac ? const Color(0xFFD7DBE0) : const Color(0xFFD9DEE2))
            : tokens.sidebarSelectedBg,
      ),
      child: Row(
        children: [
          Expanded(
            child: Stack(
              alignment: Alignment.centerLeft,
              children: [
                if (windowsTitleBar && !popOutSessionWindow)
                  const Positioned.fill(
                    child: DragToMoveArea(child: SizedBox.expand()),
                  )
                else if (windowsTitleBar && popOutSessionWindow)
                  const Positioned.fill(
                    child: _SessionWindowDragArea(
                      useWindowsMaximize: true,
                      child: SizedBox.expand(),
                    ),
                  )
                else if (macSessionWindow)
                  const Positioned.fill(
                    child: _SessionWindowDragArea(child: SizedBox.expand()),
                  ),
                Row(
                  children: [
                    if (showTitle)
                      Flexible(
                        child: windowsTitleBar
                            ? (popOutSessionWindow
                                  ? _SessionWindowDragArea(
                                      useWindowsMaximize: true,
                                      child: _title(tokens),
                                    )
                                  : DragToMoveArea(child: _title(tokens)))
                            : macSessionWindow
                            ? _SessionWindowDragArea(child: _title(tokens))
                            : _title(tokens),
                      ),
                    if (safetyByTitle) ...[
                      _safetyButton(tokens),
                      const SizedBox(width: 7),
                    ],
                    if (!mobile) ...[
                      Flexible(
                        flex: 3,
                        child: LayoutBuilder(builder: (context, bounds) {
                          final maxWidth = compact ? 60.0 : mac ? 232.0 : 240.0;
                          final width = (bounds.maxWidth / math.max(1, displaySources.length) - 2)
                              .clamp(compact ? 42.0 : 88.0, maxWidth);
                          return SingleChildScrollView(
                            scrollDirection: Axis.horizontal,
                            child: Row(
                              mainAxisSize: MainAxisSize.min,
                              children: [
                                if (displaySources.isEmpty)
                                  _displayTab(tokens, null, true, compact, width, activeTabColor)
                                else
                                  for (final source in displaySources)
                                    _displayTab(
                                      tokens, source,
                                      source.id == (activeDisplayId ?? displaySources.first.id),
                                      compact, width, activeTabColor,
                                    ),
                              ],
                            ),
                          );
                        }),
                      ),
                      if (canCreateMoreVirtual)
                        Padding(
                          padding: const EdgeInsets.symmetric(horizontal: 4),
                          child: _topBarTooltip(
                            '创建虚拟屏',
                            ShadButton.ghost(
                              key: const ValueKey('session-virtual-display'),
                              decoration: ShadDecoration(border: ShadBorder(radius: BorderRadius.circular(99))),
                              enabled: onChangeVirtualDisplay != null,
                              width: 27, height: 27, padding: EdgeInsets.zero,
                              backgroundColor: const Color(0x00000000),
                              hoverBackgroundColor: onChangeVirtualDisplay == null
                                  ? const Color(0x00000000)
                                  : tokens.textPrimary.withValues(alpha: .15),
                              onPressed: onChangeVirtualDisplay == null ? null : () => onChangeVirtualDisplay!(null),
                              child: Icon(
                                LucideIcons.plus,
                                size: 17, color: tokens.textSecondary,
                                semanticLabel: '创建虚拟屏',
                              ),
                            ),
                          ),
                        ),
                      networkButton,
                      if (!safetyByTitle) ...[
                        const SizedBox(width: 4),
                        _safetyButton(tokens),
                      ],
                      const SizedBox(width: 6),
                    ],
                    if (mobile) networkButton,
                  ],
                ),
              ],
            ),
          ),
          if (onSendText != null && mobile)
            ShadTooltip(
              builder: (_) => const Text('发送文字'),
              child: ShadButton.ghost(
                width: 44,
                height: 44,
                padding: EdgeInsets.zero,
                onPressed: onSendText,
                child: const Icon(LucideIcons.keyboard, size: 16),
              ),
            ),
          if (!mobile)
            ShadTooltip(
              builder: (_) => Text(microphoneDetail ??
                  (microphoneRequested ? '关闭麦克风' : '开启麦克风')),
              child: Semantics(
                label: microphoneRequested ? '关闭麦克风' : '开启麦克风',
                hint: microphoneDetail,
                button: true,
                enabled: onToggleMicrophone != null,
                child: ShadButton.ghost(
                  size: ShadButtonSize.sm,
                  width: mac ? 28 : 26,
                  height: mac ? 28 : 26,
                  padding: EdgeInsets.zero,
                  enabled: onToggleMicrophone != null,
                  onPressed: onToggleMicrophone,
                  child: Icon(
                    microphoneActive ? LucideIcons.mic : LucideIcons.micOff,
                    size: mac ? 16 : 14,
                    color: microphoneActive ? tokens.brandBlue : tokens.textSecondary,
                  ),
                ),
              ),
            ),
          if (showMenuButton && mac) SizedBox(width: compact ? 0 : 10),
          if (showMenuButton)
            _ControlCenterButton(
              mobile: mobile,
              compact: compact,
              macWindowed: mac,
              onOpen: onOpenMenu,
            ),
          if (!mobile && fullscreen)
            ShadButton.ghost(
              width: 28,
              height: 26,
              padding: EdgeInsets.zero,
              onPressed: onToggleFullscreen,
              child: const Icon(LucideIcons.minimize2, size: 14),
            ),
          if (windowsTitleBar)
            _WindowsCaptionControls(
              brightness: ShadTheme.of(context).brightness,
              popOutSessionWindow: popOutSessionWindow,
              onClose: onWindowsClose,
            ),
        ],
      ),
    );
  }

  Widget _safetyButton(FarlinkTokens tokens) => Builder(
    builder: (btnCtx) => Semantics(
      label: '安全状态',
      button: true,
      child: ShadButton.ghost(
        size: ShadButtonSize.sm,
        width: 24,
        height: 24,
        padding: EdgeInsets.zero,
        onPressed: () => onOpenSafety(btnCtx),
        child: Icon(
          switch (privacyBadge) {
            PrivacyStatusBadge.legacyReportedOn => LucideIcons.shieldCheck,
            PrivacyStatusBadge.recentReport => LucideIcons.shield,
            PrivacyStatusBadge.unconfirmed => LucideIcons.shieldAlert,
          },
          size: _macWindowed ? 16 : 14,
          color: switch (privacyBadge) {
            PrivacyStatusBadge.legacyReportedOn => tokens.onlineGreen,
            PrivacyStatusBadge.recentReport => tokens.textMuted,
            PrivacyStatusBadge.unconfirmed => tokens.warning,
          },
        ),
      ),
    ),
  );

  Widget _displayTab(
    FarlinkTokens tokens,
    SessionDisplaySource? source,
    bool active,
    bool compact,
    double width,
    Color activeColor,
  ) {
    final label = source == null
        ? displayLabel
        : source.friendlyName.isEmpty ? source.label : '${source.label} (${source.friendlyName})';
    final selectable = !active && source?.key != null && onSelectDisplaySource != null;
    final mac = _macWindowed;
    final color = active ? activeColor : tokens.textSecondary;
    final key = source?.key;
    final owned = key != null && ownedVirtualKeys.contains(key);
    final tabLabel = Row(
      children: [
        Icon(source?.isVirtual == true || owned ? LucideIcons.sparkles : LucideIcons.monitor,
            size: mac && !compact ? 16 : 14, color: color),
        SizedBox(width: compact ? 3 : mac ? 8 : 6),
        Flexible(child: Text(
          compact ? '${(source?.id ?? 0) + 1}' : label,
          maxLines: 1, overflow: TextOverflow.ellipsis,
          style: TextStyle(fontSize: 12, color: color, fontWeight: FontWeight.w500),
        )),
        if (source != null && pendingDisplayId == source.id) const Text('…'),
      ],
    );
    final tab = Container(
      height: height - 3,
      width: owned ? math.max(width, compact ? 68.0 : 104.0) : width,
      padding: EdgeInsets.only(left: compact ? 7 : 15, right: compact ? 6 : 11),
      color: active && !mac ? tokens.workspaceBg : null,
      child: Row(
        children: [
          Expanded(
            child: Semantics(
              label: source?.displayTitle,
              selected: active,
              button: selectable,
              child: _topBarTooltip(label, MouseRegion(
                cursor: selectable ? SystemMouseCursors.click : MouseCursor.defer,
                child: selectable
                    ? GestureDetector(behavior: HitTestBehavior.opaque,
                        onTap: () => onSelectDisplaySource!(source!), child: tabLabel)
                    : popOutSessionWindow
                    ? _SessionWindowDragArea(useWindowsMaximize: windowsTitleBar, child: tabLabel)
                    : tabLabel,
              )),
            ),
          ),
          // A close click must never start a window drag or switch displays.
          if (owned) const SizedBox(width: 4),
          if (owned)
            _topBarTooltip('移除会话虚拟屏幕', ShadButton.ghost(
              key: ValueKey('close-virtual-$key'),
              decoration: ShadDecoration(border: ShadBorder(radius: BorderRadius.circular(99))),
              width: 22, height: 22, padding: EdgeInsets.zero,
              enabled: onChangeVirtualDisplay != null,
              onPressed: onChangeVirtualDisplay == null ? null : () => onChangeVirtualDisplay!(key),
              child: Icon(LucideIcons.x, size: 14, color: color,
                  semanticLabel: '移除${source!.label}'),
            )),
        ],
      ),
    );
    if (mac && active) {
      // Inset only the backdrop so the display and drag targets keep their height.
      return Padding(
        padding: const EdgeInsets.only(top: 3, right: 2),
        child: Stack(
          children: [
            Positioned.fill(
              top: (height - 31).clamp(0.0, 3.0),
              child: ClipPath(
                clipper: const _DisplayTabClipper(),
                child: ColoredBox(color: tokens.workspaceBg),
              ),
            ),
            tab,
          ],
        ),
      );
    }
    return Padding(
      padding: const EdgeInsets.only(top: 3, right: 2),
      child: active ? ClipPath(clipper: const _DisplayTabClipper(), child: tab) : tab,
    );
  }

  Widget _title(FarlinkTokens tokens) => Padding(
    key: const ValueKey('session-device-title'),
    padding: mobile
        ? EdgeInsets.zero
        : _macWindowed
        ? const EdgeInsets.only(left: 11, right: 7)
        : const EdgeInsets.only(left: 4, right: 10),
    child: Text(
      title,
      maxLines: 1,
      overflow: TextOverflow.ellipsis,
      style: TextStyle(
        fontSize: 12.5,
        fontWeight: _macWindowed ? FontWeight.w500 : FontWeight.w600,
        color: _macWindowed ? tokens.textSecondary : tokens.textPrimary,
      ),
    ),
  );
}

class _DisplayTabClipper extends CustomClipper<Path> {
  const _DisplayTabClipper();

  @override
  Path getClip(Size size) {
    final w = size.width;
    final h = size.height;
    final r = math.min(w < 80 ? 5.0 : 9.0, math.min(w / 6, h / 3));
    return Path()
      ..moveTo(0, h)
      ..quadraticBezierTo(r, h, r, h - r)
      ..lineTo(r, r)
      ..quadraticBezierTo(r, 0, 2 * r, 0)
      ..lineTo(w - 2 * r, 0)
      ..quadraticBezierTo(w - r, 0, w - r, r)
      ..lineTo(w - r, h - r)
      ..quadraticBezierTo(w - r, h, w, h)
      ..close();
  }

  @override
  bool shouldReclip(_DisplayTabClipper oldClipper) => false;
}

/// Info-only top bar permanently pinned in the macOS fullscreen notch strip.
/// All interactive controls move into the 4-edge snapping floating ball.
class _MacFullscreenNotchTopBar extends StatelessWidget {
  const _MacFullscreenNotchTopBar({
    required this.title,
    required this.status,
    required this.traversal,
    required this.displayLabel,
    required this.privacyBadge,
    required this.watchOnly,
    required this.height,
    required this.notchClearance,
    required this.duration,
  });

  final String title;
  final String status;
  final String traversal;
  final String? displayLabel;
  final PrivacyStatusBadge privacyBadge;
  final bool watchOnly;
  final double height;
  final double notchClearance;
  final ValueListenable<Duration> duration;

  @override
  Widget build(BuildContext context) {
    // Pure black background with dark-mode contrast tokens so the MacBook
    // camera notch blends invisibly into the top bar even in Light theme.
    final tokens = FarlinkTokens.forPalette(
      Brightness.dark,
      FarlinkTokens.accentOf(context),
    );
    final routeLabel = switch (status) {
      'connected' when traversal == 'lan' => '局域网',
      'connected' when traversal == 'direct' => 'P2P 直连',
      'connected' when traversal == 'relay' => '中转',
      'connected' => '已连接',
      'connecting' => '连接中',
      _ => '已断开',
    };
    return IgnorePointer(
      child: Container(
        height: height,
        padding: const EdgeInsets.symmetric(horizontal: 16),
        decoration: BoxDecoration(
          color: const Color(0xFF000000),
          border: const Border(
            bottom: BorderSide(color: Color(0x16FFFFFF)),
          ),
        ),
        child: Row(
          children: [
            Expanded(
              child: Row(
                children: [
                  Container(
                    width: 7,
                    height: 7,
                    decoration: BoxDecoration(
                      shape: BoxShape.circle,
                      color: status == 'connected'
                          ? tokens.onlineGreen
                          : tokens.warning,
                    ),
                  ),
                  const SizedBox(width: 8),
                  Flexible(
                    child: Text(
                      title,
                      maxLines: 1,
                      overflow: TextOverflow.ellipsis,
                      style: TextStyle(
                        fontSize: 12.5,
                        fontWeight: FontWeight.w600,
                        color: tokens.textPrimary,
                      ),
                    ),
                  ),
                  const SizedBox(width: 8),
                  Text(
                    routeLabel,
                    style: TextStyle(
                      fontSize: 11.5,
                      color: tokens.textSecondary,
                    ),
                  ),
                  if (watchOnly) ...[
                    const SizedBox(width: 8),
                    Text(
                      '观看模式',
                      style: TextStyle(
                        fontSize: 11.5,
                        color: tokens.brandBlue,
                      ),
                    ),
                  ],
                  const SizedBox(width: 8),
                  Icon(
                    switch (privacyBadge) {
                      PrivacyStatusBadge.legacyReportedOn =>
                        LucideIcons.shieldCheck,
                      PrivacyStatusBadge.recentReport => LucideIcons.shield,
                      PrivacyStatusBadge.unconfirmed => LucideIcons.shieldAlert,
                    },
                    size: 13,
                    color: switch (privacyBadge) {
                      PrivacyStatusBadge.legacyReportedOn => tokens.onlineGreen,
                      PrivacyStatusBadge.recentReport => tokens.textMuted,
                      PrivacyStatusBadge.unconfirmed => tokens.warning,
                    },
                  ),
                ],
              ),
            ),
            SizedBox(width: notchClearance),
            Expanded(
              child: Row(
                mainAxisAlignment: MainAxisAlignment.end,
                children: [
                  if (displayLabel != null && displayLabel!.isNotEmpty) ...[
                    Flexible(
                      child: Text(
                        displayLabel!,
                        maxLines: 1,
                        overflow: TextOverflow.ellipsis,
                        style: TextStyle(
                          fontSize: 11.5,
                          color: tokens.textSecondary,
                        ),
                      ),
                    ),
                    const SizedBox(width: 10),
                  ],
                  ValueListenableBuilder<Duration>(
                    valueListenable: duration,
                    builder: (_, value, _) {
                      final s = value.inSeconds;
                      final clock = [
                        s ~/ 3600,
                        s ~/ 60 % 60,
                        s % 60,
                      ].map((n) => n.toString().padLeft(2, '0')).join(':');
                      return Text(
                        clock,
                        style: TextStyle(
                          fontSize: 12,
                          color: tokens.textSecondary,
                          fontFeatures: const [FontFeature.tabularFigures()],
                        ),
                      );
                    },
                  ),
                ],
              ),
            ),
          ],
        ),
      ),
    );
  }
}

class _WindowsCaptionControls extends StatefulWidget {
  const _WindowsCaptionControls({
    required this.brightness,
    required this.popOutSessionWindow,
    required this.onClose,
  });

  final Brightness brightness;
  final bool popOutSessionWindow;
  final VoidCallback onClose;

  @override
  State<_WindowsCaptionControls> createState() =>
      _WindowsCaptionControlsState();
}

class _WindowsCaptionControlsState extends State<_WindowsCaptionControls>
    with WindowListener {
  bool _maximized = false;

  void _onNativeMaximizedChanged(bool value) {
    if (mounted) setState(() => _maximized = value);
  }

  @override
  void initState() {
    super.initState();
    if (widget.popOutSessionWindow) {
      FarlinkNativeBridge.setSessionWindowMaximizedListener(
        _onNativeMaximizedChanged,
      );
      FarlinkNativeBridge.isSessionWindowMaximized().then((value) {
        if (mounted) setState(() => _maximized = value);
      });
    } else {
      windowManager.addListener(this);
      windowManager.isMaximized().then((value) {
        if (mounted) setState(() => _maximized = value);
      });
    }
  }

  @override
  void dispose() {
    if (widget.popOutSessionWindow) {
      FarlinkNativeBridge.setSessionWindowMaximizedListener(null);
    } else {
      windowManager.removeListener(this);
    }
    super.dispose();
  }

  @override
  void onWindowMaximize() => setState(() => _maximized = true);

  @override
  void onWindowUnmaximize() => setState(() => _maximized = false);

  @override
  Widget build(BuildContext context) {
    final onMinimize = widget.popOutSessionWindow
        ? () => unawaited(FarlinkNativeBridge.minimizeSessionWindow())
        : windowManager.minimize;
    final onToggleMaximize = widget.popOutSessionWindow
        ? () => unawaited(FarlinkNativeBridge.toggleMaximizeSessionWindow())
        : (_maximized ? windowManager.unmaximize : windowManager.maximize);
    return Row(
      mainAxisSize: MainAxisSize.min,
      children: [
        Semantics(
          label: '最小化',
          child: WindowCaptionButton.minimize(
            brightness: widget.brightness,
            onPressed: onMinimize,
          ),
        ),
        Semantics(
          label: _maximized ? '还原窗口' : '最大化',
          child: _maximized
              ? WindowCaptionButton.unmaximize(
                  brightness: widget.brightness,
                  onPressed: onToggleMaximize,
                )
              : WindowCaptionButton.maximize(
                  brightness: widget.brightness,
                  onPressed: onToggleMaximize,
                ),
        ),
        Semantics(
          label: '关闭远控窗口',
          child: WindowCaptionButton.close(
            brightness: widget.brightness,
            onPressed: widget.onClose,
          ),
        ),
      ],
    );
  }
}

Widget _topBarTooltip(String label, Widget child) =>
    ShadTooltip(builder: (_) => Text(label), child: child);

class _ControlCenterButton extends StatelessWidget {
  const _ControlCenterButton({
    this.mobile = false,
    this.compact = false,
    this.macWindowed = false,
    required this.onOpen,
  });

  final bool mobile;
  final bool compact;
  final bool macWindowed;
  final void Function(BuildContext) onOpen;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    final mac = macWindowed && !compact;
    final color = mac ? tokens.textSecondary : tokens.textPrimary;
    final glyph = CustomPaint(
      size: const Size.square(16),
      painter: _ControlCenterGlyph(color),
    );
    return ShadButton.ghost(
      size: ShadButtonSize.sm,
      width: compact ? 28 : null,
      height: mobile ? 48 : (mac ? 28 : 26),
      decoration: mac ? ShadDecoration(border: ShadBorder(radius: BorderRadius.circular(10))) : null,
      hoverBackgroundColor: mac ? tokens.textPrimary.withValues(alpha: .2) : null,
      padding: compact
          ? EdgeInsets.zero
          : const EdgeInsets.symmetric(horizontal: 8),
      foregroundColor: color,
      hoverForegroundColor: tokens.textPrimary,
      pressedForegroundColor: tokens.textPrimary,
      onPressed: () => onOpen(context),
      child: Row(
        mainAxisSize: MainAxisSize.min,
        children: [
          if (compact)
            _topBarTooltip('控制中心', Semantics(label: '控制中心', child: glyph))
          else
            glyph,
          if (!compact) ...[
            const SizedBox(width: 5),
            const Text('控制中心', style: TextStyle(fontSize: 12)),
          ],
        ],
      ),
    );
  }
}

class _ControlCenterGlyph extends CustomPainter {
  const _ControlCenterGlyph(this.color);

  final Color color;

  @override
  void paint(Canvas canvas, Size size) {
    final outline = Paint()
      ..color = color
      ..style = PaintingStyle.stroke
      ..strokeWidth = 1.25;
    final knob = Paint()..color = color;
    const radius = Radius.circular(2.75);
    for (var index = 0; index < 2; index++) {
      final y = (index + 1) * size.height / 3;
      canvas.drawRRect(
        RRect.fromRectAndRadius(
          Rect.fromCenter(
            center: Offset(size.width / 2, y),
            width: size.width - 2,
            height: math.min(5, size.height / 3),
          ),
          radius,
        ),
        outline,
      );
      canvas.drawCircle(
        Offset(size.width * (index == 0 ? 0.29 : 0.71), y),
        1.15,
        knob,
      );
    }
  }

  @override
  bool shouldRepaint(_ControlCenterGlyph oldDelegate) =>
      oldDelegate.color != color;
}

class _SessionWindowDragArea extends StatelessWidget {
  const _SessionWindowDragArea({
    required this.child,
    this.useWindowsMaximize = false,
  });

  final Widget child;
  final bool useWindowsMaximize;

  @override
  Widget build(BuildContext context) => GestureDetector(
    behavior: HitTestBehavior.translucent,
    onPanStart: (_) => unawaited(FarlinkNativeBridge.startSessionWindowDrag()),
    onDoubleTap: () => unawaited(
      useWindowsMaximize
          ? FarlinkNativeBridge.toggleMaximizeSessionWindow()
          : FarlinkNativeBridge.zoomSessionWindow(),
    ),
    child: child,
  );
}

/// ⑦ 小窗顶部条 (`ControlDeviceSmallWindowTopBar` in 05-界面结构.md).
class _SmallWindowTopBar extends StatelessWidget {
  const _SmallWindowTopBar({
    required this.title,
    required this.height,
    required this.leadingInset,
    required this.popOutSessionWindow,
    required this.windowsTitleBar,
    required this.opacity,
    required this.onOpacityChanged,
    required this.onRestore,
    required this.onOpenMenu,
  });

  final String title;
  final double height;
  final double leadingInset;
  final bool popOutSessionWindow;
  final bool windowsTitleBar;
  final double opacity;
  final ValueChanged<double> onOpacityChanged;
  final VoidCallback onRestore;
  final void Function(BuildContext) onOpenMenu;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    final titleText = Text(
      title,
      overflow: TextOverflow.ellipsis,
      style: TextStyle(
        fontSize: 11.5,
        fontWeight: FontWeight.w600,
        color: tokens.textPrimary,
      ),
    );
    return Container(
      height: height,
      padding: EdgeInsets.only(left: leadingInset, right: 12),
      decoration: BoxDecoration(
        color: tokens.workspaceBg.withValues(alpha: 0.94),
        border: Border(bottom: BorderSide(color: tokens.border)),
      ),
      child: Row(
        children: [
          Expanded(
            child: popOutSessionWindow
                ? _SessionWindowDragArea(
                    useWindowsMaximize: windowsTitleBar,
                    child: titleText,
                  )
                : windowsTitleBar
                ? DragToMoveArea(child: titleText)
                : titleText,
          ),
          SizedBox(
            width: 72,
            child: ShadSlider(
              initialValue: opacity,
              min: 0.35,
              max: 1.0,
              onChanged: onOpacityChanged,
            ),
          ),
          const SizedBox(width: 4),
          ShadButton.ghost(
            size: ShadButtonSize.sm,
            width: 24,
            height: 24,
            padding: EdgeInsets.zero,
            onPressed: onRestore,
            child: Icon(
              LucideIcons.maximize2,
              size: 13,
              color: tokens.textPrimary,
            ),
          ),
          _ControlCenterButton(onOpen: onOpenMenu),
        ],
      ),
    );
  }
}

enum _ConnectionStep {
  starting('准备远程连接'),
  network('等待网络恢复'),
  identity('确认本机在线'),
  signaling('连接信令通道'),
  lan('建立局域网直连'),
  auth('验证设备身份'),
  media('准备媒体通道'),
  request('等待对方响应'),
  gathering('收集网络地址'),
  checking('协商连接路径'),
  retry('重试 P2P 直连'),
  relay('建立中转通道'),
  frame('接收视频首帧'),
  display('准备显示画面');

  const _ConnectionStep(this.label);
  final String label;
}

// A separate instance per attempt, including when a previous session is reused.
@visibleForTesting
final connectionStopwatchProvider = Provider<Stopwatch Function()>(
  (_) => Stopwatch.new,
);

typedef _WallpaperKey = ({String device, String path, String version});

// Never use unifiedDevices here. It can inherit a thumbnail from a different
// record based on a hostname, MAC or a previously used network address.
_WallpaperKey? _connectionWallpaper(FarlinkAppState state) {
  if (state.configuredSaveRemotePreviews != true ||
      state.configuredRemotePreviewSource != 'wallpaper') {
    return null;
  }
  final session = state.activeSession;
  if (session == null) return null;
  final direct = session.lanAddress.isNotEmpty;
  final id = direct ? session.lanDeviceId : session.remoteId;
  if (id.isEmpty) return null; // An address alone can be reassigned.

  for (final device in state.snapshot.devices) {
    if (device.lan != direct || device.fromAccount || device.id.isEmpty) {
      continue;
    }
    if ((direct ? device.lanDeviceId : device.id) != id) continue;
    final path = device.thumbnailPath;
    if (path.isEmpty || !File(path).isAbsolute) continue;
    // Mobile's source-filtered payload publishes only wallpaper_file in
    // wallpaper mode. Its screenshots also use JPEG, so the explicit source
    // check above is essential. Desktop stores frames separately as PNG.
    final name = path.replaceAll(r'\', '/').split('/').last;
    if (state.mobileViewer) {
      if (!_mobilePreviewName.hasMatch(name)) continue;
    } else if (name != '${device.id}.jpg') {
      continue;
    }
    return (device: device.id, path: path, version: device.thumbnailVersion);
  }
  return null;
}

final _mobilePreviewName = RegExp(
  r'^[a-f0-9]{8}-[a-f0-9]{4}-[a-f0-9]{4}-[a-f0-9]{4}-[a-f0-9]{12}\.jpg$',
  caseSensitive: false,
);

// Read once per device/path/version. A new version can replace a desktop JPG
// in place, so a path-only FileImage cache could return the previous contents.
final _wallpaperBytes = FutureProvider.autoDispose
    .family<Uint8List?, _WallpaperKey>((_, key) async {
      final file = File(key.path);
      if (await FileSystemEntity.type(key.path, followLinks: false) !=
              FileSystemEntityType.file ||
          await file.length() > 1024 * 1024) {
        return null;
      }
      final bytes = await file.readAsBytes();
      if (bytes.length < 3 ||
          bytes[0] != 0xff ||
          bytes[1] != 0xd8 ||
          bytes[2] != 0xff) {
        return null;
      }
      return bytes;
    });

class _ConnectionBackground extends ConsumerWidget {
  const _ConnectionBackground({required this.dark});
  final bool dark;

  @override
  Widget build(BuildContext context, WidgetRef ref) {
    final key = ref.watch(
      farlinkControllerProvider.select(_connectionWallpaper),
    );
    final bytes = key == null
        ? null
        : ref.watch(_wallpaperBytes(key)).asData?.value;
    final fallback = ColoredBox(color: Color(dark ? 0xff191b20 : 0xfff2f3f5));
    if (bytes == null) return fallback;
    return RepaintBoundary(
      child: Image.memory(
        bytes,
        key: ValueKey(key),
        excludeFromSemantics: true,
        fit: BoxFit.cover,
        cacheWidth: 960,
        errorBuilder: (_, _, _) => fallback,
        frameBuilder: (_, child, frame, _) {
          if (frame == null) return fallback;
          return Stack(
            fit: StackFit.expand,
            children: [
              ImageFiltered(
                imageFilter: ImageFilter.blur(
                  sigmaX: 14,
                  sigmaY: 14,
                  tileMode: TileMode.clamp,
                ),
                child: child,
              ),
              if (dark) const ColoredBox(color: Color(0xc0080a0f)),
              ColoredBox(
                key: const ValueKey('connection-wallpaper-overlay'),
                color: Color(dark ? 0x14ffffff : 0xc4ffffff),
              ),
            ],
          );
        },
      ),
    );
  }
}

class _ConnectionProgressOverlay extends ConsumerStatefulWidget {
  const _ConnectionProgressOverlay({
    super.key,
    required this.mobile,
    required this.android,
    required this.lanEndpoint,
    required this.displayName,
    required this.status,
    required this.connectionPhase,
    required this.connectionDetail,
    required this.connectionMode,
    required this.traversal,
    required this.hasTexture,
    required this.onCancel,
  });

  final bool mobile;
  final bool android;
  final bool lanEndpoint;
  final String displayName;
  final String status;
  final String connectionPhase;
  final String connectionDetail;
  final String connectionMode;
  final String traversal;
  final bool hasTexture;
  final VoidCallback? onCancel;

  bool get lan =>
      lanEndpoint ||
      connectionPhase == 'lan_connecting' ||
      connectionPhase == 'preparing_media';

  _ConnectionStep get current {
    if (connectionPhase == 'waiting_frame') return _ConnectionStep.frame;
    if (status == 'connected' || connectionPhase == 'connected') {
      return hasTexture ? _ConnectionStep.frame : _ConnectionStep.display;
    }
    return switch (connectionPhase) {
      'waiting_network' => _ConnectionStep.network,
      'signaling_identity' => _ConnectionStep.identity,
      'signaling' => _ConnectionStep.signaling,
      'lan_connecting' => _ConnectionStep.lan,
      'authenticating' => _ConnectionStep.auth,
      'preparing_media' => _ConnectionStep.media,
      'requesting' => _ConnectionStep.request,
      'gathering' => _ConnectionStep.gathering,
      'ice_checking' => _ConnectionStep.checking,
      'p2p_retrying' => _ConnectionStep.retry,
      'turn_connecting' => _ConnectionStep.relay,
      _ => _ConnectionStep.starting,
    };
  }

  // A route is only a preview of the following lines. Never infer completion
  // from the preferred route, an elapsed timeout or a skipped callback.
  _ConnectionStep? _following(_ConnectionStep step) {
    return switch (step) {
      _ConnectionStep.starting || _ConnectionStep.network =>
        lan
            ? _ConnectionStep.lan
            : mobile
            ? _ConnectionStep.identity
            : _ConnectionStep.signaling,
      _ConnectionStep.identity => _ConnectionStep.signaling,
      // Mobile direct sessions only publish their final transport result.
      _ConnectionStep.lan when mobile => _ConnectionStep.frame,
      _ConnectionStep.signaling when mobile && !android =>
        _ConnectionStep.request,
      _ConnectionStep.signaling || _ConnectionStep.lan => _ConnectionStep.auth,
      _ConnectionStep.auth when lan => _ConnectionStep.media,
      _ConnectionStep.auth || _ConnectionStep.media => _ConnectionStep.request,
      _ConnectionStep.request when lan => _ConnectionStep.checking,
      _ConnectionStep.request => _ConnectionStep.gathering,
      _ConnectionStep.gathering =>
        traversal == 'relay' || connectionMode == 'relay'
            ? _ConnectionStep.relay
            : _ConnectionStep.checking,
      _ConnectionStep.checking ||
      _ConnectionStep.relay ||
      _ConnectionStep.retry => _ConnectionStep.frame,
      _ConnectionStep.frame || _ConnectionStep.display => null,
    };
  }

  String get detail {
    if (current == _ConnectionStep.network) return '网络受限';
    if (connectionDetail.trim().isNotEmpty) return connectionDetail.trim();
    if (lan || traversal == 'lan') return '局域网直连';
    if (current == _ConnectionStep.retry) return '仅使用 P2P 直连';
    if (current == _ConnectionStep.relay || traversal == 'relay') return '中转通道';
    if (traversal == 'direct') return 'P2P 直连';
    return switch (connectionMode) {
      'relay' => '中转通道',
      'p2p' => 'P2P 直连',
      _ => '智能选路',
    };
  }

  @override
  ConsumerState<_ConnectionProgressOverlay> createState() =>
      _ConnectionProgressOverlayState();
}

class _ConnectionProgressOverlayState
    extends ConsumerState<_ConnectionProgressOverlay>
    with TickerProviderStateMixin {
  late final _spin = AnimationController(
    vsync: this,
    duration: const Duration(milliseconds: 960),
  );
  late final _scroll = AnimationController(
    vsync: this,
    duration: const Duration(milliseconds: 440),
  );
  final _elapsedTenths = ValueNotifier<int>(0);
  late final Stopwatch _clock;
  late final Timer _timer;
  bool _reduceMotion = false;
  final _history = <_ConnectionStep>[];
  Map<_ConnectionStep, double> _from = {};
  Map<_ConnectionStep, double> _to = {};

  @override
  void initState() {
    super.initState();
    _clock = ref.read(connectionStopwatchProvider)()..start();
    _timer = Timer.periodic(
      const Duration(milliseconds: 100),
      (_) => _elapsedTenths.value = _clock.elapsedMilliseconds ~/ 100,
    );
    _updateLines();
  }

  @override
  void didChangeDependencies() {
    super.didChangeDependencies();
    _reduceMotion = MediaQuery.disableAnimationsOf(context);
    if (_reduceMotion) {
      _spin.stop();
      _scroll.value = 1;
    } else if (!_spin.isAnimating) {
      _spin.repeat();
    }
  }

  @override
  void didUpdateWidget(_ConnectionProgressOverlay oldWidget) {
    super.didUpdateWidget(oldWidget);
    _updateLines();
  }

  @override
  void dispose() {
    _timer.cancel();
    _clock.stop();
    _elapsedTenths.dispose();
    _spin.dispose();
    _scroll.dispose();
    super.dispose();
  }

  // Slots above the card are actual events, including optional LAN, retry and
  // network states. A regression rewinds this attempt instead of adding ticks.
  void _updateLines() {
    final current = widget.current;
    if (_history.lastOrNull != current) {
      final previous = _history.indexOf(current);
      if (previous >= 0) _history.length = previous;
      _history.add(current);
    }
    final next = <_ConnectionStep, double>{
      for (final (i, step) in _history.reversed.take(4).indexed)
        step: -i.toDouble(),
    };
    var step = current;
    for (var i = 1; i <= 2; i++) {
      final following = widget._following(step);
      if (following == null || next.containsKey(following)) break;
      next[following] = i.toDouble();
      step = following;
    }
    if (mapEquals(next, _to)) return;
    final animate = _to.isNotEmpty && !_reduceMotion;
    // Retarget from the painted positions, with no queue of stale callbacks.
    // If the route branches, slide in the new preview after the active line.
    final shift = _to[current] ?? 1.0;
    _from = {
      for (final entry in next.entries)
        entry.key:
            _to.containsKey(entry.key) &&
                (entry.value <= 0 || _to.containsKey(current))
            ? _position(entry.key)
            : entry.value + (entry.value > 0 ? math.max(1.0, shift) : shift),
    };
    _to = next;
    if (animate) {
      _scroll.forward(from: 0);
    } else {
      _scroll.value = 1;
    }
  }

  double _position(_ConnectionStep step) {
    final end = _to[step]!;
    if (_scroll.isCompleted) return end;
    final begin = _from[step]!;
    final delay = math.max(0.0, (end + 1) * .05);
    final t = ((_scroll.value - delay) / .82).clamp(0.0, 1.0);
    return begin + (end - begin) * const Cubic(.32, .05, .28, 1).transform(t);
  }

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    final dark = ShadTheme.of(context).brightness == Brightness.dark;
    final highContrast = MediaQuery.highContrastOf(context);
    final scaler = MediaQuery.textScalerOf(context);
    final canCancel = widget.onCancel != null;
    return Stack(
      fit: StackFit.expand,
      children: [
        _ConnectionBackground(dark: dark),
        SafeArea(
          minimum: const EdgeInsets.symmetric(horizontal: 8, vertical: 6),
          child: Center(
            child: LayoutBuilder(
              builder: (_, box) {
                final height = box.maxHeight;
                final compact = height < 320;
                final font = compact ? 17.0 : 19.0;
                final scaled = scaler.scale(font);
                final width = math.min(box.maxWidth, scaled * 7 + 94);
                final action = canCancel
                    ? math.min(height, math.max(44.0, scaler.scale(14) * 1.6))
                    : 0.0;
                final card = math.min(
                  height - action,
                  scaled * 1.4 + (compact ? 26 : 36),
                );
                final pitch = scaled * 1.1 + (compact ? 16 : 20);
                final gap = compact ? 10.0 : 20.0;
                final titleHeight = scaler.scale(15) * 1.4 + 2;
                final detailHeight = scaler.scale(12) * 1.4 + 2;
                // On iOS the caption shares the top margin with the name.
                // Elsewhere the route and clock balance the name below the lines.
                final room = height - card - action;
                final showDetails =
                    room >= detailHeight + (canCancel ? 2 : 1) * gap;
                final showName =
                    widget.displayName.isNotEmpty &&
                    room >=
                        titleHeight +
                            detailHeight +
                            2 * gap +
                            (canCancel ? 4 : 0);
                final header =
                    (showName ? titleHeight : 0.0) +
                    (canCancel && showDetails
                        ? detailHeight + (showName ? 4 : 0)
                        : 0.0);
                final available =
                    room -
                    (header > 0 ? header + gap : 0) -
                    (showDetails ? gap + (canCancel ? 0 : detailHeight) : 0);
                final neighbors = (available / (2 * pitch)).floor().clamp(0, 2);
                final lines = (card: card, pitch: pitch, neighbors: neighbors);
                final style = TextStyle(
                  fontSize: font,
                  fontWeight: FontWeight.w600,
                  color: tokens.textPrimary,
                  height: 1.25,
                );
                return Column(
                  mainAxisSize: MainAxisSize.min,
                  children: [
                    if (header > 0) ...[
                      SizedBox(
                        height: header,
                        child: _caption(
                          tokens,
                          highContrast,
                          canCancel,
                          showName,
                        ),
                      ),
                      SizedBox(height: gap),
                    ],
                    SizedBox(
                      width: width,
                      height: card + 2 * neighbors * pitch,
                      child: Semantics(
                        container: true,
                        liveRegion: true,
                        label: '正在${widget.current.label}',
                        excludeSemantics: true,
                        child: Stack(
                          alignment: Alignment.center,
                          children: [
                            _focusCard(
                              tokens,
                              dark,
                              highContrast,
                              Size(width, card),
                            ),
                            ClipRect(
                              child: RepaintBoundary(
                                child: Stack(
                                  alignment: Alignment.center,
                                  fit: StackFit.expand,
                                  children: [
                                    for (final step in _to.keys)
                                      _line(step, style, highContrast, lines),
                                  ],
                                ),
                              ),
                            ),
                          ],
                        ),
                      ),
                    ),
                    if (showDetails || canCancel)
                      SizedBox(
                        height: showDetails
                            ? gap
                            : (room - 2 * neighbors * pitch).clamp(0, gap),
                      ),
                    if (showDetails && !canCancel)
                      SizedBox(
                        height: detailHeight,
                        child: _details(tokens, highContrast),
                      ),
                    if (canCancel)
                      SizedBox(
                        height: action,
                        child: ShadButton.outline(
                          height: action,
                          width: math.min(
                            width,
                            math.max(112.0, scaler.scale(14) * 4 + 40),
                          ),
                          foregroundColor: tokens.textPrimary,
                          padding: const EdgeInsets.symmetric(horizontal: 8),
                          expands: true,
                          onPressed: widget.onCancel,
                          child: const FittedBox(
                            fit: BoxFit.scaleDown,
                            child: Text('取消连接'),
                          ),
                        ),
                      ),
                  ],
                );
              },
            ),
          ),
        ),
      ],
    );
  }

  Widget _caption(
    FarlinkTokens tokens,
    bool highContrast,
    bool withDetails,
    bool showName,
  ) {
    return Column(
      mainAxisAlignment: MainAxisAlignment.center,
      children: [
        if (showName) ...[
          Text(
            widget.displayName,
            maxLines: 1,
            overflow: TextOverflow.ellipsis,
            style: TextStyle(
              fontSize: 15,
              height: 1.35,
              fontWeight: FontWeight.w600,
              color: tokens.textPrimary,
            ),
          ),
          if (withDetails) const SizedBox(height: 4),
        ],
        if (withDetails) _details(tokens, highContrast),
      ],
    );
  }

  Widget _details(FarlinkTokens tokens, bool highContrast) {
    final style = TextStyle(
      fontSize: 12,
      height: 1.35,
      color: highContrast
          ? tokens.textPrimary
          : tokens.textPrimary.withValues(alpha: .74),
      fontFeatures: const [FontFeature.tabularFigures()],
    );
    return RepaintBoundary(
      child: Row(
        mainAxisSize: MainAxisSize.min,
        children: [
          Flexible(
            child: Text(
              widget.detail,
              maxLines: 1,
              overflow: TextOverflow.ellipsis,
              style: style,
            ),
          ),
          Flexible(
            child: ExcludeSemantics(
              child: ValueListenableBuilder(
                valueListenable: _elapsedTenths,
                builder: (_, tenths, _) => Text(
                  '  ·  ${(tenths / 10).toStringAsFixed(1)} s',
                  key: const ValueKey('connection-elapsed'),
                  maxLines: 1,
                  overflow: TextOverflow.ellipsis,
                  style: style,
                ),
              ),
            ),
          ),
        ],
      ),
    );
  }

  Widget _focusCard(
    FarlinkTokens tokens,
    bool dark,
    bool highContrast,
    Size size,
  ) {
    final ring = math.min(24.0, math.min(size.width * .13, size.height * .36));
    return Container(
      key: const ValueKey('connection-focus'),
      height: size.height,
      decoration: BoxDecoration(
        color: dark ? tokens.softButtonBg : tokens.workspaceBg,
        borderRadius: BorderRadius.circular(14),
        border: Border.all(
          color: highContrast
              ? tokens.textSecondary
              : dark
              ? const Color(0xff393c44)
              : const Color(0xfffdfdfd),
        ),
        boxShadow: [
          BoxShadow(
            color: Color(dark ? 0x52000000 : 0x1a0e1a32),
            offset: const Offset(0, 8),
            blurRadius: 32,
          ),
        ],
      ),
      alignment: const Alignment(-.72, 0),
      child: RepaintBoundary(
        child: RotationTransition(
          turns: _spin,
          child: CustomPaint(
            size: Size.square(ring),
            painter: _ConnectionRing(tokens.textSecondary),
          ),
        ),
      ),
    );
  }

  Widget _line(
    _ConnectionStep step,
    TextStyle style,
    bool highContrast,
    ({double card, double pitch, int neighbors}) lines,
  ) {
    return AnimatedBuilder(
      key: ValueKey(step),
      animation: _scroll,
      child: FittedBox(
        fit: BoxFit.scaleDown,
        child: Text(step.label, maxLines: 1, style: style),
      ),
      builder: (context, child) {
        final slot = _position(step);
        final distance = slot.abs();
        final focus = 1 - distance.clamp(0.0, 1.0);
        final y =
            slot * lines.pitch +
            slot.clamp(-1.0, 1.0) * (lines.card - lines.pitch) / 2;
        // Fade before a moving line meets the clip, including compact views
        // with room for a single neighbor on either side.
        final fade = lines.neighbors == 0 ? 1.5 : 2.8;
        final edge = (1 - (distance - lines.neighbors) * fade).clamp(0.0, 1.0);
        final alpha = highContrast
            ? .84 + .16 * focus
            : (.78 - .21 * distance + .22 * focus).clamp(0.0, 1.0);
        return Transform.translate(
          offset: Offset(0, y),
          child: FractionallySizedBox(
            widthFactor: .64,
            alignment: const Alignment(.6, 0),
            child: Align(
              alignment: Alignment.centerLeft,
              child: Opacity(
                opacity: alpha * edge,
                child: Transform.scale(
                  scale: .84 + .16 * focus,
                  alignment: Alignment.centerLeft,
                  child: child,
                ),
              ),
            ),
          ),
        );
      },
    );
  }
}

class _ConnectionRing extends CustomPainter {
  const _ConnectionRing(this.color);
  final Color color;

  @override
  void paint(Canvas canvas, Size size) {
    final pen = Paint()
      ..strokeCap = StrokeCap.round
      ..strokeWidth = size.shortestSide * .115
      ..style = PaintingStyle.stroke
      ..color = color;
    final circle = (Offset.zero & size).deflate(pen.strokeWidth / 2);
    canvas.drawArc(circle, -1.25, 2.65, false, pen);
    canvas.drawArc(
      circle,
      1.94,
      2.2,
      false,
      pen..color = color.withValues(alpha: .65),
    );
  }

  @override
  bool shouldRepaint(_ConnectionRing oldDelegate) => color != oldDelegate.color;
}
