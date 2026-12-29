import Cocoa

/// macOS gives every window of one process a single Dock tile. A second
/// activation target can raise or close the existing session without owning
/// another Flutter engine or making another remote connection.
final class SessionDock {
  private let process = Process()
  private let lifetime = Pipe()
  private let requests = Pipe()

  var isRunning: Bool { process.isRunning }

  /// Restore the workspace behind the shared session without giving the
  /// main view a temporary key event or dropping captured input.
  @MainActor
  static func reopen(main: NSWindow, session: NSWindow?, separate: Bool,
                     fullscreen: Bool, focus: (NSWindow) -> Void) -> Bool {
    guard let session, !separate, main.attachedSheet == nil,
          NSApp.modalWindow == nil else { return false }
    if NSApp.isHidden { NSApp.unhide(nil) }
    if main.isMiniaturized { main.deminiaturize(nil) }
    if session.isMiniaturized { session.deminiaturize(nil) }
    if !session.styleMask.contains(.fullScreen) && !fullscreen {
      main.order(.below, relativeTo: session.windowNumber)
    }
    focus(session)
    return true
  }

  init?(activate: @escaping () -> Void, requestClose: @escaping () -> Void) {
    let helper = Bundle.main.bundleURL
      .appendingPathComponent("Contents/Helpers/FarlinkControl.app")
    guard let executable = Bundle(url: helper)?.executableURL else { return nil }
    process.executableURL = executable
    process.arguments = ["--session-dock"]
    process.standardInput = lifetime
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
      NSLog("Farlink: unable to start the separate session Dock item: %@", error.localizedDescription)
      return nil
    }
  }

  deinit {
    requests.fileHandleForReading.readabilityHandler = nil
    try? lifetime.fileHandleForWriting.close()
  }
}
