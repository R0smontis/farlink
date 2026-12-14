import Cocoa
import FlutterMacOS

class MainFlutterWindow: NSWindow {
  var closeToTrayEnabled = true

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
    plugin.attachMainViewController(flutterViewController)

    super.awakeFromNib()
    self.makeKeyAndOrderFront(nil)
    NSApp.activate(ignoringOtherApps: true)
    plugin.notifyMainWindowFocused()
  }
}
