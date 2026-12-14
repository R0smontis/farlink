import Cocoa
import FlutterMacOS

@main
class AppDelegate: FlutterAppDelegate {
  private var statusItem: NSStatusItem?
  private let statusMenu = NSMenu()

  override func applicationDidFinishLaunching(_ notification: Notification) {
    super.applicationDidFinishLaunching(notification)
    installStatusItem()
  }

  override func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool {
    (mainFlutterWindow as? MainFlutterWindow)?.closeToTrayEnabled == false
  }

  override func applicationShouldHandleReopen(
    _ sender: NSApplication,
    hasVisibleWindows flag: Bool
  ) -> Bool {
    showMainWindow()
    return false
  }

  override func applicationSupportsSecureRestorableState(_ app: NSApplication) -> Bool {
    return true
  }

  @objc private func showMainWindow() {
    guard let window = mainFlutterWindow else { return }
    if NSApp.activationPolicy() != .regular { NSApp.setActivationPolicy(.regular) }
    if NSApp.isHidden { NSApp.unhide(nil) }
    if window.isMiniaturized {
      window.deminiaturize(nil)
    }
    window.makeKeyAndOrderFront(nil)
    NSApp.activate(ignoringOtherApps: true)
  }

  private func installStatusItem() {
    let item = NSStatusBar.system.statusItem(withLength: NSStatusItem.squareLength)
    let image = NSImage(systemSymbolName: "display", accessibilityDescription: "Farlink")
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
