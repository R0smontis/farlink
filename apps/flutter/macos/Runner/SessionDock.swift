import Cocoa

/// macOS gives every window of one process a single Dock tile. A second
/// activation target can raise or close the existing session without owning
/// another Flutter engine or making another remote connection.
@preconcurrency @MainActor
final class SessionDock: NSObject {
  private weak var home: NSWindow?
  private weak var control: NSWindow?
  private var item: DockItem
  private var name: String
  private var image: Data?
  private let activateSession: () -> Void
  private let closeSession: () -> Void
  var isRunning: Bool { item.isRunning }
  var processIdentifier: pid_t { item.processIdentifier }

  init?(home: NSWindow, control: NSWindow, title: String,
        activate: @escaping () -> Void, requestClose: @escaping () -> Void) {
    let label = Self.label(title)
    guard let item = DockItem(name: label, activate: activate, requestClose: requestClose)
      else { return nil }
    self.home = home
    self.control = control
    self.name = label
    self.item = item
    self.activateSession = activate
    self.closeSession = requestClose
    super.init()
    item.update(title: title)
    let center = NotificationCenter.default
    center.addObserver(self, selector: #selector(willActivate),
                       name: NSApplication.willBecomeActiveNotification, object: NSApp)
    center.addObserver(self, selector: #selector(didActivate),
                       name: NSApplication.didBecomeActiveNotification, object: NSApp)
    center.addObserver(self, selector: #selector(background),
                       name: NSApplication.didResignActiveNotification, object: NSApp)
    center.addObserver(self, selector: #selector(willUnhide),
                       name: NSApplication.willUnhideNotification, object: NSApp)
    NSWorkspace.shared.notificationCenter.addObserver(
      self, selector: #selector(otherActivated(_:)),
      name: NSWorkspace.didActivateApplicationNotification, object: nil)
    for window in [home, control] {
      center.addObserver(self, selector: #selector(changedKey(_:)),
                         name: NSWindow.didBecomeKeyNotification, object: window)
    }
  }

  static func setTitle(_ title: String, on window: NSWindow) {
    let name = title.trimmingCharacters(in: .whitespacesAndNewlines)
    window.title = name.isEmpty ? "Farlink 远控" : name
    window.miniwindowTitle = window.title
  }

  // Treat a remote name as one display label, never as a path. Leave some
  // room for decomposed characters on volumes with a 255-byte name limit.
  static func label(_ title: String) -> String {
    var result = ""
    var length = 0
    for scalar in title.precomposedStringWithCanonicalMapping.unicodeScalars {
      if CharacterSet.controlCharacters.contains(scalar) { continue }
      let text = scalar == "/" ? "／" : scalar == ":" ? "：" : String(scalar)
      length += text.decomposedStringWithCanonicalMapping.utf8.count
      if length > 220 { break }
      result += text
    }
    result = result.trimmingCharacters(in: .whitespacesAndNewlines)
    if result.hasPrefix(".") { result.replaceSubrange(...result.startIndex, with: "．") }
    return result.isEmpty ? "Farlink 远控" : result
  }

  func update(title: String? = nil, icon: Data? = nil) {
    if let icon, icon.count <= 256 * 1024 { image = icon }
    if let title {
      let label = Self.label(title)
      // A rename only replaces the Dock proxy, never the active window,
      // Flutter engine, device connection or its input focus.
      if (label != name || !item.isRunning),
         let replacement = DockItem(name: label, activate: activateSession,
                                    requestClose: closeSession) {
        item = replacement
        name = label
        item.update(title: title, icon: image)
        return
      }
    }
    item.update(title: title, icon: icon)
  }

  // Reopening an app and selecting a window are separate events. AppKit can
  // promote the previous key window before willBecomeActive (notably after
  // Cmd-H) or deliver reopen much later. Keep the original covering windows
  // until the actual selection or the first user input, not for a timeout.
  struct Placement {
    var home = Set<Int>()
    var control = Set<Int>()
    var isEmpty: Bool { home.isEmpty && control.isEmpty }

    mutating func remember(_ order: [Int], home m: Int, control c: Int,
                           hidden: Bool = false) {
      for (id, isHome) in [(m, true), (c, false)] {
        guard let end = hidden ? order.endIndex : order.firstIndex(of: id) else { continue }
        let above = order[..<end].filter { $0 != m && $0 != c && $0 > 0 }
        if isHome { home.formUnion(above) } else { control.formUnion(above) }
      }
    }

    static func anchor(for other: Int, coveredBy windows: Set<Int>, after: [Int]) -> Int? {
      guard !windows.isEmpty, let index = after.firstIndex(of: other) else { return nil }
      return after.suffix(from: index + 1).last(where: windows.contains)
    }
  }

  private var placement = Placement()
  private var revision = 0
  private var firstInput: Any?

  // Read normal window IDs only, never screen pixels. In particular a menu,
  // Dock tile or floating overlay cannot act as the ordering anchor.
  private func remember(hidden: Bool = false) {
    guard let home, let control else { return }
    let rows = CGWindowListCopyWindowInfo(
      [.optionOnScreenOnly, .excludeDesktopElements], kCGNullWindowID
    ) as? [[String: Any]] ?? []
    let numbers = rows.compactMap { row -> Int? in
      guard row[kCGWindowLayer as String] as? Int == NSWindow.Level.normal.rawValue
        else { return nil }
      return row[kCGWindowNumber as String] as? Int
    }
    placement.remember(numbers, home: home.windowNumber, control: control.windowNumber,
                       hidden: hidden)
  }

  @objc private func background() {
    revision &+= 1
    consume()
    remember(hidden: NSApp.isHidden)
  }

  @objc private func otherActivated(_ notification: Notification) {
    guard !NSApp.isActive,
          let app = notification.userInfo?[NSWorkspace.applicationUserInfoKey]
            as? NSRunningApplication,
          app.processIdentifier != getpid(), app.processIdentifier != processIdentifier
      else { return }
    background()
  }

  @objc private func willUnhide() { remember(hidden: true) }

  @objc private func willActivate() {
    remember()
    if firstInput == nil {
      firstInput = NSEvent.addLocalMonitorForEvents(
        matching: [.leftMouseDown, .rightMouseDown, .otherMouseDown, .keyDown, .scrollWheel]
      ) { [weak self] event in
        if let self {
          if let target = event.window, target === self.home || target === self.control {
            self.settle(target)
          }
          self.consume()
        }
        return event
      }
    }
  }

  private func consume() {
    if let firstInput { NSEvent.removeMonitor(firstInput) }
    firstInput = nil
    placement = Placement()
  }

  deinit {
    if let firstInput { NSEvent.removeMonitor(firstInput) }
  }

  @objc private func didActivate() {
    if !placement.isEmpty, let window = NSApp.keyWindow { settle(window) }
  }

  @objc private func changedKey(_ event: Notification) {
    if let target = event.object as? NSWindow, NSApp.isActive, !placement.isEmpty {
      settle(target)
    }
  }

  private func settle(_ target: NSWindow) {
    guard let home, let control, target === home || target === control else { return }
    let other = target === home ? control : home
    let covering = target === home ? placement.control : placement.home
    revision &+= 1
    let token = revision
    guard !covering.isEmpty else { return }
    // The WindowServer may finish an application-wide raise after the key
    // notification. Recheck this one selection only, never poll during video.
    let restore = { [weak self, weak target, weak other] in
      guard let self, self.revision == token, let target, let other,
            NSApp.isActive, target.isKeyWindow, !NSApp.isHidden, NSApp.modalWindow == nil,
            other.isVisible, other.isOnActiveSpace, !other.isMiniaturized, !other.isKeyWindow,
            other.attachedSheet == nil, target.attachedSheet == nil,
            other.level == .normal, target.level == .normal,
            !other.styleMask.contains(.fullScreen), !target.styleMask.contains(.fullScreen)
        else { return }
      let order = (NSWindow.windowNumbers(options: .allApplications) ?? []).map(\.intValue)
      if let anchor = Placement.anchor(for: other.windowNumber, coveredBy: covering, after: order) {
        other.order(.below, relativeTo: anchor)
      }
    }
    restore()
    DispatchQueue.main.async { restore() }
    DispatchQueue.main.asyncAfter(deadline: .now() + 0.12) { restore() }
  }

  func focus(_ target: NSWindow) {
    remember(hidden: NSApp.isHidden)
    if NSApp.isHidden { NSApp.unhideWithoutActivation() }
    if target.isMiniaturized { target.deminiaturize(nil) }
    if target.canBecomeMain && target.attachedSheet == nil { target.makeMain() }
    target.makeKeyAndOrderFront(nil)
    if !NSApp.isActive {
      if #available(macOS 14, *),
         let proxy = NSRunningApplication(processIdentifier: processIdentifier), proxy.isActive {
        if !NSRunningApplication.current.activate(from: proxy, options: []) {
          NSApp.activate()
        }
      } else {
        NSApp.activate(ignoringOtherApps: true)
      }
    }
    if NSApp.isActive {
      settle(target)
      consume()
    }
  }

  /// Restore the workspace behind the shared session without giving the
  /// main view a temporary key event or dropping captured input.
  static func reopen(main: NSWindow, session: NSWindow?, separate: Bool,
                     fullscreen: Bool, focus: (NSWindow) -> Void) -> Bool {
    guard let session, main.attachedSheet == nil,
          NSApp.modalWindow == nil else { return false }
    if separate {
      focus(main)
      return true
    }
    if NSApp.isHidden { NSApp.unhide(nil) }
    if main.isMiniaturized { main.deminiaturize(nil) }
    if session.isMiniaturized { session.deminiaturize(nil) }
    if !session.styleMask.contains(.fullScreen) && !fullscreen {
      main.order(.below, relativeTo: session.windowNumber)
    }
    focus(session)
    return true
  }
}

private final class DockItem {
  private let process = Process()
  private let lifetime = Pipe()
  private let requests = Pipe()

  private let writer = DispatchQueue(label: "cn.farlink.control.dock")
  var isRunning: Bool { process.isRunning }
  var processIdentifier: pid_t { process.processIdentifier }

  // The child has no access to the Flutter asset bundle. Send only the
  // already composited task icon and the same public title as the window.
  func update(title: String? = nil, icon: Data? = nil) {
    guard isRunning else { return }
    let output = lifetime.fileHandleForWriting
    writer.async {
      var fields = [String: String]()
      if let title { fields["title"] = String(title.prefix(256)) }
      if let icon, icon.count <= 256 * 1024 { fields["image"] = icon.base64EncodedString() }
      guard var bytes = try? JSONSerialization.data(withJSONObject: fields) else { return }
      bytes.append(0x0a)
      try? output.write(contentsOf: bytes)
    }
  }

  init?(name: String, activate: @escaping () -> Void, requestClose: @escaping () -> Void) {
    // A link to an executable inside a .app still resolves to that bundle
    // in the Dock, even if NSRunningApplication.localizedName looks right.
    // Use the same name for the signed file and LaunchServices record.
    let executable = Bundle.main.bundleURL
      .appendingPathComponent("Contents/Helpers/FarlinkControl")
    let files = FileManager.default
    let directory = files.temporaryDirectory.appendingPathComponent(
      "cn.farlink.dock-" + UUID().uuidString, isDirectory: true)
    do {
      try files.createDirectory(at: directory, withIntermediateDirectories: false,
                                attributes: [.posixPermissions: 0o700])
    } catch { return nil }
    let copy = directory.appendingPathComponent(name, isDirectory: false)
    do {
      try files.copyItem(at: executable, to: copy)
    } catch {
      try? files.removeItem(at: directory)
      return nil
    }
    process.executableURL = copy
    process.terminationHandler = { _ in try? files.removeItem(at: directory) }
    process.arguments = ["--session-dock"]
    process.standardInput = lifetime
    _ = fcntl(lifetime.fileHandleForWriting.fileDescriptor, F_SETNOSIGPIPE, 1)
    process.standardOutput = requests
    process.standardError = FileHandle.nullDevice
    requests.fileHandleForReading.readabilityHandler = { [weak self] pipe in
      let data = pipe.availableData
      if data.isEmpty {
        pipe.readabilityHandler = nil
        return
      }
      DispatchQueue.main.async { [weak self] in
        guard self?.isRunning == true else { return }
        if data.contains(0x51) { // Q: respect the normal disconnect prompt.
          requestClose()
        } else if data.contains(0x46) { // F: Dock click or Command-Tab.
          activate()
        }
      }
    }
    do {
      try process.run()
    } catch {
      requests.fileHandleForReading.readabilityHandler = nil
      try? files.removeItem(at: directory)
      NSLog("Farlink: unable to start the separate session Dock item")
      return nil
    }
  }

  deinit {
    requests.fileHandleForReading.readabilityHandler = nil
    let output = lifetime.fileHandleForWriting
    writer.async { try? output.close() }
  }
}
