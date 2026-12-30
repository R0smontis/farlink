import Foundation

@main
enum TrackpadTapPolicyCheck {
  static func main() {
    for contacts in [false, true] {
      let native = TrackpadTapPolicy(tapToClick: true, twoFingerSecondary: true)
      precondition(native.fallbackPhase(fingers: 1, contacts: contacts) == nil)
      precondition(native.fallbackPhase(fingers: 2, contacts: contacts) == nil)
      precondition(!native.remapPrimary(fingers: 2, sinceTwoFingerTap: 0))
      // A pair of fast physical clicks is never suppressed. The disabled
      // path retains the old synthetic secondary button and matching drag.
      let disabled = TrackpadTapPolicy(tapToClick: false, twoFingerSecondary: false)
      precondition(disabled.fallbackPhase(fingers: 1, contacts: contacts) == 5)
      precondition(disabled.fallbackPhase(fingers: 2, contacts: contacts) == 6)
      precondition(disabled.remapPrimary(fingers: 2, sinceTwoFingerTap: 1))
      precondition(disabled.remapPrimary(fingers: 0, sinceTwoFingerTap: 0.044))
      precondition(!disabled.remapPrimary(fingers: 0, sinceTwoFingerTap: 0.15))
      precondition(!disabled.remapPrimary(fingers: 1, sinceTwoFingerTap: 0.01))
      for flags in [(false, true), (true, false)] {
        let partial = TrackpadTapPolicy(tapToClick: flags.0, twoFingerSecondary: flags.1)
        precondition(partial.fallbackPhase(fingers: 2, contacts: contacts) == 6)
      }
      let unknown = TrackpadTapPolicy(tapToClick: nil, twoFingerSecondary: nil)
      precondition(unknown.fallbackPhase(fingers: 2, contacts: contacts) == nil)
      for fingers in 3...5 {
        precondition(native.fallbackPhase(fingers: fingers, contacts: contacts) == (contacts ? 4 : nil))
      }
    }
    print("PASS: one owner for trackpad taps, physical remapping and multi-finger gestures")
  }
}
