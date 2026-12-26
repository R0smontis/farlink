import Cocoa
import FlutterMacOS

/// A separate channel keeps native menu tracking and slider callbacks local
/// to the Flutter view which opened the control center.
final class SessionControlMenus {
  private let channel: FlutterMethodChannel
  private var active: SessionControlMenu?

  init(messenger: FlutterBinaryMessenger, view: @escaping (Int64) -> NSView?) {
    channel = FlutterMethodChannel(name: "cn.farlink.app/control-menu", binaryMessenger: messenger)
    channel.setMethodCallHandler { [weak self] call, result in
      guard let self else { result(FlutterMethodNotImplemented); return }
      if call.method == "available" { result(true); return }
      guard let args = call.arguments as? [String: Any], let token = args["token"] as? Int else {
        result(FlutterMethodNotImplemented)
        return
      }
      switch call.method {
      case "show":
        guard let id = args["viewId"] as? NSNumber, let target = view(id.int64Value),
              let window = target.window, let rows = args["items"] as? [[String: Any]],
              !rows.isEmpty else {
          result(FlutterError(code: "missing_view", message: nil, details: nil))
          return
        }
        self.active?.cancel()
        let popup = SessionControlMenu(token: token, args: args, channel: self.channel)
        self.active = popup
        // Return to the run loop before entering AppKit's tracking loop.
        DispatchQueue.main.async { [weak self, weak target, weak window] in
          guard let self, self.active === popup, let target, let window,
                target.window === window, window.isVisible else {
            if self?.active === popup { self?.active = nil }
            result(["token": token])
            return
          }
          let reply = popup.present(in: target, rows: rows, args: args)
          if self.active === popup { self.active = nil }
          result(reply)
        }
      case "cancel":
        if self.active?.token == token { self.cancel() }
        result(nil)
      case "update":
        if self.active?.token == token { self.active?.update(args) }
        result(nil)
      default:
        result(FlutterMethodNotImplemented)
      }
    }
  }

  func cancel() {
    active?.cancel()
    active = nil
  }
}

private final class SessionControlMenu: NSObject {
  typealias Row = [String: Any]
  let token: Int
  private let channel: FlutterMethodChannel
  private let appearance: NSAppearance?
  private var root: NSMenu?
  private var selected: String?
  private var values: [String: Int] = [:]
  private var cancelled = false
  private var modeMenus: [String: NSMenu] = [:]
  private var opacity: CGFloat
  private var markers = NSHashTable<MenuOpacityMarker>.weakObjects()
  private static let icons = NSCache<NSString, NSImage>()

  init(token: Int, args: Row, channel: FlutterMethodChannel) {
    self.token = token
    self.channel = channel
    appearance = NSAppearance(named: args["dark"] as? Bool == true ? .darkAqua : .aqua)
    opacity = CGFloat(max(35, min(100, args["opacity"] as? Int ?? 100))) / 100
  }

  func present(in view: NSView, rows: [Row], args: Row) -> Row {
    let menu = makeMenu(rows: rows, title: "控制中心", isRoot: true)
    root = menu
    let x = (args["x"] as? NSNumber)?.doubleValue ?? view.bounds.width
    let top = (args["top"] as? NSNumber)?.doubleValue ?? 0
    let bottom = (args["bottom"] as? NSNumber)?.doubleValue ?? 0
    let size = menu.size
    let above = args["fromBall"] as? Bool == true &&
        bottom + size.height > view.bounds.height && top > view.bounds.height - bottom
    let y = above ? top - size.height - 5 : bottom + 5
    let origin = NSPoint(
      x: view.bounds.minX + max(4, min(x - size.width, view.bounds.width - size.width - 4)),
      y: view.isFlipped ? view.bounds.minY + y : view.bounds.maxY - y)
    menu.popUp(positioning: nil, at: origin, in: view)
    markers.allObjects.forEach { $0.restore() }
    var answer: Row = ["token": token]
    if !cancelled {
      answer["values"] = values
      answer["selected"] = selected
    }
    return answer
  }

  func cancel() {
    cancelled = true
    root?.cancelTrackingWithoutAnimation()
  }

  func update(_ args: Row) {
    if let percent = args["opacity"] as? Int { setOpacity(percent) }
    // The remote mode list can arrive after the popup is already tracking.
    // Replace only the corresponding leaves, keeping the menu path intact.
    if let modes = args["modes"] as? [String: [Row]] {
      for (branch, rows) in modes {
        guard let menu = modeMenus[branch] else { continue }
        menu.removeAllItems()
        populate(menu, rows)
      }
    }
  }

  private func setOpacity(_ percent: Int) {
    opacity = CGFloat(max(35, min(100, percent))) / 100
    markers.allObjects.forEach { $0.opacity = opacity }
  }

  @objc private func choose(_ sender: NSMenuItem) {
    guard sender.isEnabled else { return }
    selected = sender.representedObject as? String
  }

  private func makeMenu(rows: [Row], title: String, isRoot: Bool = false) -> NSMenu {
    let menu = NSMenu(title: title)
    menu.autoenablesItems = false
    menu.appearance = appearance
    menu.minimumWidth = isRoot ? 236 : 188
    populate(menu, rows)
    return menu
  }

  private func populate(_ menu: NSMenu, _ rows: [Row]) {
    for row in rows {
      if row["type"] as? String == "separator" {
        if menu.numberOfItems > 0 { menu.addItem(.separator()) }
        continue
      }
      guard let label = row["label"] as? String else { continue }
      if row["type"] as? String == "heading" {
        if #available(macOS 14, *) {
          menu.addItem(.sectionHeader(title: label))
        } else {
          menu.addItem(withTitle: label, action: nil, keyEquivalent: "").isEnabled = false
        }
        continue
      }
      guard let id = row["id"] as? String else { continue }
      if row["type"] as? String == "slider" {
        let item = NSMenuItem(title: label, action: nil, keyEquivalent: "")
        item.view = MenuSlider(row: row) { [weak self] value in
          guard let self, !self.cancelled, self.values[id] != value else { return }
          self.values[id] = value
          if id == "menuOpacity" { self.setOpacity(value) }
          self.channel.invokeMethod("slider", arguments: ["token": self.token, "id": id, "value": value])
        }
        menu.addItem(item)
        continue
      }

      let tag = row["tag"] as? String ?? ""
      let title = tag.isEmpty ? label : label + "    " + tag
      let item = NSMenuItem(title: title, action: #selector(choose(_:)), keyEquivalent: "")
      item.target = self
      item.representedObject = id
      item.isEnabled = row["enabled"] as? Bool == true
      item.state = row["checked"] as? Bool == true ? .on : .off
      if row["destructive"] as? Bool == true {
        item.attributedTitle = NSAttributedString(string: title, attributes: [.foregroundColor: NSColor.systemRed])
      }
      if let subtitle = row["subtitle"] as? String, !subtitle.isEmpty {
        item.toolTip = subtitle
        if #available(macOS 14.4, *), subtitle.count <= 30 { item.subtitle = subtitle }
      }
      item.image = image(for: row)
      #if compiler(>=6.4)
      if #available(macOS 27.0, *) { item.preferredImageVisibility = .visible }
      #endif
      if let shortcut = row["shortcut"] as? String { setShortcut(shortcut, on: item) }
      menu.addItem(item)
      if let children = row["children"] as? [Row] {
        let submenu = makeMenu(rows: children, title: label)
        item.submenu = submenu
        if let key = row["branch"] as? String,
           ["displayResolution", "displayRefreshRate", "displayScale"].contains(key) {
          modeMenus[key] = submenu
        }
      }
    }

    // Use the hosting window of this menu only. Do not walk NSApp.windows or
    // change the alpha of the session view or of another application's menu.
    let marker = MenuOpacityMarker(frame: NSRect(x: 0, y: 0, width: 1, height: 1))
    marker.opacity = opacity
    markers.add(marker)
    let markerItem = NSMenuItem()
    markerItem.view = marker
    markerItem.isEnabled = false
    markerItem.setAccessibilityElement(false)
    menu.addItem(markerItem)
  }

  private func image(for row: Row) -> NSImage? {
    if let symbol = row["symbol"] as? String {
      if let image = Self.icons.object(forKey: symbol as NSString) { return image }
      guard let glyph = NSImage(systemSymbolName: symbol, accessibilityDescription: nil),
            glyph.size.width > 0, glyph.size.height > 0 else { return nil }
      // SF Symbols have variable intrinsic widths. Give them the same column
      // and optical inset as the template artwork, without stretching them.
      let size = NSSize(width: 16, height: 16)
      let scale = 14 / max(glyph.size.width, glyph.size.height)
      let width = glyph.size.width * scale, height = glyph.size.height * scale
      let image = NSImage(size: size, flipped: false) { rect in
        glyph.draw(in: NSRect(x: rect.midX - width / 2, y: rect.midY - height / 2,
                              width: width, height: height))
        return true
      }
      image.isTemplate = true
      Self.icons.setObject(image, forKey: symbol as NSString)
      return image
    }
    guard let path = row["icon"] as? String,
          path.hasPrefix("assets/home_icons/"), !path.contains(".."), path.hasSuffix(".png")
    else { return nil }
    if let image = Self.icons.object(forKey: path as NSString) { return image }
    let key = FlutterDartProject.lookupKey(forAsset: path)
    let asset = Bundle.main.bundleURL.appendingPathComponent(key)
    guard let image = NSImage(contentsOf: asset) else { return nil }
    // Use AppKit's image column and baseline, not a separate stack of icons.
    image.size = NSSize(width: 16, height: 16)
    image.isTemplate = true
    Self.icons.setObject(image, forKey: path as NSString)
    return image
  }

  private func setShortcut(_ shortcut: String, on item: NSMenuItem) {
    var flags: NSEvent.ModifierFlags = []
    var key = shortcut
    for (glyph, modifier) in [("⌃", NSEvent.ModifierFlags.control), ("⌥", .option),
                              ("⇧", .shift), ("⌘", .command)] where key.hasPrefix(glyph) {
      flags.insert(modifier)
      key.removeFirst()
    }
    let special = ["↵": "\r", "Tab": "\t", "Space": " ", "Backspace": "\u{8}",
                   "←": "\u{f702}", "→": "\u{f703}", "↑": "\u{f700}", "↓": "\u{f701}",
                   "Home": "\u{f729}", "End": "\u{f72b}", "Page Up": "\u{f72c}",
                   "Page Down": "\u{f72d}", "Delete": "\u{f728}", "Insert": "\u{f727}"]
    if let specialKey = special[key] {
      item.keyEquivalent = specialKey
    } else if key.count == 1 {
      item.keyEquivalent = key.lowercased()
    } else if key.first == "F", let n = Int(key.dropFirst()), (1...12).contains(n),
              let scalar = UnicodeScalar(0xf703 + n) {
      item.keyEquivalent = String(scalar)
    }
    item.keyEquivalentModifierMask = flags
  }
}

private final class MenuOpacityMarker: NSView {
  var opacity: CGFloat = 1 { didSet { apply() } }
  private weak var popup: NSWindow?
  private var original: CGFloat = 1

  override func viewDidMoveToWindow() {
    super.viewDidMoveToWindow()
    restore()
    guard let window, !window.canBecomeMain, window.level.rawValue > NSWindow.Level.normal.rawValue else { return }
    popup = window
    original = window.alphaValue
    apply()
  }

  private func apply() { popup?.alphaValue = opacity }
  func restore() {
    popup?.alphaValue = original
    popup = nil
  }
}

private final class MenuSlider: NSView {
  private let slider = NSSlider()
  private let value = NSTextField(labelWithString: "")
  private let unit: String
  private let changed: (Int) -> Void

  init(row: [String: Any], changed: @escaping (Int) -> Void) {
    self.changed = changed
    unit = row["unit"] as? String ?? ""
    super.init(frame: NSRect(x: 0, y: 0, width: 244, height: 54))
    let title = NSTextField(labelWithString: row["label"] as? String ?? "")
    title.frame = NSRect(x: 16, y: 31, width: 126, height: 17)
    title.font = .menuFont(ofSize: 13)
    value.font = .monospacedDigitSystemFont(ofSize: 12, weight: .regular)
    value.alignment = .right
    value.frame = NSRect(x: 144, y: 31, width: 84, height: 17)
    value.autoresizingMask = [.minXMargin]
    slider.frame = NSRect(x: 12, y: 5, width: 220, height: 24)
    slider.autoresizingMask = [.width]
    slider.minValue = (row["min"] as? NSNumber)?.doubleValue ?? 0
    slider.maxValue = (row["max"] as? NSNumber)?.doubleValue ?? 100
    slider.doubleValue = (row["value"] as? NSNumber)?.doubleValue ?? 0
    slider.isContinuous = true
    slider.setAccessibilityLabel(title.stringValue)
    slider.target = self
    slider.action = #selector(slide)
    value.stringValue = "\(Int(slider.doubleValue.rounded()))\(unit)"
    for child in [title, value, slider] as [NSView] { addSubview(child) }
  }

  required init?(coder: NSCoder) { nil }

  @objc private func slide() {
    let current = Int(slider.doubleValue.rounded())
    value.stringValue = "\(current)\(unit)"
    changed(current)
  }
}
