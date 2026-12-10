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

final class FarlinkNativePlugin: NSObject, FlutterPlugin {
  private let channel: FlutterMethodChannel
  private weak var window: NSWindow?
  private weak var view: NSView?
  private let textureRegistry: FlutterTextureRegistry
  private let texturesLock = NSLock()
  private var textures: [String: FarlinkVideoTexture] = [:]
  private var savedNormalFrame: NSRect?
  private var savedMinSize: NSSize?
  private static var sharedForCallback: FarlinkNativePlugin?

  init(channel: FlutterMethodChannel, view: NSView?, registry: FlutterTextureRegistry) {
    self.channel = channel
    self.view = view
    self.window = view?.window
    self.textureRegistry = registry
    super.init()
    FarlinkNativePlugin.sharedForCallback = self
  }

  static func register(with registrar: FlutterPluginRegistrar) {
    let channel = FlutterMethodChannel(
      name: "cn.farlink.app/native",
      binaryMessenger: registrar.messenger
    )
    let instance = FarlinkNativePlugin(
      channel: channel,
      view: registrar.view,
      registry: registrar.textures
    )
    registrar.addMethodCallDelegate(instance, channel: channel)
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
      guard let view,
            let coreAddr = (args["coreHandleAddress"] as? NSNumber)?.int64Value,
            let commandAddr = (args["commandAddress"] as? NSNumber)?.int64Value,
            let request = args["request"] as? String,
            let core = UnsafeMutableRawPointer(bitPattern: Int(coreAddr)),
            let command = UnsafeMutableRawPointer(bitPattern: Int(commandAddr)) else {
        result(false)
        return
      }
      let invoke = unsafeBitCast(command, to: FarlinkShellDragViewC.self)
      result(request.withCString { invoke(core, Unmanaged.passUnretained(view).toOpaque(), $0) == 0 })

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

    case "windowDisplayPixels":
      let displayKey = NSDeviceDescriptionKey("NSScreenNumber")
      guard let screen = window?.screen,
            let id = screen.deviceDescription[displayKey] as? NSNumber,
            let mode = CGDisplayCopyDisplayMode(id.uint32Value) else {
        result(nil)
        return
      }
      result(["width": mode.pixelWidth, "height": mode.pixelHeight])

    case "trafficLightCenter":
      guard let window = window ?? NSApp.keyWindow,
            let close = window.standardWindowButton(.closeButton),
            let content = window.contentView else {
        result(nil)
        return
      }
      let center = close.convert(NSPoint(x: close.bounds.midX, y: close.bounds.midY), to: content)
      result(Double(content.isFlipped ? center.y - content.bounds.minY : content.bounds.maxY - center.y))

    case "setSmallWindowMode":
      let enabled = args["enabled"] as? Bool ?? false
      let opacity = (args["opacity"] as? NSNumber)?.doubleValue ?? 1.0
      applySmallWindowMode(enabled: enabled, opacity: CGFloat(opacity))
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

  private func applySmallWindowMode(enabled: Bool, opacity: CGFloat) {
    guard let win = window ?? NSApp.keyWindow else { return }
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
}
