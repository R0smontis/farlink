import Cocoa
import FlutterMacOS
import SwiftUI

/// One AppKit control per main view. Popovers are separate windows, so the
/// trailing buttons can center their contents beyond the edge of the host.
final class HomeToolbarFactory: NSObject, FlutterPlatformViewFactory {
  static let viewType = "cn.farlink.app/home-toolbar"
  private weak var messenger: FlutterBinaryMessenger?

  init(_ messenger: FlutterBinaryMessenger) { self.messenger = messenger }

  func createArgsCodec() -> (FlutterMessageCodec & NSObjectProtocol)? {
    FlutterStandardMessageCodec.sharedInstance()
  }

  func create(withViewIdentifier id: Int64, arguments args: Any?) -> NSView {
    guard let messenger else { return NSView() }
    let channel = FlutterMethodChannel(name: "\(Self.viewType)/\(id)", binaryMessenger: messenger)
    return HomeToolbar(channel: channel, initial: args as? [String: Any] ?? [:])
  }
}

enum HomeTool: Int, CaseIterable {
  case display, history, account, more

  var label: String {
    switch self {
    case .display: return "无线副屏"
    case .history: return "连接记录"
    case .account: return "账号与同步"
    case .more: return "更多"
    }
  }

  var image: NSImage? {
    switch self {
    case .display: return NSImage(named: "HomeSecondScreen")
    case .history: return NSImage(named: "HomeBell")
    case .account: return NSImage(named: "HomeAccount")
    case .more: return NSImage(named: "HomeMore")
    }
  }
}

private final class HomeToolbarButton: NSButton {
  private let normal: NSImage?
  private let hover: NSImage?
  var onPressTracking: ((Bool) -> Void)?

  init(tool: HomeTool) {
    let artwork = tool.image
    normal = artwork
    hover = Self.feedbackImage(artwork, pressed: false)
    super.init(frame: NSRect(x: tool.rawValue * 44, y: 0, width: 36, height: 36))
    // AppKit swaps only the image, including during drag-out/re-entry and Space.
    setButtonType(.momentaryChange)
    bezelStyle = .toolbar
    isBordered = false
    showsBorderOnlyWhileMouseInside = false
    (cell as? NSButtonCell)?.imageDimsWhenDisabled = false
    imagePosition = .imageOnly
    imageScaling = .scaleNone
    image = artwork
    alternateImage = Self.feedbackImage(artwork, pressed: true)
    title = ""
    tag = tool.rawValue
    setAccessibilityLabel(tool.label)
    toolTip = tool.label
  }

  required init?(coder: NSCoder) { nil }

  private static func feedbackImage(_ artwork: NSImage?, pressed: Bool) -> NSImage? {
    guard let artwork else { return nil }
    let diameter: CGFloat = 28
    let size = NSSize(width: max(diameter, artwork.size.width), height: max(diameter, artwork.size.height))
    let image = NSImage(size: size, flipped: false) { bounds in
      let icon = NSRect(x: bounds.midX - artwork.size.width / 2,
                        y: bounds.midY - artwork.size.height / 2,
                        width: artwork.size.width, height: artwork.size.height)
      artwork.draw(in: icon)
      if pressed {
        // Raise the template's 60% alpha to 80% without thickening its edges.
        artwork.draw(in: icon, from: .zero, operation: .plusLighter, fraction: 1.0 / 3)
      }
      NSColor.black.withAlphaComponent(pressed ? 0.08 : 0.05).setFill()
      let circle = bounds.insetBy(dx: (bounds.width - diameter) / 2, dy: (bounds.height - diameter) / 2)
      NSBezierPath(ovalIn: circle).fill()
      return true
    }
    image.isTemplate = true
    return image
  }

  func updateFeedback(selected: Bool, hovered: Bool) {
    let next = selected ? alternateImage : (hovered ? hover : normal)
    if image !== next { image = next }
  }

  override func mouseDown(with event: NSEvent) {
    // Let NSButton track its alternate image, including drag out and back in.
    onPressTracking?(true)
    defer { onPressTracking?(false) }
    super.mouseDown(with: event)
  }
}

private final class HomeToolbar: NSView, NSPopoverDelegate {
  private let channel: FlutterMethodChannel
  private let model = HomeToolbarModel()
  private let material = NSVisualEffectView(frame: .zero)
  private let controls = NSView(frame: NSRect(x: 0, y: 0, width: 168, height: 36))
  private var buttons = [HomeToolbarButton]()
  private var popover: NSPopover?
  private var trackingMenu: NSMenu?
  private var selectedTool: HomeTool?
  private weak var observedWindow: NSWindow?
  private static let keyChanges = [
    NSWindow.didBecomeKeyNotification, NSWindow.didResignKeyNotification,
  ]
  private var trackingPress = false
  private var hoveredTool: HomeTool?
  private var selection: String?
  private var interactive = false

  init(channel: FlutterMethodChannel, initial: [String: Any]) {
    self.channel = channel
    super.init(frame: controls.frame)
    installMaterial()
    // Track the whole strip. AppKit can deliver enter/exit out of order when
    // crossing siblings, particularly while Flutter is laying out the view.
    addTrackingArea(NSTrackingArea(rect: .zero, options: [
      .inVisibleRect, .activeInKeyWindow, .mouseEnteredAndExited, .mouseMoved,
    ], owner: self))
    for tool in HomeTool.allCases {
      let button = HomeToolbarButton(tool: tool)
      button.onPressTracking = { [weak self] tracking in
        self?.trackingPress = tracking
        self?.syncHover()
      }
      button.target = self
      button.action = #selector(clicked(_:))
      controls.addSubview(button)
      buttons.append(button)
    }
    update(initial)
    channel.setMethodCallHandler { [weak self] call, result in
      switch call.method {
      case "update":
        if let args = call.arguments as? [String: Any] { self?.update(args) }
      case "dispose":
        self?.interactive = false
        self?.dismiss()
      default: result(FlutterMethodNotImplemented); return
      }
      result(nil)
    }
  }

  required init?(coder: NSCoder) { nil }

  deinit {
    channel.setMethodCallHandler(nil)
    NotificationCenter.default.removeObserver(self)
  }

  private func installMaterial() {
    // Flutter reorders the container for every frame in every window.
    // NSGlassEffectView registers more AppKit observers on each same-window
    // move, even when the button strip itself is unchanged. NSVisualEffectView
    // keeps a stable registration set under the same lifecycle.
    material.frame = bounds
    material.autoresizingMask = [.width, .height]
    material.material = .headerView
    material.blendingMode = .withinWindow
    material.wantsLayer = true
    material.layer?.cornerRadius = bounds.height / 2
    material.layer?.masksToBounds = true
    material.layer?.borderWidth = 0.5
    material.addSubview(controls)
    addSubview(material)
  }

  override func viewWillMove(toWindow newWindow: NSWindow?) {
    if let previous = observedWindow, previous !== newWindow {
      for name in Self.keyChanges {
        NotificationCenter.default.removeObserver(self, name: name, object: previous)
      }
      observedWindow = nil
      dismiss()
      setHover(nil)
    }
    super.viewWillMove(toWindow: newWindow)
  }

  override func viewDidMoveToWindow() {
    super.viewDidMoveToWindow()
    // Flutter can reinsert the platform-view container into the same
    // window on every presentation. Register once per window, otherwise
    // NotificationCenter grows with every frame and stalls the main thread.
    guard let window, observedWindow !== window else { return }
    observedWindow = window
    for name in Self.keyChanges {
      NotificationCenter.default.addObserver(self, selector: #selector(tint),
                                             name: name, object: window)
    }
    tint()
  }

  override func hitTest(_ point: NSPoint) -> NSView? {
    interactive ? super.hitTest(point) : nil
  }

  override func mouseEntered(with event: NSEvent) { syncHover(at: event.locationInWindow) }
  override func mouseMoved(with event: NSEvent) { syncHover(at: event.locationInWindow) }
  override func mouseExited(with event: NSEvent) { setHover(nil) }

  override func viewDidHide() {
    super.viewDidHide()
    setHover(nil)
  }

  override func viewDidUnhide() {
    super.viewDidUnhide()
    syncHover()
  }

  private func syncHover(at location: NSPoint? = nil) {
    guard interactive, !trackingPress, selectedTool == nil,
          let window, window.isKeyWindow, !isHiddenOrHasHiddenAncestor else {
      setHover(nil)
      return
    }
    // Use the event's position during movement. After a nested tracking
    // loop, layout update or focus change, sample the current position once.
    let point = controls.convert(location ?? window.mouseLocationOutsideOfEventStream, from: nil)
    let hit = controls.visibleRect.contains(point) ? buttons.first { $0.frame.contains(point) } : nil
    setHover(hit.flatMap { HomeTool(rawValue: $0.tag) })
  }

  private func setHover(_ tool: HomeTool?) {
    guard hoveredTool != tool else { return }
    hoveredTool = tool
    updateFeedback()
  }

  private func updateFeedback() {
    for button in buttons {
      button.updateFeedback(selected: interactive && selectedTool?.rawValue == button.tag,
                            hovered: hoveredTool?.rawValue == button.tag)
    }
  }

  private func update(_ args: [String: Any]) {
    interactive = args["enabled"] as? Bool == true
    controls.setAccessibilityHidden(!interactive)
    let state = HomeToolbarState(args)
    if !interactive || state.username != model.state.username || state.signedIn != model.state.signedIn {
      dismiss()
    }
    if model.state != state { model.state = state }
    let name: NSAppearance.Name = state.dark ? .darkAqua : .aqua
    if appearance?.name != name {
      appearance = NSAppearance(named: name)
      popover?.appearance = appearance
    }
    tint()
  }

  @objc private func tint() {
    // The artwork already carries the active 60% ink. A transient popover
    // can take key focus without the user leaving the main window.
    let ink: NSColor = model.state.dark ? .white : .black
    material.layer?.borderColor = ink.withAlphaComponent(model.state.dark ? 0.21 : 0.13).cgColor
    let active = window?.isKeyWindow == true || selectedTool != nil
    for button in buttons {
      button.isEnabled = interactive
      button.contentTintColor = ink
      button.alphaValue = active ? 1 : 0.5
    }
    syncHover()
    updateFeedback()
  }

  private func dismiss() {
    trackingMenu?.cancelTrackingWithoutAnimation()
    popover?.close()
    popover = nil
    selectedTool = nil
    tint()
  }

  func popoverDidClose(_ notification: Notification) {
    guard let closed = notification.object as? NSPopover, closed === popover else { return }
    popover = nil
    selectedTool = nil
    tint()
  }

  @objc private func clicked(_ sender: NSButton) {
    guard interactive, let tool = HomeTool(rawValue: sender.tag), trackingMenu == nil else { return }
    let toggling = selectedTool == tool
    dismiss()
    if toggling { return }
    if tool == .history {
      send("history")
      return
    }
    selectedTool = tool
    tint()
    channel.invokeMethod("activity", arguments: nil)
    if tool == .more {
      FarlinkPlatformRunLoop.perform { [weak self] in
        guard let self, self.selectedTool == .more, self.window?.isVisible == true else { return }
        self.showMenu()
      }
      return
    }
    present(tool, from: sender)
  }

  private func present(_ tool: HomeTool, from sender: NSButton) {
    let panel = NSPopover()
    panel.behavior = .transient
    panel.appearance = appearance
    panel.delegate = self
    let root = HomeToolbarPanel(tool: tool, model: model) { [weak self, weak panel] action, id in
      guard let self, let panel, self.popover === panel, self.interactive else { return }
      if action != "sync" && action != "displayStart" && action != "displayStop" { self.dismiss() }
      if action == "layout", let url = URL(string: "x-apple.systempreferences:com.apple.Displays-Settings.extension") {
        if !NSWorkspace.shared.open(url) { self.send("layoutError") }
      } else {
        self.send(action, id)
      }
    }
    // Size SwiftUI before AppKit positions the arrow. Otherwise it shows
    // the default 320pt hosting view, then grows/shrinks from the far edge.
    let hosting = NSHostingController(rootView: root)
    let size = hosting.view.fittingSize
    hosting.view.setFrameSize(size)
    panel.contentViewController = hosting
    panel.contentSize = size
    popover = panel
    panel.show(relativeTo: sender.bounds.insetBy(dx: 0, dy: 5), of: sender, preferredEdge: .minY)
    if !panel.isShown { dismiss() }
  }

  private func send(_ action: String, _ id: String? = nil) {
    guard interactive, window?.isVisible == true else { return }
    channel.invokeMethod(action, arguments: id)
  }

  private func showMenu() {
    let popup = NSMenu()
    popup.appearance = appearance
    popup.autoenablesItems = false
    popup.minimumWidth = 140
    popup.showsStateColumn = true
    func add(_ title: String, _ action: String, _ icon: NSImage?) {
      let item = popup.addItem(withTitle: title, action: #selector(menuAction(_:)), keyEquivalent: "")
      item.target = self
      item.representedObject = action
      item.offStateImage = icon
    }
    add("安全锁定", "lock", HomeArtwork.icon("question_safe_lock_normal"))
    add("设置", "settings", HomeArtwork.icon("top_user_info_setting_normal"))
    add("帮助与反馈", "help", NSImage(named: "HomeHelp"))
    add("服务状态", "status", HomeArtwork.serviceStatus)
    add("关于", "about", HomeArtwork.icon("question_about_normal"))
    popup.addItem(.separator())
    add("检查更新", "update", HomeArtwork.icon("question_update_normal"))
    popup.items.last?.isEnabled = model.state.canCheck
    selection = nil
    trackingMenu = popup
    let button = buttons[HomeTool.more.rawValue]
    let origin = NSPoint(x: button.frame.midX - popup.size.width / 2 + 6, y: -12)
    popup.popUp(positioning: nil, at: origin, in: controls)
    trackingMenu = nil
    if interactive, selectedTool == .more, let selection {
      if selection == "help" {
        present(.more, from: button)
        return
      }
      send(selection)
    }
    selectedTool = nil
    tint()
  }

  @objc private func menuAction(_ item: NSMenuItem) {
    guard let action = item.representedObject as? String, item.isEnabled else { return }
    selection = action
  }
}

/// Shared desktop artwork already bundled in Flutter's asset directory.
enum HomeArtwork {
  // The menu right-aligns its 15pt symbol in the 18pt state column.
  // Center it in the same canvas as its neighbors, shifting the ink left 1.5pt.
  static let serviceStatus: NSImage? = {
    guard let symbol = NSImage(systemSymbolName: "server.rack", accessibilityDescription: nil)?
      .withSymbolConfiguration(.init(pointSize: 13, weight: .regular, scale: .small)) else { return nil }
    let image = NSImage(size: NSSize(width: 18, height: 18), flipped: false) { bounds in
      symbol.draw(at: NSPoint(x: bounds.midX - symbol.size.width / 2,
                              y: bounds.midY - symbol.size.height / 2),
                  from: .zero, operation: .sourceOver, fraction: 1)
      return true
    }
    image.isTemplate = true
    return image
  }()

  static func icon(_ suffix: String) -> NSImage? {
    let image = asset("icon_spilt_home_" + suffix)
    image?.size = NSSize(width: 18, height: 18)
    image?.isTemplate = true
    return image
  }

  private static let images = NSCache<NSString, NSImage>()

  static func asset(_ name: String) -> NSImage? {
    if let image = images.object(forKey: name as NSString) { return image }
    let key = FlutterDartProject.lookupKey(forAsset: "assets/home_icons/\(name).png")
    guard let image = NSImage(contentsOf: Bundle.main.bundleURL.appendingPathComponent(key)) else { return nil }
    images.setObject(image, forKey: name as NSString)
    return image
  }
}
