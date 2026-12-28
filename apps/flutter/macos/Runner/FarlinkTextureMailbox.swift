import Foundation

/// AppKit tracks NSMenu synchronously in a nested run loop. A popup opened
/// inside a main-queue block can starve subsequent blocks until it closes.
/// Common modes cover ordinary drawing, menu tracking and live resizing.
enum FarlinkPlatformRunLoop {
  static func perform(_ block: @escaping () -> Void) {
    let main = CFRunLoopGetMain()
    CFRunLoopPerformBlock(main, CFRunLoopMode.commonModes.rawValue, block)
    CFRunLoopWakeUp(main)
  }
}

/// A change of surface must be visible on the very next pull (e.g. rotation).
struct FarlinkFrameLayout: Equatable {
  let width: Int
  let height: Int
  let format: UInt32
}

// These are unique pictures pulled for rendering, not presentation times
// reported by a physical panel. Count only fresh pictures, never repaints.
private struct FarlinkPullStats {
  var start: TimeInterval?
  var count = 0
  var skipped = 0
  var wait = 0.0
  var longestGap = 0.0

  mutating func sample(at now: TimeInterval) -> [String: Any]? {
    guard let start, now - start >= 0.5 else { return nil }
    var result: [String: Any] = [
      "fps": Int((Double(count) / (now - start)).rounded()),
      "skipped": skipped
    ]
    if count > 0 {
      result["waitMs"] = 1000 * wait / Double(count)
      result["maxGapMs"] = 1000 * longestGap
    }
    self = Self(start: now)
    return result
  }
}

/// No timer or prefill. The consumer's next draw is the presentation clock.
/// Save a second frame only across a short burst, never a standing FIFO.
/// Call under the owner's texture lock.
struct FarlinkFramePacer<Frame> {
  private(set) var latest: Frame?
  private var earlier: Frame?
  private var layout: FarlinkFrameLayout?
  private var enqueuedAt: TimeInterval = 0
  private var earlierAt: TimeInterval = 0
  private var lastPull: TimeInterval?
  private var unread = 0
  private var lastGap: TimeInterval = 0
  private var regular = 0
  private var redraw = false
  private var stats = FarlinkPullStats()

  var hasPending: Bool { unread != 0 || redraw }

  mutating func push(_ frame: Frame, layout next: FarlinkFrameLayout?, at now: TimeInterval) {
    if layout != next {
      self = Self()
      layout = next
    }
    if stats.start == nil { stats.start = now }
    redraw = false
    // Drain any remaining lead once arrivals are steady. This avoids
    // carrying a permanent extra frame across a change in vsync phase.
    let gap = now - enqueuedAt
    regular = abs(lastGap - gap) < 0.0008 ? min(regular + 1, 3) : 0
    lastGap = gap
    earlier = unread == 1 && regular < 3 && gap >= 0 && gap < 0.011 ? latest : nil
    earlierAt = enqueuedAt
    enqueuedAt = now
    latest = frame
    unread += 1
  }

  mutating func pull(at now: TimeInterval) -> Frame? {
    if redraw {
      redraw = false
      return latest
    }
    guard unread > 0 else { return nil }
    if let lastPull { stats.longestGap = max(stats.longestGap, now - lastPull) }
    stats.count += 1
    defer {
      lastPull = now
      earlier = nil
    }
    // Drop straight to the live edge on a missed draw, an idle window or
    // a third arrival. The age limit applies to the older frame only.
    if let earlier, let lastPull, now - lastPull < 0.018,
       now >= enqueuedAt, now - earlierAt <= 0.012 {
      stats.wait += now - earlierAt
      unread = 1
      return earlier
    }
    stats.skipped += unread - 1
    stats.wait += max(0, now - enqueuedAt)
    unread = 0
    return latest
  }

  mutating func redrawIfIdle() {
    if latest != nil && unread == 0 { redraw = true }
  }

  mutating func sample(at now: TimeInterval) -> [String: Any]? {
    stats.sample(at: now)
  }

  mutating func discardPending() {
    let keep = latest
    self = Self()
    latest = keep
  }
}

/// One outstanding platform-thread wake. Decode, platform and raster threads
/// share the lock. Snapshots never consume a frame or schedule a repaint.
final class FarlinkTextureMailbox<Frame> {
  private let lock = NSLock()
  private var textureID: Int64?
  private var frames = FarlinkFramePacer<Frame>()
  private var retired: Frame?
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
  func publish(_ frame: Frame, layout: FarlinkFrameLayout? = nil,
               at now: TimeInterval = ProcessInfo.processInfo.systemUptime) -> Bool {
    lock.lock()
    defer { lock.unlock() }
    guard textureID != nil else { return false }
    frames.push(frame, layout: layout, at: now)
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
    return frames.latest
  }

  /// A second draw must be armed even if the stream goes idle immediately
  /// after a pair. A producer wake already in flight can serve that purpose.
  func consume(at now: TimeInterval = ProcessInfo.processInfo.systemUptime)
    -> (image: Frame?, wake: Bool) {
    lock.lock()
    defer { lock.unlock() }
    let image = frames.pull(at: now) ?? frames.latest
    let wake = frames.hasPending && !wakeQueued
    if wake { wakeQueued = true }
    return (image, wake)
  }

  func clearPending() {
    lock.lock()
    defer { lock.unlock() }
    frames.discardPending()
  }

  func sample(at now: TimeInterval) -> [String: Any]? {
    lock.lock()
    defer { lock.unlock() }
    return frames.sample(at: now)
  }

  // Called on the platform thread before unregistering. A decode callback
  // already in flight may finish, but it cannot publish into an old texture.
  // Retains the last frame in `retired` until `releaseRetired()` runs after
  // the raster thread has finished any in-flight Paint() pass (fixes 12-09).
  func deactivate() -> Int64? {
    lock.lock()
    defer { lock.unlock() }
    let id = textureID
    textureID = nil
    retired = frames.latest
    frames = FarlinkFramePacer()
    wakeQueued = false
    return id
  }

  func releaseRetired() {
    lock.lock()
    defer { lock.unlock() }
    retired = nil
  }
}
