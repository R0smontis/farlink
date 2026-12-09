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
    checkFrameLifetime()
    checkDetach()
    checkRaces()
    print("PASS: macOS Flutter texture latest-frame mailbox")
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

    var rasterSnapshot = box.snapshot()
    precondition(!box.publish(Frame(2)))
    precondition(box.snapshot()?.number == 2 && rasterSnapshot?.number == 1)
    precondition(old.value != nil)
    rasterSnapshot = nil
    precondition(old.value == nil)

    let newest = WeakFrame(box.snapshot())
    precondition(newest.value != nil)
    precondition(box.deactivate() == 1)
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
