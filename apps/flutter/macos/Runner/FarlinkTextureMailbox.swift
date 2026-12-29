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

  mutating func record(gap: TimeInterval, wait: TimeInterval, skipped: Int) {
    count += 1
    self.wait += wait
    self.skipped += skipped
    longestGap = max(longestGap, gap)
  }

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

// A drawable can complete GPU work without ever being displayed. Only count
// unique, positive Core Animation presentation times. The on-screen callbacks
// can arrive out of order or after a surface was replaced. Each surface owns
// its own counter so old callbacks cannot inflate a new session's rate.
final class FarlinkSurfaceStats {
  private let lock = NSLock()
  private var first: TimeInterval?
  private var times = Set<TimeInterval>()

  func record(_ time: TimeInterval) {
    guard time.isFinite, time > 0 else { return }
    lock.lock()
    defer { lock.unlock() }
    first = min(first ?? time, time)
    // Remain bounded if the app stops polling while a session is hidden.
    if times.count >= 512 {
      times = times.filter { $0 > time - 1.2 }
      if times.count >= 512 { times.removeAll(keepingCapacity: true) }
    }
    times.insert(time)
  }

  func sample(at now: TimeInterval) -> Int? {
    lock.lock()
    defer { lock.unlock() }
    // Count a full second of actual display timestamps. A short reporting
    // offset lets late notifications land without delaying any picture.
    let end = now - 0.050
    let start = end - 1
    guard let first, first <= start else { return nil }
    times = times.filter { $0 > start }
    let count = times.lazy.filter { $0 <= end }.count
    guard count > 0 else { return nil }
    if traceTexturePulls {
      DispatchQueue.global(qos: .utility).async {
        NSLog("Farlink presented fps=%d", count)
      }
    }
    return count
  }
}

// Optional performance diagnostics. Independent of the network panel's
// sampling window. Never log session identifiers or picture contents.
private let traceTexturePulls = ProcessInfo.processInfo.environment["FARLINK_TRACE_PULLS"] == "1"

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
  private var fastArrivals = 0
  private var redraw = false
  private var stats = FarlinkPullStats()
  private var trace = FarlinkPullStats()
  private var traceDraws = 0
  private var tracePublishGap: TimeInterval = 0
  private var retried = false

  var hasPending: Bool { unread != 0 || redraw }
  var hasFreshPicture: Bool { unread != 0 && !redraw }

  // Leave a little room for two uneven 120 Hz decodes crossing vsync.
  // Never keep an older picture through two refresh intervals.
  private var pairWindow: TimeInterval { fastArrivals >= 4 ? 0.0155 : 0.011 }

  // At high rates a decode just after the engine's scheduling deadline
  // would miss the next vsync, then two frames compete for the following
  // pull. Allow one additional wake after an uneven stream narrowly misses
  // the deadline. This must stop even if two consumes have the same timestamp.
  mutating func shouldAnticipate(at now: TimeInterval, fresh: Bool) -> Bool {
    guard fastArrivals >= 4, now >= enqueuedAt else { return false }
    if fresh { return now - enqueuedAt < 0.016 }
    guard !retried, regular < 3, now - enqueuedAt < 0.012 else { return false }
    retried = true
    return true
  }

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
    retried = false
    if traceTexturePulls, latest != nil { tracePublishGap = max(tracePublishGap, gap) }
    if latest != nil && gap > 0 && gap < 0.013 {
      fastArrivals = min(9, fastArrivals + 1)
    } else {
      fastArrivals = gap < 0.022 && gap > 0 ? max(0, fastArrivals - 3) : 0
    }
    regular = abs(lastGap - gap) < 0.0008 ? min(regular + 1, 6) : 0
    lastGap = gap
    let uneven = regular < (fastArrivals >= 4 ? 6 : 3)
    earlier = unread == 1 && uneven && gap >= 0 && gap < pairWindow ? latest : nil
    earlierAt = enqueuedAt
    enqueuedAt = now
    latest = frame
    unread += 1
  }

  mutating func pull(at now: TimeInterval) -> Frame? {
    if traceTexturePulls { traceDraws += 1 }
    if redraw {
      redraw = false
      return latest
    }
    guard unread > 0 else { return nil }
    let gap = lastPull.map { now - $0 } ?? 0
    defer {
      lastPull = now
      earlier = nil
    }
    // Drop straight to the live edge on a missed draw, an idle window or
    // a third arrival. The age limit applies to the older frame only.
    if let earlier, let lastPull, now - lastPull < 0.018,
       now >= enqueuedAt, now - earlierAt <= max(0.012, pairWindow) {
      record(at: now, gap: gap, wait: now - earlierAt, skipped: 0)
      unread = 1
      return earlier
    }
    record(at: now, gap: gap, wait: max(0, now - enqueuedAt), skipped: unread - 1)
    unread = 0
    return latest
  }

  private mutating func record(at now: TimeInterval, gap: TimeInterval, wait: TimeInterval, skipped: Int) {
    stats.record(gap: gap, wait: wait, skipped: skipped)
    guard traceTexturePulls else { return }
    guard let start = trace.start else { trace.start = now; return }
    trace.record(gap: gap, wait: wait, skipped: skipped)
    guard now - start >= 1 else { return }
    let window = trace
    let draws = traceDraws
    let maxPublishGap = tracePublishGap
    traceDraws = 0
    tracePublishGap = 0
    trace = FarlinkPullStats(start: now)
    DispatchQueue.global(qos: .utility).async {
      NSLog("Farlink pulls fps=%.2f skipped=%d waitMs=%.2f maxGapMs=%.2f draws=%.2f maxInputGapMs=%.2f",
            Double(window.count) / (now - start), window.skipped,
            1000 * window.wait / Double(window.count), 1000 * window.longestGap,
            Double(draws) / (now - start), 1000 * maxPublishGap)
    }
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
    let fresh = frames.pull(at: now)
    let ahead = frames.shouldAnticipate(at: now, fresh: fresh != nil)
    let wake = !wakeQueued && (frames.hasPending || ahead)
    if wake { wakeQueued = true }
    // Even on an irregular stream, an empty pull can only retry once.
    return (fresh ?? frames.latest, wake)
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
