import AVFoundation
import Cocoa
import CoreGraphics
import CoreVideo
import FlutterMacOS

// MARK: - Zero-Copy CVPixelBuffer FlutterTexture

private typealias FarlinkVideoFrameCallbackC = @convention(c) (
  UnsafeMutableRawPointer?,
  UnsafePointer<CChar>?,
  Int32,
  Int32,
  UnsafePointer<UInt8>?,
  Int,
  UnsafeMutableRawPointer?,
  UInt64
) -> Void

private typealias FarlinkSetVideoCallbackC = @convention(c) (
  UnsafeMutableRawPointer?,
  FarlinkVideoFrameCallbackC?,
  UnsafeMutableRawPointer?
) -> Void

private typealias FarlinkShellDragViewC = @convention(c) (
  UnsafeMutableRawPointer?, UnsafeMutableRawPointer?, UnsafePointer<CChar>?
) -> Int32

private typealias FlutterEngineWindowKeyNotifyC = @convention(c) (
  AnyObject, Selector, Int64
) -> Void

final class FarlinkVideoTexture: NSObject, FlutterTexture {
  private let mailbox = FarlinkTextureMailbox<CVPixelBuffer>()
  private weak var registry: FlutterTextureRegistry?

  var textureId: Int64? { mailbox.registeredID }

  init(registry: FlutterTextureRegistry) {
    self.registry = registry
    super.init()
  }

  func submitNativePixelBuffer(_ rawPtr: UnsafeMutableRawPointer) {
    let pixelBuffer = Unmanaged<CVPixelBuffer>.fromOpaque(rawPtr).takeUnretainedValue()
    publish(pixelBuffer)
  }

  func submitNv12(data: UnsafePointer<UInt8>, size: Int, width: Int, height: Int) {
    guard width > 0, height > 0 else { return }
    let ySize = width * height
    let uvSize = ySize / 2
    guard size >= ySize + uvSize else { return }

    var pb: CVPixelBuffer?
    let attrs: [CFString: Any] = [
      kCVPixelBufferIOSurfacePropertiesKey: [:],
      kCVPixelBufferMetalCompatibilityKey: true,
    ]
    let status = CVPixelBufferCreate(
      kCFAllocatorDefault,
      width,
      height,
      kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange,
      attrs as CFDictionary,
      &pb
    )
    guard status == kCVReturnSuccess, let buffer = pb else { return }

    CVPixelBufferLockBaseAddress(buffer, [])
    if let yDest = CVPixelBufferGetBaseAddressOfPlane(buffer, 0) {
      let stride = CVPixelBufferGetBytesPerRowOfPlane(buffer, 0)
      for row in 0..<height {
        memcpy(yDest.advanced(by: row * stride), data.advanced(by: row * width), width)
      }
    }
    if let uvDest = CVPixelBufferGetBaseAddressOfPlane(buffer, 1) {
      let stride = CVPixelBufferGetBytesPerRowOfPlane(buffer, 1)
      let uvSrc = data.advanced(by: ySize)
      for row in 0..<(height / 2) {
        memcpy(uvDest.advanced(by: row * stride), uvSrc.advanced(by: row * width), width)
      }
    }
    CVPixelBufferUnlockBaseAddress(buffer, [])

    publish(buffer)
  }

  func activate(_ textureId: Int64) {
    mailbox.activate(textureId)
  }

  func deactivate() -> Int64? {
    mailbox.deactivate()
  }

  private func publish(_ buffer: CVPixelBuffer) {
    guard mailbox.publish(buffer) else { return }
    DispatchQueue.main.async { [weak self] in
      guard let self, let tid = self.mailbox.takeQueuedWake() else { return }
      self.registry?.textureFrameAvailable(tid)
    }
  }

  func copyPixelBuffer() -> Unmanaged<CVPixelBuffer>? {
    guard let buffer = mailbox.snapshot() else { return nil }
    return Unmanaged.passRetained(buffer)
  }
}

// MARK: - FarlinkNativePlugin

final class FarlinkNativePlugin: NSObject, FlutterPlugin, NSWindowDelegate {
  private let channel: FlutterMethodChannel
  private weak var window: NSWindow?
  private weak var view: NSView?
  private weak var engine: FlutterEngine?
  private weak var mainViewController: FlutterViewController?
  private let textureRegistry: FlutterTextureRegistry
  private let texturesLock = NSLock()
  private var textures: [String: FarlinkVideoTexture] = [:]
  private var sessionWindow: NSWindow?
  private var sessionViewController: FlutterViewController?
  private var closingSessionProgrammatically = false
  private var savedNormalFrame: NSRect?
  private var savedMinSize: NSSize?
  private var savedPreSessionFrame: NSRect?
  private var savedPreSessionMinSize: NSSize?
  private var mainWindowObservers: [NSObjectProtocol] = []
  private var sessionWindowObservers: [NSObjectProtocol] = []
  private var preFullscreenFrame: NSRect?
  private static var sharedForCallback: FarlinkNativePlugin?

  private var activeSessionTargetWindow: NSWindow? {
    sessionWindow ?? window ?? NSApp.keyWindow
  }

  init(
    channel: FlutterMethodChannel,
    view: NSView?,
    window: NSWindow?,
    engine: FlutterEngine?,
    registry: FlutterTextureRegistry
  ) {
    self.channel = channel
    self.view = view
    self.window = window ?? view?.window
    self.engine = engine
    self.textureRegistry = registry
    super.init()
    FarlinkNativePlugin.sharedForCallback = self
    installMainWindowObservers()
  }

  deinit {
    let center = NotificationCenter.default
    for observer in mainWindowObservers {
      center.removeObserver(observer)
    }
    for observer in sessionWindowObservers {
      center.removeObserver(observer)
    }
    mainWindowObservers.removeAll()
    sessionWindowObservers.removeAll()
  }

  static func register(with registrar: FlutterPluginRegistrar) {
    register(
      with: registrar,
      mainWindow: registrar.view?.window,
      engine: (registrar.viewController as? FlutterViewController)?.engine
    )
  }

  @discardableResult
  static func register(
    with registrar: FlutterPluginRegistrar,
    mainWindow: NSWindow?,
    engine: FlutterEngine?
  ) -> FarlinkNativePlugin {
    let channel = FlutterMethodChannel(
      name: "cn.farlink.app/native",
      binaryMessenger: registrar.messenger
    )
    let instance = FarlinkNativePlugin(
      channel: channel,
      view: registrar.view ?? mainWindow?.contentViewController?.view,
      window: mainWindow ?? registrar.view?.window,
      engine: engine ?? (registrar.viewController as? FlutterViewController)?.engine,
      registry: registrar.textures
    )
    registrar.addMethodCallDelegate(instance, channel: channel)
    return instance
  }

  func attachMainViewController(_ controller: FlutterViewController) {
    mainViewController = controller
    view = controller.view
    if engine == nil {
      engine = controller.engine
    }
    if window == nil {
      window = controller.view.window
    }
  }

  func notifyMainWindowFocused() {
    guard let controller = mainViewController, controller.attached() else { return }
    notifyEngineWindowKey(viewIdentifier: controller.viewIdentifier, becameKey: true)
  }

  func handle(_ call: FlutterMethodCall, result: @escaping FlutterResult) {
    let args = call.arguments as? [String: Any] ?? [:]
    switch call.method {
    case "requestMicrophonePermission":
      switch AVCaptureDevice.authorizationStatus(for: .audio) {
      case .authorized:
        result(true)
      case .notDetermined:
        AVCaptureDevice.requestAccess(for: .audio) { granted in
          DispatchQueue.main.async { result(granted) }
        }
      default:
        result(false)
      }

    case "shellDragView":
      let forSession = args["forSessionWindow"] as? Bool ?? false
      let currentMainView = view ?? mainViewController?.view ?? window?.contentViewController?.view
      let targetView = forSession ? (sessionViewController?.view ?? currentMainView) : currentMainView
      guard let targetView,
            let coreAddr = (args["coreHandleAddress"] as? NSNumber)?.int64Value,
            let commandAddr = (args["commandAddress"] as? NSNumber)?.int64Value,
            let request = args["request"] as? String,
            let core = UnsafeMutableRawPointer(bitPattern: Int(coreAddr)),
            let command = UnsafeMutableRawPointer(bitPattern: Int(commandAddr)) else {
        result(false)
        return
      }
      let invoke = unsafeBitCast(command, to: FarlinkShellDragViewC.self)
      result(request.withCString { invoke(core, Unmanaged.passUnretained(targetView).toOpaque(), $0) == 0 })

    case "registerVideoTexture":
      guard let remoteId = args["remoteId"] as? String,
            let coreAddr = (args["coreHandleAddress"] as? NSNumber)?.int64Value,
            let setterAddr = (args["videoCallbackSetterAddress"] as? NSNumber)?.int64Value,
            let core = UnsafeMutableRawPointer(bitPattern: Int(coreAddr)),
            let setter = UnsafeMutableRawPointer(bitPattern: Int(setterAddr)) else {
        result(nil)
        return
      }
      let texId = registerTexture(remoteId: remoteId, core: core, setter: setter)
      result(texId)

    case "unregisterVideoTexture":
      if let remoteId = args["remoteId"] as? String {
        unregisterTexture(remoteId: remoteId)
      }
      result(nil)

    case "setCloseToTray":
      if let enabled = args["enabled"] as? Bool {
        (window as? MainFlutterWindow)?.closeToTrayEnabled = enabled
      }
      result(nil)

    case "getSessionWindowFrame":
      result(sessionWindow.map { framePayload(savedNormalFrame ?? preFullscreenFrame ?? $0.frame) })

    case "setSessionWindowFrame":
      guard let win = sessionWindow, savedNormalFrame == nil, preFullscreenFrame == nil,
            !win.styleMask.contains(.fullScreen),
            let x = (args["x"] as? NSNumber)?.doubleValue,
            let y = (args["y"] as? NSNumber)?.doubleValue,
            let width = (args["width"] as? NSNumber)?.doubleValue,
            let height = (args["height"] as? NSNumber)?.doubleValue,
            x.isFinite, y.isFinite, width.isFinite, height.isFinite, width > 0, height > 0 else {
        result(false)
        return
      }
      // Saved origins use global AppKit points, including negative coordinates
      // on external displays. Recover the window if its monitor was unplugged.
      var frame = NSRect(x: x, y: y, width: width, height: height)
      let screen = NSScreen.screens.first { $0.frame.contains(NSPoint(x: frame.midX, y: frame.midY)) }
        ?? win.screen ?? NSScreen.main
      guard let visible = screen?.visibleFrame else { result(false); return }
      frame.size.width = min(visible.width, max(win.minSize.width, width))
      frame.size.height = min(visible.height, max(win.minSize.height, height))
      frame.origin.x = max(visible.minX, min(x, visible.maxX - frame.width))
      frame.origin.y = max(visible.minY, min(y, visible.maxY - frame.height))
      win.setFrame(frame, display: true)
      result(true)

    case "windowDisplayPixels":
      let displayKey = NSDeviceDescriptionKey("NSScreenNumber")
      guard let screen = activeSessionTargetWindow?.screen ?? window?.screen,
            let id = screen.deviceDescription[displayKey] as? NSNumber,
            let mode = CGDisplayCopyDisplayMode(id.uint32Value) else {
        result(nil)
        return
      }
      result(["width": mode.pixelWidth, "height": mode.pixelHeight])

    case "trafficLightCenter":
      let forSession = args["forSessionWindow"] as? Bool ?? false
      let targetWin = forSession
        ? (sessionWindow ?? window ?? NSApp.keyWindow)
        : (window ?? NSApp.keyWindow)
      guard let window = targetWin,
            let close = window.standardWindowButton(.closeButton),
            let content = window.contentView else {
        result(nil)
        return
      }
      let center = close.convert(NSPoint(x: close.bounds.midX, y: close.bounds.midY), to: content)
      result(Double(content.isFlipped ? center.y - content.bounds.minY : content.bounds.maxY - center.y))

    case "openSessionWindow":
      let title = args["title"] as? String ?? "Farlink"
      let width = (args["width"] as? NSNumber)?.doubleValue ?? 1120.0
      let height = (args["height"] as? NSNumber)?.doubleValue ?? 700.0
      let viewId = openSessionWindow(title: title, width: width, height: height)
      result(viewId.map { NSNumber(value: $0) })

    case "closeSessionWindow":
      closeSessionWindow()
      result(nil)

    case "focusSessionWindow":
      focusSessionWindow()
      result(nil)

    case "setSessionFullscreen":
      let enabled = args["enabled"] as? Bool ?? false
      setSessionFullscreen(enabled: enabled)
      result(nil)

    case "startSessionWindowDrag":
      if let win = sessionWindow, let event = NSApp.currentEvent {
        win.performDrag(with: event)
      }
      result(nil)

    case "zoomSessionWindow":
      sessionWindow?.performZoom(nil)
      result(nil)

    case "startMainWindowDrag":
      if let win = window ?? NSApp.keyWindow, let event = NSApp.currentEvent {
        win.performDrag(with: event)
      }
      result(nil)

    case "zoomMainWindow":
      window?.performZoom(nil)
      result(nil)

    case "setMainFullscreen":
      let enabled = args["enabled"] as? Bool ?? false
      if let win = window {
        let isFull = win.styleMask.contains(.fullScreen)
        if isFull != enabled {
          win.toggleFullScreen(nil)
        }
      }
      result(nil)

    case "setSmallWindowMode":
      let enabled = args["enabled"] as? Bool ?? false
      let opacity = (args["opacity"] as? NSNumber)?.doubleValue ?? 1.0
      applySmallWindowMode(enabled: enabled, opacity: CGFloat(opacity))
      result(nil)

    case "fitWindowToRemoteAspect":
      let vw = (args["videoWidth"] as? NSNumber)?.intValue ?? 0
      let vh = (args["videoHeight"] as? NSNumber)?.intValue ?? 0
      let chromeH = (args["topChromeHeight"] as? NSNumber)?.doubleValue ?? 0.0
      let saveRestore = args["saveRestoreFrame"] as? Bool ?? true
      fitWindowToRemoteAspect(
        videoWidth: vw,
        videoHeight: vh,
        topChromeHeight: CGFloat(chromeH),
        saveRestoreFrame: saveRestore
      )
      result(nil)

    case "restorePreSessionWindowFrame":
      restorePreSessionWindowFrame()
      result(nil)

    default:
      result(FlutterMethodNotImplemented)
    }
  }


  private func registerTexture(remoteId: String, core: UnsafeMutableRawPointer,
                               setter: UnsafeMutableRawPointer) -> Int64? {
    texturesLock.lock()
    let existing = textures[remoteId]
    texturesLock.unlock()
    if let existing {
      return existing.textureId
    }
    let tex = FarlinkVideoTexture(registry: textureRegistry)
    let tid = textureRegistry.register(tex)
    guard tid != 0 else { return nil }
    tex.activate(tid)
    texturesLock.lock()
    textures[remoteId] = tex
    texturesLock.unlock()

    let setCb = unsafeBitCast(setter, to: FarlinkSetVideoCallbackC.self)
    let callback: FarlinkVideoFrameCallbackC = { _, cId, w, h, nv12, nv12Size, nativeBuf, _ in
      guard let plugin = FarlinkNativePlugin.sharedForCallback, let cId else { return }
      let id = String(cString: cId)
      plugin.texturesLock.lock()
      let target = plugin.textures[id]
      plugin.texturesLock.unlock()
      guard let target else { return }
      if let nativeBuf {
        target.submitNativePixelBuffer(nativeBuf)
      } else if let nv12 = nv12, nv12Size > 0 {
        target.submitNv12(data: nv12, size: nv12Size, width: Int(w), height: Int(h))
      }
    }
    setCb(core, callback, nil)
    return tid
  }

  private func unregisterTexture(remoteId: String) {
    texturesLock.lock()
    let removed = textures.removeValue(forKey: remoteId)
    texturesLock.unlock()
    guard let tid = removed?.deactivate() else { return }
    textureRegistry.unregisterTexture(tid)
  }

  private func notifyEngineWindowKey(viewIdentifier: Int64, becameKey: Bool) {
    guard let engine = self.engine ?? mainViewController?.engine else { return }
    let selector = NSSelectorFromString(becameKey ? "windowDidBecomeKey:" : "windowDidResignKey:")
    guard engine.responds(to: selector),
          let imp = class_getMethodImplementation(type(of: engine), selector) else {
      return
    }
    let fn = unsafeBitCast(imp, to: FlutterEngineWindowKeyNotifyC.self)
    fn(engine, selector, viewIdentifier)
  }

  private func framePayload(_ frame: NSRect) -> [String: Double] {
    [
      "x": Double(frame.origin.x),
      "y": Double(frame.origin.y),
      "width": Double(frame.size.width),
      "height": Double(frame.size.height),
    ]
  }

  private func installMainWindowObservers() {
    let center = NotificationCenter.default
    mainWindowObservers.append(
      center.addObserver(
        forName: NSApplication.willTerminateNotification,
        object: NSApplication.shared,
        queue: .main
      ) { [weak self] _ in
        self?.closeSessionWindow()
      }
    )
    guard let win = window else { return }
    mainWindowObservers.append(
      center.addObserver(
        forName: NSWindow.didBecomeKeyNotification,
        object: win,
        queue: .main
      ) { [weak self] _ in
        guard let self, let controller = self.mainViewController, controller.attached() else { return }
        self.notifyEngineWindowKey(viewIdentifier: controller.viewIdentifier, becameKey: true)
      }
    )
    mainWindowObservers.append(
      center.addObserver(
        forName: NSWindow.didResignKeyNotification,
        object: win,
        queue: .main
      ) { [weak self] _ in
        guard let self, let controller = self.mainViewController, controller.attached() else { return }
        self.notifyEngineWindowKey(viewIdentifier: controller.viewIdentifier, becameKey: false)
      }
    )
    mainWindowObservers.append(
      center.addObserver(
        forName: NSWindow.willCloseNotification,
        object: win,
        queue: .main
      ) { [weak self] _ in
        self?.closeSessionWindow()
      }
    )
  }

  private func openSessionWindow(title: String, width: Double, height: Double) -> Int64? {
    if let existingWin = sessionWindow, let existingVc = sessionViewController {
      existingWin.title = title
      if existingWin.isMiniaturized {
        existingWin.deminiaturize(nil)
      }
      existingWin.makeKeyAndOrderFront(nil)
      NSApp.activate(ignoringOtherApps: true)
      if existingVc.attached() {
        notifyEngineWindowKey(viewIdentifier: existingVc.viewIdentifier, becameKey: true)
        channel.invokeMethod("onSessionWindowFocusChanged", arguments: ["focused": true])
      }
      return existingVc.viewIdentifier
    }

    guard let engine = self.engine
      ?? mainViewController?.engine
      ?? (window?.contentViewController as? FlutterViewController)?.engine else {
      return nil
    }
    // Single-view engines bind the main controller to implicit view 0 and abort
    // inside -[FlutterEngine addViewController:] if a second controller is attached.
    if let mainVc = mainViewController ?? (window?.contentViewController as? FlutterViewController),
       mainVc.attached(), mainVc.viewIdentifier == 0 {
      return nil
    }

    let vc = FlutterViewController(engine: engine, nibName: nil, bundle: nil)
    let darkBg = NSColor(srgbRed: 0.039, green: 0.043, blue: 0.055, alpha: 1.0)
    vc.backgroundColor = darkBg

    let visible = ((window ?? NSApp.keyWindow)?.screen ?? NSScreen.main)?.visibleFrame
      ?? NSRect(x: 0, y: 0, width: 1440, height: 900)
    let targetW = max(480, min(CGFloat(width), floor(visible.width * 0.85)))
    let targetH = max(320, min(CGFloat(height), floor(visible.height * 0.85)))
    let originX = round(visible.midX - targetW / 2.0)
    let originY = round(visible.midY - targetH / 2.0)
    let initialRect = NSRect(x: originX, y: originY, width: targetW, height: targetH)

    let win = NSWindow(
      contentRect: initialRect,
      styleMask: [.titled, .closable, .miniaturizable, .resizable, .fullSizeContentView],
      backing: .buffered,
      defer: false
    )
    win.isReleasedWhenClosed = false
    win.title = title
    win.titlebarAppearsTransparent = true
    win.titleVisibility = .hidden
    win.isMovableByWindowBackground = false
    win.backgroundColor = darkBg
    win.minSize = NSSize(width: 480, height: 320)
    win.collectionBehavior.insert(.fullScreenPrimary)
    win.delegate = self
    win.contentViewController = vc
    win.setFrame(initialRect, display: true)

    savedNormalFrame = nil
    savedMinSize = nil
    closingSessionProgrammatically = false
    sessionViewController = vc
    sessionWindow = win

    let center = NotificationCenter.default
    sessionWindowObservers = [
      center.addObserver(
        forName: NSWindow.didBecomeKeyNotification,
        object: win,
        queue: .main
      ) { [weak self, weak vc] _ in
        guard let self else { return }
        if let vc, vc.attached() {
          self.notifyEngineWindowKey(viewIdentifier: vc.viewIdentifier, becameKey: true)
        }
        self.channel.invokeMethod("onSessionWindowFocusChanged", arguments: ["focused": true])
      },
      center.addObserver(
        forName: NSWindow.didResignKeyNotification,
        object: win,
        queue: .main
      ) { [weak self, weak vc] _ in
        guard let self else { return }
        if let vc, vc.attached() {
          self.notifyEngineWindowKey(viewIdentifier: vc.viewIdentifier, becameKey: false)
        }
        self.channel.invokeMethod("onSessionWindowFocusChanged", arguments: ["focused": false])
      },
    ]

    win.makeKeyAndOrderFront(nil)
    NSApp.activate(ignoringOtherApps: true)
    if vc.attached() {
      notifyEngineWindowKey(viewIdentifier: vc.viewIdentifier, becameKey: true)
    }
    return vc.viewIdentifier
  }

  private func closeSessionWindow() {
    guard let win = sessionWindow else { return }
    let vc = sessionViewController
    let center = NotificationCenter.default
    for observer in sessionWindowObservers {
      center.removeObserver(observer)
    }
    sessionWindowObservers.removeAll()

    closingSessionProgrammatically = true
    if let vc {
      let disposeSel = NSSelectorFromString("dispose")
      if vc.responds(to: disposeSel) {
        vc.perform(disposeSel)
      } else if vc.attached() {
        let engine = self.engine ?? vc.engine
        let removeSel = NSSelectorFromString("removeViewController:")
        if engine.responds(to: removeSel) {
          engine.perform(removeSel, with: vc)
        }
      }
    }
    win.delegate = nil
    win.contentViewController = nil
    win.orderOut(nil)
    win.close()
    sessionWindow = nil
    sessionViewController = nil
    preFullscreenFrame = nil
    savedNormalFrame = nil
    savedMinSize = nil
    closingSessionProgrammatically = false
    if let mainWin = window, mainWin.isKeyWindow,
       let controller = mainViewController, controller.attached() {
      notifyEngineWindowKey(viewIdentifier: controller.viewIdentifier, becameKey: true)
    }
  }

  private func focusSessionWindow() {
    guard let win = sessionWindow else { return }
    if win.isMiniaturized {
      win.deminiaturize(nil)
    }
    win.makeKeyAndOrderFront(nil)
    NSApp.activate(ignoringOtherApps: true)
    if let vc = sessionViewController, vc.attached() {
      notifyEngineWindowKey(viewIdentifier: vc.viewIdentifier, becameKey: true)
    }
  }

  private func setSessionFullscreen(enabled: Bool) {
    guard let win = sessionWindow else { return }
    let isFull = win.styleMask.contains(.fullScreen)
    if isFull != enabled {
      win.toggleFullScreen(nil)
    }
  }

  func windowShouldClose(_ sender: NSWindow) -> Bool {
    if sender === sessionWindow && !closingSessionProgrammatically {
      DispatchQueue.main.async { [weak self] in
        self?.channel.invokeMethod("onSessionWindowCloseRequested", arguments: nil)
      }
      return false
    }
    return true
  }

  func windowWillEnterFullScreen(_ notification: Notification) {
    if let win = sessionWindow, notification.object as? NSWindow === win {
      preFullscreenFrame = win.frame
    }
  }

  func windowDidEnterFullScreen(_ notification: Notification) {
    if (notification.object as? NSWindow) === sessionWindow {
      channel.invokeMethod("onSessionFullscreenChanged", arguments: ["fullscreen": true])
    }
  }

  func windowDidExitFullScreen(_ notification: Notification) {
    if (notification.object as? NSWindow) === sessionWindow {
      preFullscreenFrame = nil
      channel.invokeMethod("onSessionFullscreenChanged", arguments: ["fullscreen": false])
    }
  }

  private func applySmallWindowMode(enabled: Bool, opacity: CGFloat) {
    guard let win = activeSessionTargetWindow else { return }
    if enabled {
      if savedNormalFrame == nil {
        savedNormalFrame = win.frame
        savedMinSize = win.minSize
        win.minSize = NSSize(width: 440, height: 276)
      }
      win.level = .floating
      win.alphaValue = opacity
      let targetSize = NSSize(width: 440, height: 276)
      if win.frame.width > 520 {
        let origin = NSPoint(
          x: win.frame.maxX - targetSize.width,
          y: win.frame.maxY - targetSize.height
        )
        win.setFrame(NSRect(origin: origin, size: targetSize), display: true, animate: true)
      }
    } else {
      win.level = .normal
      win.alphaValue = 1.0
      if let minimum = savedMinSize {
        win.minSize = minimum
        savedMinSize = nil
      }
      if let restore = savedNormalFrame {
        win.setFrame(restore, display: true, animate: true)
        savedNormalFrame = nil
      }
    }
  }

  private func fitWindowToRemoteAspect(
    videoWidth: Int,
    videoHeight: Int,
    topChromeHeight: CGFloat,
    saveRestoreFrame: Bool
  ) {
    guard videoWidth > 0, videoHeight > 0, let win = activeSessionTargetWindow else { return }
    if win.styleMask.contains(.fullScreen) || win.isZoomed || savedNormalFrame != nil {
      return
    }
    if saveRestoreFrame && sessionWindow == nil && savedPreSessionFrame == nil {
      savedPreSessionFrame = win.frame
      savedPreSessionMinSize = win.minSize
    }
    let visible = (win.screen ?? NSScreen.main)?.visibleFrame
      ?? NSRect(x: 0, y: 0, width: 1440, height: 900)
    let chrome = max(0, topChromeHeight)
    let maxVideoW = max(320, floor(visible.width * 0.90))
    let maxVideoH = max(240, floor(visible.height * 0.90 - chrome))
    let aspect = CGFloat(videoWidth) / CGFloat(videoHeight)
    let backingScale = max(win.backingScaleFactor, 1.0)
    let naturalW = CGFloat(videoWidth) / backingScale

    var targetVideoW = naturalW
    if aspect >= 1.0 {
      targetVideoW = max(targetVideoW, min(780, maxVideoW))
    }
    targetVideoW = min(targetVideoW, maxVideoW)
    var targetVideoH = targetVideoW / aspect
    if targetVideoH > maxVideoH {
      targetVideoH = maxVideoH
      targetVideoW = targetVideoH * aspect
    }

    let finalW = max(320, round(targetVideoW))
    let finalH = max(240, round(finalW / aspect + chrome))
    if win.minSize.width > finalW || win.minSize.height > finalH {
      win.minSize = NSSize(
        width: min(win.minSize.width, finalW),
        height: min(win.minSize.height, finalH)
      )
    }

    let current = win.frame
    var originX = round(current.midX - finalW / 2.0)
    var originY = round(current.midY - finalH / 2.0)
    originX = max(visible.minX, min(originX, visible.maxX - finalW))
    originY = max(visible.minY, min(originY, visible.maxY - finalH))
    win.setFrame(
      NSRect(x: originX, y: originY, width: finalW, height: finalH),
      display: true,
      animate: true
    )
  }

  private func restorePreSessionWindowFrame() {
    guard savedPreSessionFrame != nil || savedPreSessionMinSize != nil else { return }
    guard let win = window ?? NSApp.keyWindow else {
      savedPreSessionFrame = nil
      savedPreSessionMinSize = nil
      return
    }
    if win.styleMask.contains(.fullScreen) {
      savedPreSessionFrame = nil
      savedPreSessionMinSize = nil
      return
    }
    if let minSize = savedPreSessionMinSize {
      win.minSize = minSize
      savedPreSessionMinSize = nil
    }
    if let restore = savedPreSessionFrame {
      win.setFrame(restore, display: true, animate: true)
      savedPreSessionFrame = nil
    }
  }
}
