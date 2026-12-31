import Cocoa
import FlutterMacOS

@main
class AppDelegate: FlutterAppDelegate {
  private var statusItem: NSStatusItem?
  private let statusMenu = NSMenu()
  private var backgroundActivity: NSObjectProtocol?

  override func applicationDidFinishLaunching(_ notification: Notification) {
    super.applicationDidFinishLaunching(notification)
    // Keep signaling, P2P hole punching, and headless Quick Launch / automation
    // responsive when the main window is closed to the menu-bar tray (no App Nap).
    backgroundActivity = ProcessInfo.processInfo.beginActivity(
      options: [.userInitiatedAllowingIdleSystemSleep],
      reason: "Farlink remote desktop host and signaling service"
    )
    installStatusItem()
  }

  override func applicationShouldTerminate(_ sender: NSApplication) -> NSApplication.TerminateReply {
    // Flutter can veto the first request and call back once Dart approves
    // quitting. Only tear down the auxiliary views on that final request.
    let reply = super.applicationShouldTerminate(sender)
    if reply == .terminateNow {
      (mainFlutterWindow as? MainFlutterWindow)?.nativePlugin?.prepareForTermination()
    }
    return reply
  }

  override func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool {
    (mainFlutterWindow as? MainFlutterWindow)?.closeToTrayEnabled == false
  }

  override func applicationShouldHandleReopen(
    _ sender: NSApplication,
    hasVisibleWindows flag: Bool
  ) -> Bool {
    if let main = mainFlutterWindow as? MainFlutterWindow,
       main.nativePlugin?.reopenSession(above: main) == true {
      return false
    }
    showMainWindow()
    return false
  }

  override func applicationSupportsSecureRestorableState(_ app: NSApplication) -> Bool {
    return true
  }

  @objc private func showMainWindow() {
    guard let window = mainFlutterWindow else { return }
    if NSApp.activationPolicy() != .regular { NSApp.setActivationPolicy(.regular) }
    if let main = window as? MainFlutterWindow,
       main.nativePlugin?.focusIndependentHome(main) == true { return }
    if NSApp.isHidden { NSApp.unhide(nil) }
    if window.isMiniaturized {
      window.deminiaturize(nil)
    }
    window.makeKeyAndOrderFront(nil)
    NSApp.activate(ignoringOtherApps: true)
  }

  @IBAction func showAbout(_ sender: NSMenuItem) {
    guard let controller = mainFlutterWindow?.contentViewController as? FlutterViewController else { return }
    FlutterMethodChannel(name: "cn.farlink.app/main_menu", binaryMessenger: controller.engine.binaryMessenger)
      .invokeMethod("openAbout", arguments: nil)
  }

  @IBAction func showSettings(_ sender: NSMenuItem) {
    showMainWindow()
    guard let controller = mainFlutterWindow?.contentViewController as? FlutterViewController else {
      return
    }
    FlutterMethodChannel(
      name: "cn.farlink.app/main_menu",
      binaryMessenger: controller.engine.binaryMessenger
    ).invokeMethod("openSettings", arguments: nil)
  }

  private func installStatusItem() {
    let item = NSStatusBar.system.statusItem(withLength: NSStatusItem.squareLength)
    let image = NSImage(named: "StatusMark")
    image?.size = NSSize(width: 21, height: 21)
    image?.isTemplate = true
    if let button = item.button {
      button.image = image ?? NSApp.applicationIconImage
      button.toolTip = "Farlink"
      button.target = self
      button.action = #selector(statusItemClicked(_:))
      button.sendAction(on: [.leftMouseUp, .rightMouseUp])
    }
    statusMenu.addItem(withTitle: "打开 Farlink", action: #selector(showMainWindow), keyEquivalent: "").target = self
    statusMenu.addItem(.separator())
    statusMenu.addItem(withTitle: "退出 Farlink", action: #selector(NSApplication.terminate(_:)),
                       keyEquivalent: "q").target = NSApp
    statusItem = item
  }

  @objc private func statusItemClicked(_ button: NSStatusBarButton) {
    if let event = NSApp.currentEvent,
       event.type == .rightMouseUp || event.modifierFlags.contains(.control) {
      statusMenu.popUp(positioning: nil, at: NSPoint(x: 0, y: button.bounds.maxY), in: button)
    } else {
      showMainWindow()
    }
  }
}
