import Cocoa

// Intercept AppKit ordering in two unshown test windows. The optional
// integration check launches just the built helper, never a remote session.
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
  private static func checkRegistration(home: NSWindow, control: NSWindow) {
    let files = FileManager.default
    let source = Bundle.main.bundleURL.appendingPathComponent("Contents/Helpers/FarlinkControl")
    let signedBytes = try! Data(contentsOf: source)
    func waitFor(_ predicate: () -> Bool) {
      let deadline = Date().addingTimeInterval(5)
      while !predicate(), Date() < deadline {
        RunLoop.current.run(until: Date().addingTimeInterval(0.02))
      }
      precondition(predicate(), "Session Dock registration did not settle")
    }
    func registered(_ pid: pid_t, name: String) -> URL {
      waitFor {
        guard let app = NSRunningApplication(processIdentifier: pid) else { return false }
        return app.activationPolicy == .regular && app.localizedName == name
      }
      let app = NSRunningApplication(processIdentifier: pid)!
      let file = app.executableURL!
      precondition(file.lastPathComponent == name)
      precondition(file.resolvingSymlinksInPath().lastPathComponent == name)
      precondition(app.bundleURL == nil || app.bundleURL?.lastPathComponent == name)
      precondition((try! Data(contentsOf: file)) == signedBytes)
      return file
    }

    var dock = SessionDock(home: home, control: control, title: "983 QA",
                           activate: {}, requestClose: {})
    let pid = dock!.processIdentifier
    let original = registered(pid, name: "983 QA")
    dock!.update(title: " 983 QA ")
    precondition(dock!.processIdentifier == pid)
    dock!.update(title: "小米平板 QA")
    let renamed = registered(dock!.processIdentifier, name: "小米平板 QA")
    waitFor { !files.fileExists(atPath: original.path) }
    dock = nil
    waitFor { !files.fileExists(atPath: renamed.path) }
    print("Session Dock signed helper registration, rename and cleanup: ok")
  }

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
      var placement = SessionDock.Placement()
      placement.remember(before, home: target, control: other)
      return SessionDock.Placement.anchor(for: other, coveredBy: placement.control, after: after)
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
    // The system may already have lifted the old key when activation
    // arrives. Preserve the last inactive stack through delayed reopen.
    var prior = SessionDock.Placement()
    prior.remember([x, y, c, m], home: m, control: c)
    prior.remember([c, x, y, m], home: m, control: c)
    precondition(prior.control == [x, y] && prior.home == [x, y])
    precondition(SessionDock.Placement.anchor(
      for: c, coveredBy: prior.control, after: [m, c, y, x]) == x)
    // Hidden windows have no WindowServer entry until unhide.
    var hidden = SessionDock.Placement()
    hidden.remember([x, y], home: m, control: c, hidden: true)
    precondition(SessionDock.Placement.anchor(
      for: m, coveredBy: hidden.home, after: [c, m, x]) == x)
    precondition(SessionDock.Placement.anchor(
      for: c, coveredBy: hidden.control, after: [m, x, y, c]) == nil)
    precondition(SessionDock.Placement.anchor(
      for: c, coveredBy: hidden.control, after: [m, x, y]) == nil)

    SessionDock.setTitle(" 983 ", on: control)
    precondition(control.title == "983" && control.miniwindowTitle == "983")
    SessionDock.setTitle("平板 7S", on: control)
    precondition(control.title == "平板 7S" && control.miniwindowTitle == "平板 7S")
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
    if CommandLine.arguments.contains("--check-helper") {
      checkRegistration(home: home, control: control)
    }
    print("SessionDockCheck: ok")
  }
}
