import Foundation

/// Retains at most one latest frame and one outstanding platform-thread wake.
/// Decode threads publish, the platform thread binds/unbinds and drains wakes,
/// and the raster thread snapshots. All three share the same lock.
final class FarlinkTextureMailbox<Frame> {
  private let lock = NSLock()
  private var textureID: Int64?
  private var latest: Frame?
  private var wakeQueued = false

  var registeredID: Int64? {
    lock.lock()
    defer { lock.unlock() }
    return textureID
  }

  // Called once, before exposing the texture to the decode callback.
  func activate(_ id: Int64) {
    lock.lock()
    defer { lock.unlock() }
    textureID = id
  }

  /// True only for the producer responsible for posting the next wake.
  func publish(_ frame: Frame) -> Bool {
    lock.lock()
    defer { lock.unlock() }
    guard textureID != nil else { return false }
    latest = frame
    guard !wakeQueued else { return false }
    wakeQueued = true
    return true
  }

  /// Clears before notifying Flutter, not on a future raster snapshot. This
  /// lets a later frame schedule a wake even if the window never draws.
  func takeQueuedWake() -> Int64? {
    lock.lock()
    defer { lock.unlock() }
    guard wakeQueued else { return nil }
    wakeQueued = false
    return textureID
  }

  func snapshot() -> Frame? {
    lock.lock()
    defer { lock.unlock() }
    return latest
  }

  // Called on the platform thread before unregistering. A decode callback
  // already in flight may finish, but it cannot publish into an old texture.
  func deactivate() -> Int64? {
    lock.lock()
    defer { lock.unlock() }
    let id = textureID
    textureID = nil
    latest = nil
    wakeQueued = false
    return id
  }
}
