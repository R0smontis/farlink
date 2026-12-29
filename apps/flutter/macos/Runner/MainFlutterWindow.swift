import Cocoa
import FlutterMacOS
#if FARLINK_PREVIEW
import Carbon.HIToolbox
#endif

/// Flutter 3.50's back-buffer cache can hand a frame a surface of another
/// size while a window's size flips back and forth, as it does when the title
/// bar is double-clicked. Impeller then finds no colour attachment and the
/// raster thread reads a null texture (flutter/flutter#185394, fixed upstream
/// after this release). A surface of the wrong size is refused here, so the
/// engine allocates one that fits.
enum SurfaceCacheGuard {
  static func install() {
    let selector = NSSelectorFromString("removeSurfaceForSize:")
    guard let cache = NSClassFromString("FlutterBackBufferCache"),
          let method = class_getInstanceMethod(cache, selector) else { return }
    typealias Take = @convention(c) (AnyObject, Selector, CGSize) -> AnyObject?
    let take = unsafeBitCast(method_getImplementation(method), to: Take.self)
    let guarded: @convention(block) (AnyObject, CGSize) -> AnyObject? = { cache, size in
      guard let surface = take(cache, selector, size) else { return nil }
      // An engine that names the size differently keeps its own behaviour.
      guard surface.responds(to: NSSelectorFromString("size")),
            let actual = surface.value(forKey: "size") as? NSValue else { return surface }
      return actual.sizeValue == size ? surface : nil
    }
    method_setImplementation(method, imp_implementationWithBlock(guarded))
  }
}

class MainFlutterWindow: NSWindow {
  var closeToTrayEnabled = true
  private(set) weak var nativePlugin: FarlinkNativePlugin?

  #if FARLINK_PREVIEW
  // The multi-view debug engine can redispatch a Command-grave keyDown
  // through another FlutterViewWrapper after the original window resigns.
  // Cycle only this preview's regular windows, before Flutter sees the chord.
  private var previewCycleMonitor: Any?
  private func installPreviewWindowSwitching() {
    previewCycleMonitor = NSEvent.addLocalMonitorForEvents(matching: .keyDown) { event in
      let flags = event.modifierFlags.intersection([.command, .shift, .option, .control])
      guard event.keyCode == kVK_ANSI_Grave,
            flags == .command || flags == [.command, .shift],
            NSApp.modalWindow == nil, let current = event.window ?? NSApp.keyWindow,
            current.attachedSheet == nil else { return event }
      let windows = NSApp.orderedWindows.filter {
        $0.isVisible && !$0.isMiniaturized && $0.canBecomeMain && !($0 is NSPanel)
      }.sorted { $0.windowNumber < $1.windowNumber }
      guard let index = windows.firstIndex(of: current) else { return event }
      if windows.count > 1 && !event.isARepeat {
        let step = flags.contains(.shift) ? windows.count - 1 : 1
        windows[(index + step) % windows.count].makeKeyAndOrderFront(nil)
      }
      return nil
    }
  }
  #endif

  // Flutter recognizes the pan asynchronously. NSApp.currentEvent can then
  // refer to a different event or window, so retain the initiating press.
  private var pendingDragEvent: NSEvent?

  override func sendEvent(_ event: NSEvent) {
    switch event.type {
    case .leftMouseDown: pendingDragEvent = event
    case .leftMouseUp: pendingDragEvent = nil
    default: break
    }
    super.sendEvent(event)
  }

  func beginTitleBarDrag() {
    guard let press = pendingDragEvent, press.window === self,
          NSEvent.pressedMouseButtons & 1 != 0 else { return }
    pendingDragEvent = nil
    performDrag(with: press)
  }

  // window_manager owns the NSWindowDelegate. Intercept the close itself so
  // the Flutter view and any separate session window stay alive and the
  // Dock icon remains available for reopening the main window.
  override func close() {
    if closeToTrayEnabled {
      orderOut(nil)
    } else {
      super.close()
    }
  }

  override func awakeFromNib() {
    SurfaceCacheGuard.install()
    let engine = FlutterEngine(
      name: "io.flutter",
      project: nil,
      allowHeadlessExecution: true
    )
    let enableMultiViewSel = NSSelectorFromString("enableMultiView")
    if engine.responds(to: enableMultiViewSel) {
      engine.perform(enableMultiViewSel)
    }

    RegisterGeneratedPlugins(registry: engine)
    let plugin = FarlinkNativePlugin.register(
      with: engine.registrar(forPlugin: "FarlinkNativePlugin"),
      mainWindow: self,
      engine: engine
    )
    nativePlugin = plugin
    if !engine.run(withEntrypoint: nil) {
      NSLog("MainFlutterWindow: failed to start FlutterEngine")
    }

    let flutterViewController = FlutterViewController(
      engine: engine,
      nibName: nil,
      bundle: nil
    )

    let visible = (self.screen ?? NSScreen.main)?.visibleFrame
      ?? NSRect(x: 0, y: 0, width: 1440, height: 900)
    let width = min(920.0, visible.width)
    let height = min(680.0, visible.height)
    let originX = round(visible.midX - width / 2.0)
    let originY = round(visible.midY - height / 2.0)
    let initialRect = NSRect(x: originX, y: originY, width: width, height: height)

    self.title = "Farlink"
    self.minSize = NSSize(width: 780, height: 560)
    self.styleMask.insert(.fullSizeContentView)
    self.titlebarAppearsTransparent = true
    self.titleVisibility = .hidden
    self.isMovableByWindowBackground = false
    self.contentViewController = flutterViewController
    self.setFrame(initialRect, display: true)
    // Persist the main window's position/size across launches. Skip headless
    // test runs so they do not read or write the user's saved defaults.
    let environment = ProcessInfo.processInfo.environment
    let headlessTest = environment["FLUTTER_TEST"] == "true" ||
      environment["FARLINK_HEADLESS_TEST"] == "1" ||
      ProcessInfo.processInfo.arguments.contains("--headless") ||
      NSClassFromString("XCTestCase") != nil
    if !headlessTest {
      _ = self.setFrameAutosaveName("FarlinkMainWindow")
    }
    plugin.attachMainViewController(flutterViewController)
    #if FARLINK_PREVIEW
    installPreviewWindowSwitching()
    #endif

    super.awakeFromNib()
    self.makeKeyAndOrderFront(nil)
    NSApp.activate(ignoringOtherApps: true)
    plugin.notifyMainWindowFocused()
  }
}
