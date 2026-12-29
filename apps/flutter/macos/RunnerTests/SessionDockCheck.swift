import Cocoa

// Intercept AppKit ordering in two unshown test windows. No interaction
// with any running application, the user's Dock, or an actual remote host.
private final class TestWindow: NSWindow {
  var orders: [(NSWindow.OrderingMode, Int)] = []
  var minimized = false
  override var isMiniaturized: Bool { minimized }
  override func deminiaturize(_ sender: Any?) { minimized = false }
  override func order(_ place: NSWindow.OrderingMode, relativeTo otherWin: Int) {
    orders.append((place, otherWin))
  }
}

@main
enum SessionDockCheck {
  @MainActor
  static func main() {
    _ = NSApplication.shared
    func makeWindow() -> TestWindow {
      TestWindow(contentRect: NSRect(x: -5000, y: -5000, width: 500, height: 400),
                 styleMask: [.titled, .closable, .miniaturizable], backing: .buffered,
                 defer: false)
    }
    let home = makeWindow()
    let control = makeWindow()
    home.orders = []
    var focused: [NSWindow] = []
    func reopen(_ target: NSWindow?, separate: Bool = false, fullscreen: Bool = false) -> Bool {
      SessionDock.reopen(main: home, session: target, separate: separate,
                         fullscreen: fullscreen, focus: { focused.append($0) })
    }
    precondition(!reopen(nil))
    precondition(!reopen(control, separate: true))
    precondition(home.orders.isEmpty && focused.isEmpty)
    home.minimized = true
    control.minimized = true
    precondition(reopen(control))
    precondition(!home.minimized && !control.minimized)
    precondition(home.orders.count == 1)
    precondition(home.orders.first?.0 == .below && home.orders.first?.1 == control.windowNumber)
    precondition(focused.count == 1 && focused.first === control)
    precondition(reopen(control, fullscreen: true))
    precondition(home.orders.count == 1 && focused.last === control)
    print("SessionDockCheck: ok")
  }
}
