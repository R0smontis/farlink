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
    control.minimized = true
    precondition(reopen(control, separate: true))
    precondition(home.orders.isEmpty && control.isMiniaturized)
    precondition(focused.count == 1 && focused.first === home)
    focused.removeAll()

    // M = home, C = control, X/Y = windows from unrelated applications.
    // AppKit first lifts C, then delivers reopen and the app focuses M.
    let m = 10, c = 20, x = 30, y = 40
    func anchor(_ other: Int, _ target: Int, _ before: [Int], _ after: [Int]) -> Int? {
      SessionDock.anchor(for: other, selecting: target, before: before, after: after)
    }
    precondition(anchor(c, m, [x, c, m], [m, c, x]) == x)
    precondition(anchor(m, c, [x, m, c], [c, m, x]) == x)
    precondition(anchor(c, m, [x, y, m, c], [m, c, x, y]) == y)
    precondition(anchor(c, m, [x, y, m, c], [m, c, x]) == x) // Y closed
    precondition(anchor(c, m, [x, c, m], [m, x, c]) == nil)
    precondition(anchor(m, c, [m, c, x], [c, m, x]) == nil)
    precondition(anchor(c, m, [x, m], [m, c, x]) == nil)
    precondition(anchor(c, m, [x, c, m], [m, x]) == nil)
    precondition(anchor(c, m, [], []) == nil)
    precondition(SessionDock.label("  983  ") == "983")
    precondition(SessionDock.label("小米 Pad 7S Pro 12.5") == "小米 Pad 7S Pro 12.5")
    precondition(SessionDock.label(" \n ") == "Farlink 远控")
    precondition(SessionDock.label("../空:间/\0") == "．.／空：间／")
    precondition(SessionDock.label(String(repeating: "雪", count: 500)).utf8.count <= 220)
    precondition(SessionDock.label(".") != "." && SessionDock.label("..") != "..")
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
