import Foundation

/// A tap can arrive as both indirect contacts and a later AppKit mouse
/// click. Decide who owns it before queuing a fallback. Never time-filter
/// real button pairs, since two rapid secondary clicks can be intentional.
struct TrackpadTapPolicy {
  let tapToClick: Bool?
  let twoFingerSecondary: Bool?

  static func current() -> Self {
    let defaults = UserDefaults.standard
    let builtIn = defaults.persistentDomain(forName: "com.apple.AppleMultitouchTrackpad")
    let external = defaults.persistentDomain(forName: "com.apple.driver.AppleBluetoothMultitouch.trackpad")
    let tap = CFPreferencesCopyValue("com.apple.mouse.tapBehavior" as CFString,
                                      kCFPreferencesAnyApplication, kCFPreferencesCurrentUser,
                                      kCFPreferencesCurrentHost) as? NSNumber
    return Self(
      tapToClick: (builtIn?["Clicking"] as? Bool) ?? (external?["Clicking"] as? Bool) ?? tap?.boolValue,
      twoFingerSecondary: (builtIn?["TrackpadRightClick"] as? Bool) ??
        (external?["TrackpadRightClick"] as? Bool)
    )
  }

  func fallbackPhase(fingers: Int, contacts: Bool) -> Int? {
    switch fingers {
    case 1: return tapToClick == false ? 5 : nil
    case 2: return tapToClick == false || twoFingerSecondary == false ? 6 : nil
    case 3...5: return contacts ? 4 : nil
    default: return nil
    }
  }

  func remapPrimary(fingers: Int, sinceTwoFingerTap: TimeInterval) -> Bool {
    twoFingerSecondary == false &&
      (fingers == 2 || (fingers == 0 && (0..<0.075).contains(sinceTwoFingerTap)))
  }
}
