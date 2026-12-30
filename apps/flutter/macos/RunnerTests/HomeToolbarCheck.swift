// Compile alongside the production AppKit views. All events stay inside an
// offscreen window, with no real system pointer or screen input required.
import Cocoa
import FlutterMacOS

private final class Messenger: NSObject, FlutterBinaryMessenger {
  var handler: FlutterBinaryMessageHandler?
  func send(onChannel channel: String, message: Data?) {}
  func send(onChannel channel: String, message: Data?, binaryReply callback: FlutterBinaryReply?) {}
  func setMessageHandlerOnChannel(_ channel: String,
                                  binaryMessageHandler handler: FlutterBinaryMessageHandler?) -> Int64 {
    self.handler = handler
    return 1
  }
  func cleanUpConnection(_ connection: Int64) { handler = nil }
  func update(enabled: Bool) {
    let call = FlutterMethodCall(methodName: "update", arguments: ["enabled": enabled])
    handler!(FlutterStandardMethodCodec.sharedInstance().encode(call)) { _ in }
  }
}

private final class TestWindow: NSWindow {
  var key = true
  var pointer = NSPoint(x: -10, y: -10)
  override var isKeyWindow: Bool { key }
  var pointerReads = 0
  override var mouseLocationOutsideOfEventStream: NSPoint {
    pointerReads += 1
    return pointer
  }
}

@main
enum HomeToolbarCheck {
  @MainActor static func main() {
    _ = NSApplication.shared
    let artwork = ["HomeSecondScreen", "HomeBell", "HomeAccount", "HomeMore"].map { name in
      let image = NSImage(size: NSSize(width: 18, height: 18))
      image.isTemplate = true
      precondition(image.setName(name))
      return image
    }
    let messenger = Messenger()
    let view = HomeToolbarFactory(messenger).create(withViewIdentifier: 7, arguments: ["enabled": true])
    let window = TestWindow(contentRect: NSRect(x: 0, y: 0, width: 420, height: 168),
                            styleMask: [.titled], backing: .buffered, defer: false)
    view.setFrameOrigin(NSPoint(x: 120, y: 40))
    let container = NSView(frame: window.contentView!.bounds)
    window.contentView!.addSubview(container)
    container.addSubview(view)
    window.contentView!.layoutSubtreeIfNeeded()
    // FlutterMutatorView reorders the same container when presenting a
    // platform view. A single focus notification must not fan out.
    func focusReads() -> Int {
      window.pointerReads = 0
      NotificationCenter.default.post(name: NSWindow.didBecomeKeyNotification, object: window)
      return window.pointerReads
    }
    let initialReads = focusReads()
    precondition(initialReads > 0)
    for _ in 0..<512 { window.contentView!.addSubview(container) }
    precondition(focusReads() == initialReads, "Duplicate focus observers after reparenting")
    view.removeFromSuperview()
    // AppKit itself can query the pointer even with no toolbar attached.
    precondition(focusReads() < initialReads, "Detached toolbar still tracks focus")
    container.addSubview(view)
    precondition(focusReads() == initialReads)
    func collect(_ root: NSView) -> [NSButton] {
      if let b = root as? NSButton { return [b] }
      return root.subviews.flatMap(collect)
    }
    precondition(view.subviews.first is NSVisualEffectView)
    let buttons = collect(view).sorted { $0.tag < $1.tag }
    precondition(buttons.count == 4)
    func check(_ index: Int?) {
      let lit = buttons.filter { $0.image !== artwork[$0.tag] }.map(\.tag)
      precondition(lit == (index.map { [$0] } ?? []), "unexpected feedback: \(lit)")
    }
    func move(_ x: Int, _ y: Int = 18) {
      window.pointer = view.convert(NSPoint(x: x, y: y), to: nil)
      let event = NSEvent.mouseEvent(with: .mouseMoved, location: window.pointer, modifierFlags: [],
        timestamp: 0, windowNumber: window.windowNumber, context: nil, eventNumber: 0,
        clickCount: 0, pressure: 0)!
      view.mouseMoved(with: event)
    }
    check(nil)
    // Skip all intermediate exit events, crossing in both directions.
    for _ in 0..<100 {
      for i in [0, 1, 2, 3, 0, 3, 2, 1, 0] {
        move(i * 44 + 18)
        check(i)
      }
      for x in [39, 83, 127, 169, -1] { move(x); check(nil) }
    }
    move(150); check(3)
    // Exit must clear even when the pointer sample still points to the button.
    let exit = NSEvent.enterExitEvent(with: .mouseExited, location: .zero, modifierFlags: [],
      timestamp: 0, windowNumber: window.windowNumber, context: nil, eventNumber: 0,
      trackingNumber: 0, userData: nil)!
    view.mouseExited(with: exit); check(nil)
    move(18); check(0)
    window.key = false
    NotificationCenter.default.post(name: NSWindow.didResignKeyNotification, object: window)
    check(nil)
    move(62); check(nil)
    window.key = true
    NotificationCenter.default.post(name: NSWindow.didBecomeKeyNotification, object: window)
    check(1)
    messenger.update(enabled: false); check(nil)
    move(106); check(nil)
    messenger.update(enabled: true); check(2)
    view.isHidden = true; check(nil)
    move(18); check(nil)
    view.isHidden = false; check(0)
    // Selecting the menu suppresses all hover while it owns the pointer.
    // Disabling the toolbar cancels it before its deferred popup is shown.
    buttons[3].performClick(nil); check(3)
    move(62); check(3)
    messenger.update(enabled: false); check(nil)
    messenger.update(enabled: true); check(1)
    view.removeFromSuperview(); check(nil)
    print("PASS: single toolbar hover, gaps, exit, focus, menu, hide, disable and detach")
  }
}
