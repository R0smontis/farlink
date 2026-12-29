// Standalone test, kept separate from the app/Xcode test targets:
// swiftc -swift-version 5 Runner/FarlinkTextureMailbox.swift \
//   RunnerTests/FarlinkTextureMailboxCheck.swift -o /tmp/farlink-mailbox && /tmp/farlink-mailbox
import Dispatch
import Foundation

@main
enum FarlinkTextureMailboxCheck {
  private final class Frame {
    let number: Int

    init(_ number: Int) {
      self.number = number
    }
  }

  private final class WeakFrame {
    weak var value: Frame?

    init(_ value: Frame?) {
      self.value = value
    }
  }

  private final class Race: @unchecked Sendable {
    let mailbox = FarlinkTextureMailbox<Int>()
    private let lock = NSLock()
    private var queued = false

    func recordWake(_ newValue: Bool) {
      lock.lock()
      queued = newValue
      lock.unlock()
    }

    var postedNewWake: Bool {
      lock.lock()
      defer { lock.unlock() }
      return queued
    }
  }

  static func main() {
    checkBurstAndSingleFrame()
    checkPacing()
    checkHighRateWakes()
    checkDrawDeadlines()
    checkPullStats()
    checkPresentationStats()
    checkFrameLifetime()
    checkDetach()
    checkRaces()
    checkTrackingMode()
    print("PASS: macOS texture pacing, teardown and nested menu tracking")
  }

  private static func checkPresentationStats() {
    let output = FarlinkSurfaceStats()
    output.record(0)
    output.record(.nan)
    output.record(.infinity)
    precondition(output.sample(at: 3.05) == nil)
    // The first callback can arrive last, including across a stats poll.
    for i in (1...120).reversed() {
      let time = 2 + Double(i) / 120
      output.record(time)
      output.record(time)
    }
    output.record(3.02)
    precondition(output.sample(at: 2.99) == nil)
    output.record(2)
    precondition(output.sample(at: 3.051) == 120)
    precondition(output.sample(at: 4.05) == 1)
    precondition(output.sample(at: 5.05) == nil)
    var frames = FarlinkFramePacer<Int>()
    frames.push(7, layout: nil, at: 0.0)
    precondition(frames.hasFreshPicture)
    _ = frames.pull(at: 0.1)
    frames.redrawIfIdle()
    precondition(frames.hasPending && !frames.hasFreshPicture)
  }

  private static func checkHighRateWakes() {
    let box = FarlinkTextureMailbox<Int>()
    box.activate(2)
    for i in 0..<7 {
      let at = Double(i) / 120.0
      if box.publish(i, at: at) { precondition(box.takeQueuedWake() == 2) }
      let draw = box.consume(at: at + 0.002)
      precondition(draw.image == i)
      if i >= 4 {
        precondition(draw.wake && box.takeQueuedWake() == 2)
      }
    }
    // A pre-armed tick in a newly idle scene is the last one. It cannot
    // inflate the fresh-frame counter or spin on a static desktop.
    let idle = box.consume(at: 0.061)
    precondition(!idle.wake && idle.image == 6 && box.takeQueuedWake() == nil)
    let stats = box.sample(at: 1)!
    precondition(stats["fps"] as? Int == 7 && stats["skipped"] as? Int == 0)
    let burst = FarlinkTextureMailbox<Int>()
    burst.activate(3)
    for (n, at) in [0.0, 0.008, 0.018, 0.025, 0.034, 0.041, 0.05].enumerated() {
      if burst.publish(n, at: at) { _ = burst.takeQueuedWake() }
      if burst.consume(at: at + 0.001).wake { _ = burst.takeQueuedWake() }
    }
    let retry = burst.consume(at: 0.059)
    precondition(retry.wake && retry.image == 6 && burst.takeQueuedWake() == 3)
    precondition(!burst.consume(at: 0.059).wake)
    precondition(!burst.consume(at: 0.070).wake)
    precondition(burst.sample(at: 1)?["fps"] as? Int == 7)
    for i in 1...10 {
      let at = 2 + Double(i) / 60.0
      precondition(box.publish(i, at: at) && box.takeQueuedWake() == 2)
      precondition(!box.consume(at: at + 0.002).wake)
    }
  }

  private static func checkPacing() {
    let box = FarlinkTextureMailbox<Int>()
    box.activate(18)
    precondition(box.publish(1, at: 0) && box.takeQueuedWake() == 18)
    let first = box.consume(at: 0.001)
    precondition(first.image == 1 && !first.wake)
    // The second frame arrives after the wake, but before the draw. A
    // screenshot is allowed to read it and mustn't drain either slot.
    precondition(box.publish(2, at: 0.008))
    precondition(box.takeQueuedWake() == 18)
    precondition(box.publish(3, at: 0.009))
    precondition(box.snapshot() == 3)
    let pair = box.consume(at: 0.010)
    precondition(pair.image == 2 && !pair.wake)
    precondition(box.takeQueuedWake() == 18)
    precondition(box.consume(at: 0.018).image == 3)

    precondition(box.publish(4, at: 0.024))
    precondition(!box.publish(5, at: 0.025))
    precondition(box.takeQueuedWake() == 18)
    let rearmed = box.consume(at: 0.027)
    precondition(rearmed.image == 4 && rearmed.wake)
    precondition(box.takeQueuedWake() == 18)
    let tail = box.consume(at: 0.035)
    precondition(tail.image == 5 && !tail.wake)
    precondition(box.consume(at: 0.036).image == 5)
    precondition(box.takeQueuedWake() == nil)
    // A pending pair can't cross an SDR to HDR transition or unregister.
    precondition(box.publish(6, at: 0.040))
    precondition(!box.publish(7, at: 0.041))
    box.clearPending()
    precondition(box.consume(at: 0.042).image == 7)
    precondition(box.deactivate() == 18)
    precondition(box.takeQueuedWake() == nil && box.consume().image == nil)
  }

  private static func checkDrawDeadlines() {
    let landscape = FarlinkFrameLayout(width: 3200, height: 1440, format: 1)
    let portrait = FarlinkFrameLayout(width: 1440, height: 3200, format: 1)
    var frames = FarlinkFramePacer<Int>()
    func send(_ n: Int, _ ms: Double, _ layout: FarlinkFrameLayout? = nil) {
      frames.push(n, layout: layout ?? landscape, at: ms / 1000)
    }
    func draw(_ n: Int, _ ms: Double) {
      precondition(frames.pull(at: ms / 1000) == n)
    }
    send(1, 0); draw(1, 1)
    send(2, 8); send(3, 9); send(4, 10); draw(4, 11)
    send(5, 16); send(6, 17); draw(6, 30)
    send(7, 39); send(8, 40, portrait); draw(8, 41)
    send(9, 48, portrait); send(10, 49, .init(width: 1440, height: 3200, format: 2))
    draw(10, 50)
    send(11, 200); send(12, 201); draw(12, 202)
    precondition(!frames.hasPending && frames.pull(at: 0.210) == nil)
    for fps in [30, 60, 90, 120, 144, 240] {
      let step = 1000.0 / Double(fps)
      for n in 1...50 {
        let ms = 500 + step * Double(n)
        send(n, ms)
        draw(n, ms)
        precondition(!frames.hasPending)
      }
      // Same timing, decoder just crossed a refresh boundary. Catch up
      // immediately instead of adding a frame of permanent latency.
      send(51, 500 + 51 * step); send(52, 500 + 52 * step)
      draw(52, 500 + 52 * step)
    }
  }

  private static func checkPullStats() {
    var frames = FarlinkFramePacer<Int>()
    frames.push(1, layout: nil, at: 0)
    precondition(frames.pull(at: 0.001) == 1)
    frames.redrawIfIdle()
    precondition(frames.pull(at: 0.002) == 1)
    precondition(frames.pull(at: 0.003) == nil)
    frames.push(2, layout: nil, at: 0.009)
    frames.push(3, layout: nil, at: 0.010)
    frames.push(4, layout: nil, at: 0.011)
    precondition(frames.pull(at: 0.012) == 4)
    precondition(frames.sample(at: 0.2) == nil)
    let sample = frames.sample(at: 1)!
    precondition(sample["fps"] as? Int == 2 && sample["skipped"] as? Int == 2)
    precondition(abs((sample["waitMs"] as! Double) - 1) < 0.001)
    precondition(abs((sample["maxGapMs"] as! Double) - 11) < 0.001)
    let idle = frames.sample(at: 2)!
    precondition(idle["fps"] as? Int == 0 && idle["waitMs"] == nil)
    frames.discardPending()
    precondition(frames.sample(at: 4) == nil && !frames.hasPending)
  }

  // Simulate the nested loop of an NSMenu without opening a GUI on CI.
  private static func checkTrackingMode() {
    let loop = CFRunLoopGetMain()
    let tracking = CFRunLoopMode("FarlinkTestTracking" as CFString)
    CFRunLoopAddCommonMode(loop, tracking)
    let box = FarlinkTextureMailbox<Int>()
    box.activate(27)
    var notified = 0
    let nested = Timer(timeInterval: 0.25, repeats: false) { _ in }
    RunLoop.main.add(nested, forMode: RunLoop.Mode(rawValue: "FarlinkTestTracking"))
    defer { nested.invalidate() }
    FarlinkPlatformRunLoop.perform {
      precondition(Thread.isMainThread)
      precondition(box.publish(1))
      FarlinkPlatformRunLoop.perform {
        precondition(Thread.isMainThread && box.takeQueuedWake() == 27)
        notified += 1
      }
      CFRunLoopRunInMode(tracking, 0.05, false)
      precondition(notified == 1, "Video wake stalled inside menu tracking")
    }
    CFRunLoopRunInMode(.defaultMode, 0.1, false)
    precondition(notified == 1)
  }

  private static func checkBurstAndSingleFrame() {
    let box = FarlinkTextureMailbox<Int>()
    precondition(!box.publish(0) && box.snapshot() == nil)
    box.activate(42)
    precondition(box.registeredID == 42)

    let frameCount = 1_000
    var posted = 0
    for frame in 1...frameCount {
      if box.publish(frame) { posted += 1 }
    }
    precondition(posted == 1 && box.snapshot() == frameCount)
    precondition(box.takeQueuedWake() == 42 && box.takeQueuedWake() == nil)
    print("Blocked consumer, \(frameCount) submissions: \(frameCount) old posts, \(posted) new")

    // The platform turn, rather than raster consumption or a timer, rearms
    // notifications. Another isolated frame cannot be stranded when hidden.
    precondition(box.publish(frameCount + 1))
    precondition(box.takeQueuedWake() == 42)
    precondition(box.publish(frameCount + 2))
    precondition(box.takeQueuedWake() == 42)
    precondition(box.snapshot() == frameCount + 2)
  }

  private static func checkFrameLifetime() {
    let box = FarlinkTextureMailbox<Frame>()
    box.activate(1)
    var first: Frame? = Frame(1)
    let old = WeakFrame(first)
    precondition(box.publish(first!))
    first = nil
    precondition(old.value != nil)

    var rasterSnapshot = box.consume().image
    precondition(!box.publish(Frame(2)))
    precondition(box.snapshot()?.number == 2 && rasterSnapshot?.number == 1)
    precondition(old.value != nil)
    rasterSnapshot = nil
    precondition(old.value == nil)

    let newest = WeakFrame(box.snapshot())
    precondition(newest.value != nil)
    precondition(box.deactivate() == 1)
    // An in-flight raster pass may still refer to this buffer until
    // unregisterTexture completes its deferred teardown.
    precondition(box.snapshot() == nil && newest.value != nil)
    box.releaseRetired()
    precondition(newest.value == nil)
  }

  private static func checkDetach() {
    let old = FarlinkTextureMailbox<Int>()
    old.activate(7)
    precondition(old.publish(1))
    precondition(old.deactivate() == 7 && old.deactivate() == nil)
    precondition(!old.publish(2) && old.snapshot() == nil)

    let replacement = FarlinkTextureMailbox<Int>()
    replacement.activate(7)
    precondition(replacement.publish(3))
    precondition(old.takeQueuedWake() == nil)
    precondition(replacement.takeQueuedWake() == 7 && replacement.snapshot() == 3)
  }

  private static func checkRaces() {
    for _ in 0..<1_000 {
      let race = Race()
      race.mailbox.activate(55)
      precondition(race.mailbox.publish(1))
      DispatchQueue.concurrentPerform(iterations: 2) { i in
        if i == 0 {
          precondition(race.mailbox.takeQueuedWake() == 55)
        } else {
          race.recordWake(race.mailbox.publish(2))
        }
      }
      // If the producer published before the initial drain, its latest frame
      // is covered by that turn. Otherwise a new, drainable wake was armed.
      if race.postedNewWake {
        precondition(race.mailbox.takeQueuedWake() == 55)
      }
      precondition(race.mailbox.snapshot() == 2 && race.mailbox.takeQueuedWake() == nil)

      DispatchQueue.concurrentPerform(iterations: 2) { i in
        if i == 0 {
          precondition(race.mailbox.deactivate() == 55)
        } else {
          _ = race.mailbox.publish(3)
        }
      }
      precondition(race.mailbox.snapshot() == nil && race.mailbox.takeQueuedWake() == nil)
    }
  }
}
