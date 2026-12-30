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
    center.addObserver(self, selector: #selector(clearOrder),
                       name: NSApplication.didResignActiveNotification, object: NSApp)
    for window in [home, control] {
      center.addObserver(self, selector: #selector(changedKey(_:)),
                         name: NSWindow.didBecomeKeyNotification, object: window)
    }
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

  // AppKit can lift the previous key window before delivering the Dock's
  // reopen event. Preserve the position of the OTHER window across that
  // activation, without hiding it or disturbing already side-by-side windows.
  private var before: [Int] = []
  private var activatedAt: TimeInterval = 0

  private static func numbers() -> [Int] {
    (NSWindow.windowNumbers(options: .allApplications) ?? []).map(\.intValue)
  }

  @objc private func willActivate() {
    before = Self.numbers()
    activatedAt = ProcessInfo.processInfo.systemUptime
  }

  @objc private func clearOrder() { before.removeAll() }

  private var activationOrder: [Int] {
    ProcessInfo.processInfo.systemUptime - activatedAt < 0.35 ? before : []
  }

  @objc private func didActivate() {
    if let window = NSApp.keyWindow { restoreSibling(of: window, from: before) }
  }

  @objc private func changedKey(_ event: Notification) {
    // A click on a visible part of the other window can arrive after AppKit
    // restored the old key window. It doesn't send a Dock reopen event.
    if let target = event.object as? NSWindow, NSApp.isActive {
      restoreSibling(of: target, from: activationOrder)
    }
  }

  static func anchor(for other: Int, selecting target: Int,
                     before: [Int], after: [Int]) -> Int? {
    guard let old = before.firstIndex(of: other),
          let now = after.firstIndex(of: other) else { return nil }
    let crossed = Set(after.dropFirst(now + 1))
    return before[..<old].last { $0 != target && $0 > 0 && crossed.contains($0) }
  }

  private func restoreSibling(of target: NSWindow, from order: [Int]) {
    guard !order.isEmpty, let home, let control, target === home || target === control,
          !NSApp.isHidden, NSApp.modalWindow == nil else { return }
    let other = target === home ? control : home
    guard other.isVisible, other.isOnActiveSpace, !other.isMiniaturized, !other.isKeyWindow,
          other.attachedSheet == nil, target.attachedSheet == nil,
          other.level == .normal, target.level == .normal,
          !other.styleMask.contains(.fullScreen), !target.styleMask.contains(.fullScreen),
          let anchor = Self.anchor(for: other.windowNumber, selecting: target.windowNumber,
                                   before: order, after: Self.numbers()) else { return }
    other.order(.below, relativeTo: anchor)
  }

  func focus(_ target: NSWindow) {
    // Reopen follows didBecomeActive. Do not reuse that stack on a later
    // click inside the already active application.
    let activation = activationOrder
    let order = activation.isEmpty ? Self.numbers() : activation
    clearOrder()
    if NSApp.isHidden { NSApp.unhide(nil) }
    if target.isMiniaturized { target.deminiaturize(nil) }
    if target.canBecomeMain && target.attachedSheet == nil { target.makeMain() }
    target.makeKeyAndOrderFront(nil)
    if !NSApp.isActive { NSApp.activate(ignoringOtherApps: true) }
    restoreSibling(of: target, from: order)
  }

  /// Restore the workspace behind the shared session without giving the
  /// main view a temporary key event or dropping captured input.
  static func reopen(main: NSWindow, session: NSWindow?, separate: Bool,
                     fullscreen: Bool, focus: (NSWindow) -> Void) -> Bool {
    guard let session, main.attachedSheet == nil,
          NSApp.modalWindow == nil else { return false }
    if NSApp.isHidden { NSApp.unhide(nil) }
    if separate {
      focus(main)
      return true
    }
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
    let helper = Bundle.main.bundleURL
      .appendingPathComponent("Contents/Helpers/FarlinkControl.app")
    guard let executable = Bundle(url: helper)?.executableURL else { return nil }
    // LaunchServices registers a Dock name *before* the first pipe update.
    // A private, device-named link points to the original signed executable.
    // No modification, copying or re-signing of the installed app is needed.
    let files = FileManager.default
    let directory = files.temporaryDirectory.appendingPathComponent(
      "cn.farlink.dock-" + UUID().uuidString, isDirectory: true)
    do {
      try files.createDirectory(at: directory, withIntermediateDirectories: false,
                                attributes: [.posixPermissions: 0o700])
    } catch { return nil }
    let link = directory.appendingPathComponent(name, isDirectory: false)
    do {
      try files.createSymbolicLink(at: link, withDestinationURL: executable)
    } catch {
      try? files.removeItem(at: directory)
      return nil
    }
    process.executableURL = link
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
