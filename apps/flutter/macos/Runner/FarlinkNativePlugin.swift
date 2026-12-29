import AVFoundation
import ApplicationServices
import Carbon.HIToolbox
import Cocoa
import CoreGraphics
import CoreImage
import CoreVideo
import FlutterMacOS
import ImageIO
import Metal
import IOKit.hid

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

/// Pure-black borderless NSPanel rendered directly inside the macOS hardware
/// notch strip of a dedicated native Fullscreen Space. Left/right regions
/// strictly obey NSScreen.auxiliaryTopLeftArea / auxiliaryTopRightArea.
private final class FullscreenNotchBarPanel: NSPanel {
  private let leftStack = NSStackView()
  private let rightStack = NSStackView()
  private let statusDot = NSView()
  private let titleLabel = NSTextField(labelWithString: "")
  private let routeLabel = NSTextField(labelWithString: "")
  private let routePill = NSView()
  private let displaysStack = NSStackView()
  private let badgesStack = NSStackView()
  private let durationLabel = NSTextField(labelWithString: "")
  private var leftLeadingConstraint: NSLayoutConstraint?
  private var leftWidthConstraint: NSLayoutConstraint?
  private var rightTrailingConstraint: NSLayoutConstraint?
  private var rightWidthConstraint: NSLayoutConstraint?
  private var displayButtonIds: [Int] = []
  var onSelectDisplay: ((Int) -> Void)?

  init() {
    super.init(
      contentRect: NSRect(x: 0, y: 0, width: 1200, height: 32),
      styleMask: [.borderless, .nonactivatingPanel],
      backing: .buffered,
      defer: false
    )
    backgroundColor = .black
    isOpaque = true
    hasShadow = false
    ignoresMouseEvents = false
    hidesOnDeactivate = false
    level = NSWindow.Level(rawValue: Int(CGWindowLevelForKey(.mainMenuWindow)) + 1)
    collectionBehavior = [.fullScreenAuxiliary, .stationary, .ignoresCycle]
    isReleasedWhenClosed = false
    buildUI()
  }

  override var canBecomeKey: Bool { false }
  override var canBecomeMain: Bool { false }

  private func buildUI() {
    let root = NSView(frame: contentRect(forFrameRect: frame))
    root.wantsLayer = true
    root.layer?.backgroundColor = NSColor.black.cgColor
    contentView = root

    statusDot.wantsLayer = true
    statusDot.layer?.cornerRadius = 3.5
    statusDot.translatesAutoresizingMaskIntoConstraints = false
    NSLayoutConstraint.activate([
      statusDot.widthAnchor.constraint(equalToConstant: 7),
      statusDot.heightAnchor.constraint(equalToConstant: 7),
    ])

    titleLabel.font = NSFont.systemFont(ofSize: 12, weight: .semibold)
    titleLabel.textColor = NSColor(white: 0.96, alpha: 1.0)
    titleLabel.lineBreakMode = .byTruncatingTail
    titleLabel.setContentCompressionResistancePriority(.defaultLow, for: .horizontal)

    routeLabel.font = NSFont.systemFont(ofSize: 10.5, weight: .medium)
    routeLabel.textColor = NSColor(white: 0.84, alpha: 1.0)
    routeLabel.translatesAutoresizingMaskIntoConstraints = false
    routePill.wantsLayer = true
    routePill.layer?.cornerRadius = 4
    routePill.layer?.backgroundColor = NSColor(white: 1.0, alpha: 0.12).cgColor
    routePill.translatesAutoresizingMaskIntoConstraints = false
    routePill.addSubview(routeLabel)
    NSLayoutConstraint.activate([
      routeLabel.leadingAnchor.constraint(equalTo: routePill.leadingAnchor, constant: 6),
      routeLabel.trailingAnchor.constraint(equalTo: routePill.trailingAnchor, constant: -6),
      routeLabel.topAnchor.constraint(equalTo: routePill.topAnchor, constant: 2),
      routeLabel.bottomAnchor.constraint(equalTo: routePill.bottomAnchor, constant: -2),
    ])

    displaysStack.orientation = .horizontal
    displaysStack.alignment = .centerY
    displaysStack.spacing = 4
    displaysStack.translatesAutoresizingMaskIntoConstraints = false

    leftStack.orientation = .horizontal
    leftStack.alignment = .centerY
    leftStack.spacing = 8
    leftStack.translatesAutoresizingMaskIntoConstraints = false
    leftStack.addArrangedSubview(statusDot)
    leftStack.addArrangedSubview(titleLabel)
    leftStack.addArrangedSubview(routePill)
    leftStack.addArrangedSubview(displaysStack)

    badgesStack.orientation = .horizontal
    badgesStack.alignment = .centerY
    badgesStack.spacing = 6
    badgesStack.translatesAutoresizingMaskIntoConstraints = false

    durationLabel.font = NSFont.monospacedDigitSystemFont(ofSize: 11.5, weight: .medium)
    durationLabel.textColor = NSColor(white: 0.72, alpha: 1.0)
    durationLabel.alignment = .right

    rightStack.orientation = .horizontal
    rightStack.alignment = .centerY
    rightStack.spacing = 8
    rightStack.translatesAutoresizingMaskIntoConstraints = false
    rightStack.addArrangedSubview(badgesStack)
    rightStack.addArrangedSubview(durationLabel)

    root.addSubview(leftStack)
    root.addSubview(rightStack)

    let lLead = leftStack.leadingAnchor.constraint(equalTo: root.leadingAnchor, constant: 14)
    let lWidth = leftStack.widthAnchor.constraint(lessThanOrEqualToConstant: 600)
    let rTrail = rightStack.trailingAnchor.constraint(equalTo: root.trailingAnchor, constant: -14)
    let rWidth = rightStack.widthAnchor.constraint(lessThanOrEqualToConstant: 600)
    leftLeadingConstraint = lLead
    leftWidthConstraint = lWidth
    rightTrailingConstraint = rTrail
    rightWidthConstraint = rWidth

    NSLayoutConstraint.activate([
      lLead,
      lWidth,
      leftStack.centerYAnchor.constraint(equalTo: root.centerYAnchor),
      rTrail,
      rWidth,
      rightStack.centerYAnchor.constraint(equalTo: root.centerYAnchor),
    ])
  }

  func layoutForScreen(_ screen: NSScreen, sessionWindow: NSWindow) {
    let notchH = max(screen.safeAreaInsets.top, screen.frame.maxY - sessionWindow.frame.maxY)
    guard notchH > 0 else { return }
    let barRect = NSRect(
      x: screen.frame.minX,
      y: screen.frame.maxY - notchH,
      width: screen.frame.width,
      height: notchH
    )
    if frame != barRect {
      setFrame(barRect, display: true)
    }
    var leftMaxW = max(120, screen.frame.width * 0.5 - 120)
    var rightMaxW = leftMaxW
    if let leftArea = screen.auxiliaryTopLeftArea, let rightArea = screen.auxiliaryTopRightArea {
      leftMaxW = max(80, leftArea.width - 24)
      rightMaxW = max(80, rightArea.width - 24)
    }
    leftWidthConstraint?.constant = leftMaxW
    rightWidthConstraint?.constant = rightMaxW
  }

  private func makeBadge(text: String, bg: NSColor, fg: NSColor) -> NSView {
    let box = NSView()
    box.wantsLayer = true
    box.layer?.cornerRadius = 4
    box.layer?.backgroundColor = bg.cgColor
    box.translatesAutoresizingMaskIntoConstraints = false
    let label = NSTextField(labelWithString: text)
    label.font = NSFont.systemFont(ofSize: 10.5, weight: .medium)
    label.textColor = fg
    label.translatesAutoresizingMaskIntoConstraints = false
    box.addSubview(label)
    NSLayoutConstraint.activate([
      label.leadingAnchor.constraint(equalTo: box.leadingAnchor, constant: 6),
      label.trailingAnchor.constraint(equalTo: box.trailingAnchor, constant: -6),
      label.topAnchor.constraint(equalTo: box.topAnchor, constant: 2),
      label.bottomAnchor.constraint(equalTo: box.bottomAnchor, constant: -2),
    ])
    return box
  }

  @objc private func handleDisplayPill(_ sender: NSButton) {
    let idx = sender.tag
    if idx >= 0 && idx < displayButtonIds.count {
      onSelectDisplay?(displayButtonIds[idx])
    }
  }

  func update(args: [String: Any]) {
    let title = args["title"] as? String ?? "Farlink"
    let status = args["status"] as? String ?? ""
    let route = args["route"] as? String ?? ""
    let duration = args["duration"] as? String ?? ""
    let watchOnly = args["watchOnly"] as? Bool ?? false
    let privacy = args["privacyBadge"] as? String ?? ""
    let micActive = args["microphoneActive"] as? Bool ?? false
    let activeDisplayId = (args["activeDisplayId"] as? NSNumber)?.intValue ?? 0
    let displays = args["displays"] as? [[String: Any]] ?? []

    titleLabel.stringValue = title
    switch status {
    case "connected":
      statusDot.layer?.backgroundColor = NSColor(srgbRed: 0.06, green: 0.73, blue: 0.51, alpha: 1).cgColor
    case "connecting":
      statusDot.layer?.backgroundColor = NSColor(srgbRed: 0.96, green: 0.62, blue: 0.04, alpha: 1).cgColor
    default:
      statusDot.layer?.backgroundColor = NSColor(srgbRed: 0.94, green: 0.27, blue: 0.27, alpha: 1).cgColor
    }

    routeLabel.stringValue = route
    routePill.isHidden = route.isEmpty
    durationLabel.stringValue = duration
    durationLabel.isHidden = duration.isEmpty

    for v in displaysStack.arrangedSubviews {
      displaysStack.removeArrangedSubview(v)
      v.removeFromSuperview()
    }
    displayButtonIds.removeAll()
    if displays.count > 1 {
      for (idx, item) in displays.prefix(6).enumerated() {
        let id = (item["id"] as? NSNumber)?.intValue ?? idx
        let label = item["label"] as? String ?? "屏\(id + 1)"
        let active = id == activeDisplayId
        displayButtonIds.append(id)
        let btn = NSButton(title: label, target: self, action: #selector(handleDisplayPill(_:)))
        btn.tag = idx
        btn.isBordered = false
        btn.wantsLayer = true
        btn.layer?.cornerRadius = 4
        btn.layer?.backgroundColor = active
          ? NSColor(srgbRed: 0.22, green: 0.55, blue: 0.96, alpha: 0.34).cgColor
          : NSColor(white: 1.0, alpha: 0.10).cgColor
        btn.attributedTitle = NSAttributedString(
          string: "  \(label)  ",
          attributes: [
            .font: NSFont.systemFont(ofSize: 10.5, weight: active ? .semibold : .regular),
            .foregroundColor: active ? NSColor.white : NSColor(white: 0.78, alpha: 1.0),
          ]
        )
        displaysStack.addArrangedSubview(btn)
      }
      displaysStack.isHidden = false
    } else {
      displaysStack.isHidden = true
    }

    for v in badgesStack.arrangedSubviews {
      badgesStack.removeArrangedSubview(v)
      v.removeFromSuperview()
    }
    if watchOnly {
      badgesStack.addArrangedSubview(
        makeBadge(
          text: "观看模式",
          bg: NSColor(srgbRed: 0.96, green: 0.62, blue: 0.04, alpha: 0.24),
          fg: NSColor(srgbRed: 0.99, green: 0.83, blue: 0.42, alpha: 1)
        )
      )
    }
    if !privacy.isEmpty {
      badgesStack.addArrangedSubview(
        makeBadge(
          text: privacy,
          bg: NSColor(srgbRed: 0.22, green: 0.55, blue: 0.96, alpha: 0.26),
          fg: NSColor(srgbRed: 0.70, green: 0.86, blue: 1.0, alpha: 1)
        )
      )
    }
    if micActive {
      badgesStack.addArrangedSubview(
        makeBadge(
          text: "麦克风",
          bg: NSColor(srgbRed: 0.06, green: 0.73, blue: 0.51, alpha: 0.24),
          fg: NSColor(srgbRed: 0.52, green: 0.94, blue: 0.76, alpha: 1)
        )
      )
    }
    badgesStack.isHidden = badgesStack.arrangedSubviews.isEmpty
  }
}

/// The Flutter title row recognizes a drag after the original mouse-down.
/// Retain the event separately for each window.
class FarlinkAuxiliaryWindow: NSWindow {
  private(set) var dragPress: NSEvent?

  override func sendEvent(_ event: NSEvent) {
    switch event.type {
    case .leftMouseDown: dragPress = event
    case .leftMouseUp: dragPress = nil
    default: break
    }
    super.sendEvent(event)
  }

  func beginTitleDrag() {
    guard let press = dragPress, press.window === self,
          NSEvent.pressedMouseButtons & 1 != 0 else { return }
    dragPress = nil
    performDrag(with: press)
  }
}

/// The transparent AppKit title strip can still intercept mouse presses
/// over Flutter. Limit its hit area to the traffic lights. AppKit lays it out
/// again on activation, live resize and when the sharing indicator changes.
private final class FarlinkFileWindow: FarlinkAuxiliaryWindow {
  private static let headerHeight: CGFloat = 52
  private var completedDrag: NSRect?

  override func sendEvent(_ event: NSEvent) {
    // A quick drag can end before the Flutter pan recognizer calls back.
    // Retain the final displacement until the next press. Only a recognized
    // drag of the title (never a button, file or selection) can apply it.
    if event.type == .leftMouseDown {
      completedDrag = nil
    } else if event.type == .leftMouseUp, let press = dragPress,
              press.locationInWindow.y >= frame.height - Self.headerHeight {
      completedDrag = frame.offsetBy(
        dx: event.locationInWindow.x - press.locationInWindow.x,
        dy: event.locationInWindow.y - press.locationInWindow.y
      )
    }
    super.sendEvent(event)
  }

  override func beginTitleDrag() {
    guard !styleMask.contains(.fullScreen) else { return }
    if let target = completedDrag {
      completedDrag = nil
      setFrameOrigin(constrainFrameRect(target, to: screen).origin)
    } else {
      super.beginTitleDrag()
    }
  }

  override func update() {
    super.update()
    alignTrafficLights()
  }

  func alignTrafficLights() {
    guard !styleMask.contains(.fullScreen), let content = contentView,
          let close = standardWindowButton(.closeButton),
          let zoom = standardWindowButton(.zoomButton),
          let strip = close.superview?.superview, let parent = strip.superview,
          strip !== content, !content.isDescendant(of: strip),
          zoom.isDescendant(of: strip), strip.bounds.height <= Self.headerHeight else { return }
    let center = close.convert(NSPoint(x: close.bounds.midX, y: close.bounds.midY), to: nil)
    let dy = content.convert(content.bounds, to: nil).maxY - Self.headerHeight / 2 - center.y
    guard abs(dy) < Self.headerHeight / 2 else { return }
    var target = strip.frame
    target.size.width = zoom.convert(zoom.bounds, to: strip).maxX + 8
    target.origin.y += parent.isFlipped ? -dy : dy
    if target != strip.frame { strip.frame = target }
  }
}

/// Only control sessions may switch to borderless notch-spanning fullscreen.
final class FarlinkSessionWindow: FarlinkAuxiliaryWindow {
  var onToggleFullScreenOverride: (() -> Bool)?
  override var canBecomeKey: Bool { true }
  override var canBecomeMain: Bool { true }

  override func toggleFullScreen(_ sender: Any?) {
    if onToggleFullScreenOverride?() == true { return }
    super.toggleFullScreen(sender)
  }
}

// Decode the transport's BT.2020 NCL / ST 2084 explicitly. In particular,
// xf44 is full-range, MSB-aligned, and cannot be handed to an SDR texture.
private final class FarlinkPQRenderer {
  private static let shader = """
    #include <metal_stdlib>
    using namespace metal;
    struct Vertex { float4 pos [[position]]; float2 uv; };
    vertex Vertex fullScreen(uint id [[vertex_id]]) {
      float2 uv = float2((id << 1) & 2, id & 2);
      return {float4(uv * float2(2,-2) + float2(-1,1), 0, 1), uv};
    }
    fragment half4 decodePQ(Vertex v [[stage_in]], texture2d<float> y [[texture(0)]],
                            texture2d<float> uv [[texture(1)]], constant float2 &params [[buffer(0)]]) {
      constexpr sampler filter(coord::normalized, address::clamp_to_edge, filter::linear);
      float3 code = float3(y.sample(filter, v.uv).r, uv.sample(filter, v.uv).rg) * (65535.0 / 64.0);
      float luma = params.x > 0 ? code.x / 1023.0 : (code.x - 64.0) / 876.0;
      float2 c = (code.yz - 512.0) / (params.x > 0 ? 1023.0 : 896.0);
      float3 pq = luma + float3(1.4746*c.y, -0.164553*c.x - 0.571353*c.y, 1.8814*c.x);
      float3 p = pow(saturate(pq), float3(1.0 / 78.84375));
      float3 wide = pow(max(p - 0.8359375, 0.0) / (18.8515625 - 18.6875*p),
                        float3(1.0 / 0.1593017578125)) * (10000.0 / 203.0);
      float3 rgb = float3(dot(wide, float3(1.660491,-0.587641,-0.072850)),
                          dot(wide, float3(-0.124550,1.132899,-0.008349)),
                          dot(wide, float3(-0.018151,-0.100579,1.118730)));
      // Stay linear through diffuse tones. Compress only highlights, with
      // one multiplier per pixel to preserve hue as EDR headroom changes.
      float peak = max(max(rgb.r, rgb.g), rgb.b);
      float knee = 0.75 * params.y;
      if (peak > knee) {
        float over = peak - knee;
        rgb *= (knee + over / (1.0 + over / (params.y - knee))) / peak;
      }
      return half4(half3(rgb), 1);
    }
    """
  private let queue: MTLCommandQueue
  private let hdr: MTLRenderPipelineState
  private let cache: CVMetalTextureCache

  init?() {
    guard let gpu = MTLCreateSystemDefaultDevice(), let queue = gpu.makeCommandQueue(),
          let library = try? gpu.makeLibrary(source: Self.shader, options: nil) else { return nil }
    var textures: CVMetalTextureCache?
    guard CVMetalTextureCacheCreate(nil, nil, gpu, nil, &textures) == kCVReturnSuccess, let textures else { return nil }
    let desc = MTLRenderPipelineDescriptor()
    desc.vertexFunction = library.makeFunction(name: "fullScreen")
    desc.fragmentFunction = library.makeFunction(name: "decodePQ")
    desc.colorAttachments[0].pixelFormat = .rgba16Float
    guard let linear = try? gpu.makeRenderPipelineState(descriptor: desc) else { return nil }
    self.queue = queue
    cache = textures
    hdr = linear
  }

  private func plane(_ image: CVPixelBuffer, _ index: Int, _ format: MTLPixelFormat) -> CVMetalTexture? {
    var ref: CVMetalTexture?
    let planar = CVPixelBufferIsPlanar(image)
    let width = planar ? CVPixelBufferGetWidthOfPlane(image, index) : CVPixelBufferGetWidth(image)
    let height = planar ? CVPixelBufferGetHeightOfPlane(image, index) : CVPixelBufferGetHeight(image)
    CVMetalTextureCacheCreateTextureFromImage(nil, cache, image, nil, format, width, height, index, &ref)
    return ref
  }

  func draw(_ image: CVPixelBuffer, drawable: CAMetalDrawable, headroom: Float,
            finished: @escaping (Bool) -> Void) {
    guard let yRef = plane(image, 0, .r16Unorm), let uvRef = plane(image, 1, .rg16Unorm),
          let y = CVMetalTextureGetTexture(yRef), let uv = CVMetalTextureGetTexture(uvRef),
          let buffer = queue.makeCommandBuffer() else { finished(false); return }
    let pass = MTLRenderPassDescriptor()
    pass.colorAttachments[0].texture = drawable.texture
    pass.colorAttachments[0].loadAction = .dontCare
    pass.colorAttachments[0].storeAction = .store
    guard let encoder = buffer.makeRenderCommandEncoder(descriptor: pass) else { finished(false); return }
    let format = CVPixelBufferGetPixelFormatType(image)
    let full = format == kCVPixelFormatType_444YpCbCr10BiPlanarFullRange ||
               format == kCVPixelFormatType_420YpCbCr10BiPlanarFullRange
    var params = SIMD2<Float>(full ? 1 : 0, max(1, headroom))
    encoder.setRenderPipelineState(hdr)
    encoder.setFragmentTexture(y, index: 0)
    encoder.setFragmentTexture(uv, index: 1)
    encoder.setFragmentBytes(&params, length: MemoryLayout<SIMD2<Float>>.size, index: 0)
    encoder.drawPrimitives(type: .triangle, vertexStart: 0, vertexCount: 3)
    encoder.endEncoding()
    buffer.present(drawable)
    buffer.addCompletedHandler { command in
      withExtendedLifetime((image, yRef, uvRef)) { finished(command.status == .completed) }
    }
    buffer.commit()
  }
}

// Flutter owns the view's placement and z-order, including in auxiliary
// windows. Clipping, zoom, annotations and the stats HUD stay in one scene.
private final class FarlinkHdrView: NSView {
  let id: Int64
  let output = CAMetalLayer()
  private weak var texture: FarlinkVideoTexture?

  init(id: Int64, texture: FarlinkVideoTexture?) {
    self.id = id
    self.texture = texture
    super.init(frame: .zero)
    output.device = MTLCreateSystemDefaultDevice()
    output.pixelFormat = .rgba16Float
    output.colorspace = CGColorSpace(name: CGColorSpace.extendedLinearSRGB)
    output.wantsExtendedDynamicRangeContent = true
    layer = output
    wantsLayer = true
  }

  required init?(coder: NSCoder) { return nil }
  override func hitTest(_ point: NSPoint) -> NSView? { nil }

  override func viewDidMoveToWindow() {
    super.viewDidMoveToWindow()
    if window == nil { texture?.detachHdr(self) }
    else { texture?.attachHdr(self) }
  }

  override func layout() {
    super.layout()
    _ = texture?.syncHdr(viewID: id)
  }

  override func viewDidChangeBackingProperties() {
    super.viewDidChangeBackingProperties()
    _ = texture?.syncHdr(viewID: id)
  }
}

private extension FarlinkFrameLayout {
  init(_ image: CVPixelBuffer) {
    self.init(width: CVPixelBufferGetWidth(image), height: CVPixelBufferGetHeight(image),
              format: CVPixelBufferGetPixelFormatType(image))
  }
}

final class FarlinkVideoTexture: NSObject, FlutterTexture {
  private let mailbox = FarlinkTextureMailbox<CVPixelBuffer>()
  private let hdrLock = NSLock()
  private let hdrQueue = DispatchQueue(label: "cn.farlink.video.pq", qos: .userInteractive)
  private var hdrFrames = FarlinkFramePacer<CVPixelBuffer>()
  private var hdrScheduled = false
  private var hdrLayer: CAMetalLayer?
  private weak var hdrView: FarlinkHdrView?
  private var hdrHeadroom: Float = 1
  private var hdrStatus = 0
  private var hdrFailures = 0
  private lazy var renderer = FarlinkPQRenderer()
  private let hdrSlots = DispatchSemaphore(value: 2)

  fileprivate func attachHdr(_ view: FarlinkHdrView) {
    hdrView = view
    // The view is created on the HDR request, often several frames before
    // negotiation completes. Compile on the serial render queue during it.
    hdrQueue.async { [weak self] in _ = self?.renderer }
    _ = syncHdr(viewID: view.id)
  }

  fileprivate func detachHdr(_ view: FarlinkHdrView) {
    guard hdrView === view else { return }
    hdrView = nil
    hdrLock.lock()
    hdrLayer = nil
    hdrFrames.discardPending()
    hdrStatus = 0
    hdrLock.unlock()
  }

  // Main thread only. Platform-view creation precedes attachment and layout.
  // Never acknowledge an old view while its replacement is mounting.
  func syncHdr(viewID: Int64) -> Int {
    guard let view = hdrView, view.id == viewID, let window = view.window,
          let screen = window.screen, !view.bounds.isEmpty else { return 0 }
    let layer = view.output
    guard layer.device != nil, screen.maximumPotentialExtendedDynamicRangeColorComponentValue > 1 else {
      return -1
    }
    let size = view.convertToBacking(view.bounds).integral.size
    let resized = layer.drawableSize != size
    if resized { layer.drawableSize = size }
    let headroom = Float(screen.maximumExtendedDynamicRangeColorComponentValue)
    hdrLock.lock()
    defer { hdrLock.unlock() }
    let replaced = hdrLayer !== layer
    if replaced {
      hdrLayer = layer
      hdrStatus = 0
      hdrFailures = 0
    }
    // A static desktop may have submitted its only PQ frame before AppKit
    // attached, or before EDR headroom became available.
    let redraw = replaced || resized || headroom != hdrHeadroom || hdrStatus == 0
    hdrHeadroom = headroom
    if redraw { hdrFrames.redrawIfIdle() }
    scheduleHdr()
    return hdrStatus
  }

  private func submitHdr(_ image: CVPixelBuffer) {
    hdrLock.lock()
    if hdrFrames.latest == nil { mailbox.clearPending() }
    hdrFrames.push(image, layout: FarlinkFrameLayout(image), at: ProcessInfo.processInfo.systemUptime)
    scheduleHdr()
    hdrLock.unlock()
  }

  // Called under hdrLock. Coalesce queued frames, never wait for a drawable
  // or compile shaders on the decode or Flutter platform thread.
  private func scheduleHdr() {
    guard !hdrScheduled, hdrLayer != nil, hdrFrames.hasPending else { return }
    hdrScheduled = true
    hdrQueue.async { [weak self] in self?.displayHdr() }
  }

  private func displayHdr() {
    hdrSlots.wait()
    hdrLock.lock()
    let layer = hdrLayer
    hdrLock.unlock()
    // Select the picture after Metal backpressure and shader compilation.
    // Neither wait holds hdrLock or pins an increasingly stale picture.
    let renderer = self.renderer
    let drawable = layer?.nextDrawable()
    hdrLock.lock()
    hdrScheduled = false
    guard let layer, hdrLayer === layer, hdrFrames.hasPending else {
      scheduleHdr()
      hdrLock.unlock()
      hdrSlots.signal()
      return
    }
    guard let renderer, let drawable,
          let image = hdrFrames.pull(at: ProcessInfo.processInfo.systemUptime) else {
      // Do not count an unavailable drawable as a rendered picture. Leave
      // its latest image available for the next submission or layout probe.
      hdrFailures += 1
      if renderer == nil || hdrFailures >= 3 { hdrStatus = -1 }
      hdrLock.unlock()
      hdrSlots.signal()
      return
    }
    let headroom = hdrHeadroom
    scheduleHdr()
    hdrLock.unlock()
    let finished: (Bool) -> Void = { [self] success in
      hdrLock.lock()
      // A completed present on the currently attached layer is authoritative;
      // composited drawables need not provide a presentation timestamp.
      if hdrLayer === layer {
        hdrFailures = success ? 0 : hdrFailures + 1
        if success { hdrStatus = 1 }
        else if hdrFailures >= 3 { hdrStatus = -1 }
      }
      hdrLock.unlock()
      hdrSlots.signal()
    }
    renderer.draw(image, drawable: drawable, headroom: headroom, finished: finished)
  }

  private weak var registry: FlutterTextureRegistry?

  var textureId: Int64? { mailbox.registeredID }

  func pullStats() -> [String: Any]? {
    let now = ProcessInfo.processInfo.systemUptime
    hdrLock.lock()
    defer { hdrLock.unlock() }
    return hdrFrames.latest == nil ? mailbox.sample(at: now) : hdrFrames.sample(at: now)
  }

  init(registry: FlutterTextureRegistry) {
    self.registry = registry
    super.init()
  }

  func submitNativePixelBuffer(_ rawPtr: UnsafeMutableRawPointer) {
    let pixelBuffer = Unmanaged<CVPixelBuffer>.fromOpaque(rawPtr).takeUnretainedValue()
    switch CVPixelBufferGetPixelFormatType(pixelBuffer) {
    case kCVPixelFormatType_444YpCbCr10BiPlanarFullRange, kCVPixelFormatType_444YpCbCr10BiPlanarVideoRange,
         kCVPixelFormatType_420YpCbCr10BiPlanarFullRange, kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange:
      submitHdr(pixelBuffer)
    default:
      publish(pixelBuffer)
    }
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
    if let hdrView { detachHdr(hdrView) }
    hdrLock.lock()
    hdrFrames = FarlinkFramePacer()
    hdrLock.unlock()
    return mailbox.deactivate()
  }

  func releaseRetired() {
    mailbox.releaseRetired()
  }

  private func publish(_ buffer: CVPixelBuffer) {
    hdrLock.lock()
    if hdrFrames.latest != nil { hdrFrames = FarlinkFramePacer() }
    hdrLock.unlock()
    if mailbox.publish(buffer, layout: FarlinkFrameLayout(buffer)) { notifyVideoFrame() }
  }

  private func notifyVideoFrame() {
    FarlinkPlatformRunLoop.perform { [weak self] in
      guard let self, let tid = self.mailbox.takeQueuedWake() else { return }
      self.registry?.textureFrameAvailable(tid)
    }
  }

  func copyPixelBuffer() -> Unmanaged<CVPixelBuffer>? {
    let frame = mailbox.consume()
    if frame.wake { notifyVideoFrame() }
    guard let buffer = frame.image else { return nil }
    return Unmanaged.passRetained(buffer)
  }

  private static let captureContext = CIContext(options: [
    .cacheIntermediates: false, .priorityRequestLow: true,
  ])

  // Read the decoder's latest buffer without consuming a queued picture.
  // The SDR mailbox may still contain an older image during HDR playback.
  fileprivate func captureJPEG(textureId: Int64, maxWidth: Int, maxHeight: Int)
    -> (bytes: Data, width: Int, height: Int)? {
    guard mailbox.registeredID == textureId else { return nil }
    hdrLock.lock()
    let hdr = hdrFrames.latest
    let frame = hdr ?? mailbox.snapshot()
    hdrLock.unlock()
    guard let frame else { return nil }

    let w = CVPixelBufferGetWidth(frame), h = CVPixelBufferGetHeight(frame)
    guard w > 0, h > 0, let sRGB = CGColorSpace(name: CGColorSpace.sRGB) else { return nil }
    let scale = min(1, Double(maxWidth) / Double(w), Double(maxHeight) / Double(h))
    let width = max(1, Int((Double(w) * scale).rounded()))
    let height = max(1, Int((Double(h) * scale).rounded()))

    var options: [CIImageOption: Any] = [:]
    if hdr != nil {
      guard let pq = CGColorSpace(name: CGColorSpace.itur_2100_PQ) else { return nil }
      options = [.colorSpace: pq, .toneMapHDRtoSDR: true]
    }
    let image = CIImage(cvPixelBuffer: frame, options: options)
    let transform = CGAffineTransform(scaleX: CGFloat(width) / CGFloat(w),
                                      y: CGFloat(height) / CGFloat(h))
    let scaled = image.transformed(by: transform, highQualityDownsample: true)
      .cropped(to: CGRect(x: 0, y: 0, width: width, height: height))
    let quality = CIImageRepresentationOption(rawValue: kCGImageDestinationLossyCompressionQuality as String)
    guard let bytes = Self.captureContext.jpegRepresentation(
      of: scaled, colorSpace: sRGB, options: [quality: 0.9]
    ), !bytes.isEmpty else { return nil }
    return (bytes, width, height)
  }
}

// Track the physical pad, not the on-screen pointer. AppKit may also deliver
// scroll/magnify and emulated mouse events for the same set of touches.
private final class RemoteTrackpad {
  private weak var target: NSView?
  private var originalTypes: NSTouch.TouchTypeMask = []
  private var monitor: Any?
  private var token = 0
  private var slots: [NSObject: Int] = [:]
  private var start: [[Int]] = []
  private var sent = false
  private var clicked = false
  private var tapCount = 0
  private var tapFrame: [[Int]] = []
  private var origin: [Int: CGPoint] = [:]
  private var began = 0.0
  private var pendingTap: DispatchWorkItem?
  private var recentTwo = -1.0
  private var contacts = false
  private var secondaryPress = false
  private var consumesPan = false
  private var keepAlive: Timer?
  private var lastFrame: [[Int]] = []
  private let channel: FlutterMethodChannel

  init(_ channel: FlutterMethodChannel) { self.channel = channel }

  func configure(_ view: NSView?, token: Int, contacts: Bool) -> Bool {
    stop()
    guard token > 0, let view, view.window != nil else { return false }
    target = view
    self.token = token
    self.contacts = contacts
    originalTypes = view.allowedTouchTypes
    view.allowedTouchTypes.insert(.indirect)
    monitor = NSEvent.addLocalMonitorForEvents(matching: [
      .gesture, .scrollWheel, .magnify, .rotate, .swipe,
      .leftMouseDown, .leftMouseUp, .leftMouseDragged, .rightMouseDown, .otherMouseDown,
    ]) { [weak self] event in
      guard let self, let window = self.target?.window, window === event.window,
            window.isKeyWindow, NSApp.isActive else { return event }
      return self.process(event)
    }
    return monitor != nil
  }

  func stop() {
    pendingTap?.cancel()
    pendingTap = nil
    if let monitor { NSEvent.removeMonitor(monitor) }
    monitor = nil
    target?.allowedTouchTypes = originalTypes
    target = nil
    reset()
    recentTwo = -1
    secondaryPress = false
    consumesPan = false
    token = 0
  }

  private func reset() {
    keepAlive?.invalidate()
    keepAlive = nil
    sent = false
    start = []
    slots.removeAll()
    origin.removeAll()
    tapCount = 0
    tapFrame = []
    clicked = false
  }

  private func send(_ phase: Int, _ points: [[Int]] = []) {
    if phase == 0 || phase == 1 {
      lastFrame = points
      if keepAlive == nil {
        keepAlive = Timer.scheduledTimer(withTimeInterval: 0.35, repeats: true) { [weak self] _ in
          guard let self, self.sent, self.target?.window?.isKeyWindow == true,
                NSApp.isActive else { return }
          self.send(1, self.lastFrame)
        }
      }
    } else if phase == 2 || phase == 3 {
      keepAlive?.invalidate()
      keepAlive = nil
    }
    channel.invokeMethod("onTrackpadFrame", arguments: [
      "token": token, "phase": phase, "points": points,
    ])
  }

  private func process(_ event: NSEvent) -> NSEvent? {
    switch event.type {
    case .gesture:
      observe(event)
    case .leftMouseDown, .rightMouseDown, .otherMouseDown:
      // AppKit's tap-to-click and physical clicks take priority. When the
      // system secondary click is disabled, remap a two-finger primary press.
      pendingTap?.cancel()
      pendingTap = nil
      clicked = true
      if sent { send(3); sent = false; tapCount = -1 }
      secondaryPress = event.type == .leftMouseDown && (slots.count == 2 ||
          (slots.isEmpty && event.timestamp - recentTwo < 0.075))
      recentTwo = -1
      if secondaryPress { return secondaryEvent(event, type: .rightMouseDown) }
    case .leftMouseDragged:
      if secondaryPress { return secondaryEvent(event, type: .rightMouseDragged) }
    case .leftMouseUp:
      if secondaryPress {
        secondaryPress = false
        return secondaryEvent(event, type: .rightMouseUp)
      }
    case .scrollWheel, .magnify, .rotate, .swipe:
      guard contacts else { return event }
      if event.type == .scrollWheel && !event.hasPreciseScrollingDeltas { return event }
      if event.type == .scrollWheel && !event.momentumPhase.isEmpty {
        if consumesPan { return nil }
      } else if slots.count >= 2 || sent {
        consumesPan = true
        return nil
      } else if event.phase.contains(.began) || event.phase.isEmpty {
        consumesPan = false
      } else if consumesPan { return nil }
    default: break
    }
    return event
  }

  // Replace only this window's event before Flutter sees it, including the
  // matching drag and release. No global tap or asynchronous button latch.
  private func secondaryEvent(_ event: NSEvent, type: NSEvent.EventType) -> NSEvent {
    NSEvent.mouseEvent(with: type, location: event.locationInWindow,
                       modifierFlags: event.modifierFlags, timestamp: event.timestamp,
                       windowNumber: event.windowNumber, context: nil,
                       eventNumber: event.eventNumber, clickCount: event.clickCount,
                       pressure: event.pressure) ?? event
  }

  private func observe(_ event: NSEvent) {
    let touches = event.touches(matching: .any, in: nil).filter { $0.type == .indirect }
    guard !touches.isEmpty else { return }
    if touches.contains(where: { $0.phase == .cancelled }) {
      if sent { send(3) }
      reset()
      return
    }
    let active = touches.filter { !$0.isResting && $0.phase != .ended }
    if slots.isEmpty && !active.isEmpty {
      began = event.timestamp
      recentTwo = -1
      clicked = NSEvent.pressedMouseButtons != 0
      consumesPan = false
    }
    let previousCount = slots.count
    let ids = Set(active.compactMap { $0.identity as? NSObject })
    slots = slots.filter { ids.contains($0.key) }
    var frame: [[Int]] = []
    for touch in active {
      guard let id = touch.identity as? NSObject else { continue }
      guard let slot = slots[id] ?? (0..<5).first(where: { !slots.values.contains($0) }) else { continue }
      let p = touch.normalizedPosition
      guard p.x.isFinite && p.y.isFinite else { continue }
      if slots[id] == nil { origin[slot] = p }
      slots[id] = slot
      let from = origin[slot] ?? p
      if hypot((from.x-p.x)*130, (from.y-p.y)*80) > 1.4 { tapCount = -1 }
      frame.append([slot, Int(min(12999, max(0, p.x*13000))), Int(min(7999, max(0, (1-p.y)*8000)))])
    }
    frame.sort { $0[0] < $1[0] }
    if tapCount >= 0 && frame.count > tapCount {
      tapCount = frame.count
      tapFrame = frame
    }
    if frame.count < 2 {
      if sent { send(2); sent = false; tapCount = -1 }
      start = []
      if frame.isEmpty {
        if !clicked && tapCount > 0 && (tapCount <= 2 || contacts) && event.timestamp - began <= 0.23 {
          if tapCount == 2 { recentTwo = event.timestamp }
          // If macOS tap-to-click is off, synthesize the missing tap. A
          // matching system click arriving on the next run-loop cancels it.
          let phase = tapCount > 2 ? 4 : (tapCount == 2 ? 6 : 5)
          let points = tapCount > 2 ? tapFrame : []
          let tapToken = token
          let work = DispatchWorkItem { [weak self] in
            guard let self, self.token == tapToken, self.target?.window?.isKeyWindow == true,
                  NSApp.isActive else { return }
            self.send(phase, points)
          }
          pendingTap = work
          DispatchQueue.main.asyncAfter(deadline: .now() + 0.065, execute: work)
        }
        reset()
      }
      return
    }
    guard contacts, !clicked, NSEvent.pressedMouseButtons == 0 else { return }
    consumesPan = true
    if !sent {
      if previousCount != frame.count || start.map({$0[0]}) != frame.map({$0[0]}) {
        start = frame
        return
      }
      // Withhold stationary contacts so that a right click cannot also be
      // interpreted as a tap on the Windows 10 precision HID device.
      guard zip(start, frame).contains(where: { a,b in
        max(abs(a[1]-b[1]), abs(a[2]-b[2])) >= 100
      }) else { return }
      sent = true
      send(0, start)
    }
    send(1, frame)
  }
}

// MARK: - FarlinkNativePlugin

// The effect is a backdrop only. Flutter owns focus, semantics and hit testing.
private final class FarlinkGlassBackdrop: NSView {
  override func hitTest(_ point: NSPoint) -> NSView? { nil }

  init(radius: CGFloat, dark: Bool) {
    super.init(frame: .zero)
    appearance = NSAppearance(named: dark ? .darkAqua : .aqua)
    #if compiler(>=6.2)
    if #available(macOS 26.0, *) {
      let glass = NSGlassEffectView(frame: bounds)
      glass.cornerRadius = radius
      glass.style = .regular
      glass.autoresizingMask = [.width, .height]
      addSubview(glass)
    }
    #endif
  }

  required init?(coder: NSCoder) { nil }
}

private final class FarlinkGlassFactory: NSObject, FlutterPlatformViewFactory {
  static var supported: Bool {
    #if compiler(>=6.2)
    if #available(macOS 26.0, *) { return true }
    #endif
    return false
  }

  func createArgsCodec() -> (FlutterMessageCodec & NSObjectProtocol)? {
    FlutterStandardMessageCodec.sharedInstance()
  }

  func create(withViewIdentifier id: Int64, arguments args: Any?) -> NSView {
    let params = args as? [String: Any]
    return FarlinkGlassBackdrop(
      radius: CGFloat((params?["radius"] as? NSNumber)?.doubleValue ?? 12),
      dark: params?["dark"] as? Bool ?? false)
  }
}

// Let AppKit own the entire popup, including its shadow, hover highlight,
// keyboard tracking and edge positioning. Embedding a glass NSView inside a
// clipped Flutter popover loses part of the material around its edges.
private final class DeviceActionMenu: NSObject {
  private var selection: String?

  // NSMenu overrides SF Symbol point sizes. A template keeps the larger
  // glyph in the existing 14 pt column and still follows AppKit highlighting.
  private static func icon(_ symbol: String) -> NSImage? {
    guard let glyph = NSImage(systemSymbolName: symbol, accessibilityDescription: nil) else {
      return nil
    }
    let style = NSImage.SymbolConfiguration(pointSize: 13, weight: .regular)
    let icon = glyph.withSymbolConfiguration(style) ?? glyph
    let image = NSImage(size: NSSize(width: 14, height: 14), flipped: false) { rect in
      let origin = NSPoint(x: rect.midX - icon.size.width / 2, y: rect.midY - icon.size.height / 2)
      icon.draw(at: origin, from: .zero, operation: .sourceOver, fraction: 1)
      return true
    }
    image.isTemplate = true
    return image
  }

  @objc private func choose(_ item: NSMenuItem) {
    selection = item.representedObject as? String
  }

  func present(in view: NSView, x: CGFloat, y: CGFloat, dark: Bool,
               items: [[String: String]]) -> String? {
    let menu = NSMenu()
    menu.appearance = NSAppearance(named: dark ? .darkAqua : .aqua)
    menu.minimumWidth = 140
    menu.autoenablesItems = false
    // macOS 27 can hide item.image by default. Release builds use the 26.x
    // SDK, so look up the public setter on the running OS in both builds.
    let visibilitySetter = NSSelectorFromString("setPreferredImageVisibility:")
    for entry in items {
      guard let id = entry["id"], let label = entry["label"],
            let symbol = entry["symbol"] else { continue }
      if id == "delete" { menu.addItem(.separator()) }
      let item = menu.addItem(withTitle: label, action: #selector(choose(_:)), keyEquivalent: "")
      item.target = self
      item.representedObject = id
      item.image = Self.icon(symbol)
      if #available(macOS 27.0, *), item.responds(to: visibilitySetter) {
        // NSMenuItemImageVisibilityVisible = 1 in the macOS 27 SDK.
        item.setValue(1, forKey: "preferredImageVisibility")
      }
    }
    // AppKit includes a five-point inset in its popup positioning rect.
    // Leave the visible top edge flush with the bottom of the tap target.
    let edge = y + 5
    let point = NSPoint(x: view.bounds.minX + x - menu.size.width / 2,
                        y: view.isFlipped ? view.bounds.minY + edge : view.bounds.maxY - edge)
    return menu.popUp(positioning: nil, at: point, in: view) ? selection : nil
  }
}

final class FarlinkNativePlugin: NSObject, FlutterPlugin, NSWindowDelegate, FlutterPlatformViewFactory {
  private let channel: FlutterMethodChannel
  private weak var window: NSWindow?
  private weak var view: NSView?
  private weak var engine: FlutterEngine?
  private weak var mainViewController: FlutterViewController?
  private let textureRegistry: FlutterTextureRegistry
  private let texturesLock = NSLock()
  private var textures: [String: FarlinkVideoTexture] = [:]
  private let captureQueue = DispatchQueue(label: "cn.farlink.video.capture", qos: .utility)
  private var sessionWindow: NSWindow?
  private static let confirmationID = NSUserInterfaceItemIdentifier("Farlink.DeviceConfirmation")
  private var controlMenus: SessionControlMenus?
  private var resizeStart: NSSize?
  private var resizeFromHeight: Bool?
  private var resizeAspect: CGFloat = 0
  private var resizeChrome: CGFloat = 0
  private var lockWindowAspect = false
  private var sessionViewController: FlutterViewController?
  private var aboutWindow: NSWindow?
  private var fileTransferWindow: FarlinkAuxiliaryWindow?
  private var sessionDrag: (core: UnsafeMutableRawPointer, invoke: FarlinkShellDragViewC)?
  private var savedNormalFrame: NSRect?
  private var savedMinSize: NSSize?
  private var savedPreSessionFrame: NSRect?
  private var savedPreSessionMinSize: NSSize?
  private var mainWindowObservers: [NSObjectProtocol] = []
  private var preFullscreenFrame: NSRect?
  private var preFullscreenStyleMask: NSWindow.StyleMask?
  private var notchFullscreenActive = false
  private var notchBarPanel: FullscreenNotchBarPanel?
  private var spaceObserver: NSObjectProtocol?
  private var lastNotchBarArgs: [String: Any]?
  // True when the session window was opened at (or moved to) a user-saved
  // frame; auto aspect fitting must not recenter or overwrite it.
  private var userFrameRestored = false
  private var captureSystemKeys = false
  private var captureOptionTab = true
  private var captureFunctionKeys = true
  private var systemKeyTap: CFMachPort?
  private var systemKeySource: CFRunLoopSource?
  private var capsLockHidManager: IOHIDManager?
  private var capsLockHidDown = false
  private var interceptedKeys: [Int: Int] = [:]
  private var pointerLocked = false
  private var cursorHiddenForLock = false
  private lazy var trackpad = RemoteTrackpad(channel)
  private var pointerLockMonitor: Any?
  private var pointerWarp: (time: TimeInterval, dx: Double, dy: Double)?
  private var savedMouseCoalescing: Bool?
  private var pointerEscapeMonitor: Any?
  private var pointerLockObservers: [NSObjectProtocol] = []
  private var remoteCursor: NSCursor?
  private var remoteCursorObserver: CFRunLoopObserver?
  private var cachedCursor: (sequence: Int64, cursor: NSCursor)?
  private static let invisibleCursor = NSCursor(
    image: NSImage(size: NSSize(width: 1, height: 1)), hotSpot: .zero
  )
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
    spaceObserver = NSWorkspace.shared.notificationCenter.addObserver(
      forName: NSWorkspace.activeSpaceDidChangeNotification,
      object: nil,
      queue: .main
    ) { [weak self] _ in
      self?.syncNotchBarVisibility()
    }
  }

  deinit {
    trackpad.stop()
    stopSystemKeyTap()
    clearRemoteCursor()
    unlockPointer()
    hideNotchBar()
    removeWindowObservers()
  }

  private func removeWindowObservers() {
    if let obs = spaceObserver {
      NSWorkspace.shared.notificationCenter.removeObserver(obs)
      spaceObserver = nil
    }
    let center = NotificationCenter.default
    for observer in mainWindowObservers {
      center.removeObserver(observer)
    }
    mainWindowObservers.removeAll()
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
    instance.controlMenus = SessionControlMenus(messenger: registrar.messenger) { [weak instance] id in
      guard let instance else { return nil }
      let controller = instance.sessionViewController ?? instance.mainViewController
      guard let controller, controller.attached(), controller.viewIdentifier == id else { return nil }
      return controller.view
    }
    registrar.addMethodCallDelegate(instance, channel: channel)
    registrar.register(instance, withId: "cn.farlink.app/hdr")
    ConnectionHistoryWindow.register(with: registrar.messenger)
    registrar.register(HomeToolbarFactory(registrar.messenger), withId: HomeToolbarFactory.viewType)
    registrar.register(FarlinkGlassFactory(), withId: "cn.farlink.app/glass")
    return instance
  }

  private func videoTexture(_ id: Int64) -> FarlinkVideoTexture? {
    texturesLock.lock()
    defer { texturesLock.unlock() }
    return textures.values.first { $0.textureId == id }
  }

  private func videoTexture(remoteId: String, textureId: Int64) -> FarlinkVideoTexture? {
    texturesLock.lock()
    defer { texturesLock.unlock() }
    guard let texture = textures[remoteId], texture.textureId == textureId else { return nil }
    return texture
  }

  private func captureRemoteFrame(_ args: [String: Any], result: @escaping FlutterResult) {
    func integer(_ key: String) -> Int? {
      guard let value = args[key] as? NSNumber, CFGetTypeID(value) != CFBooleanGetTypeID(),
            !CFNumberIsFloatType(value) else { return nil }
      return Int(exactly: value)
    }
    guard let remoteId = args["remoteId"] as? String, !remoteId.isEmpty,
          let id = integer("textureId"),
          let maxWidth = integer("maxWidth"), maxWidth > 0,
          let maxHeight = integer("maxHeight"), maxHeight > 0,
          let texture = videoTexture(remoteId: remoteId, textureId: Int64(id)) else {
      result(nil)
      return
    }

    // Snapshot only when the worker is ready so queued requests don't pin decoder buffers.
    let textureId = Int64(id)
    captureQueue.async { [weak self, weak texture] in
      let jpeg = autoreleasepool {
        texture?.captureJPEG(textureId: textureId, maxWidth: maxWidth, maxHeight: maxHeight)
      }
      DispatchQueue.main.async { [weak self, weak texture] in
        // A reconnect can reuse a numeric ID. Only reply for the original registration.
        guard let texture, let jpeg,
              self?.videoTexture(remoteId: remoteId, textureId: textureId) === texture else {
          result(nil)
          return
        }
        result(["bytes": FlutterStandardTypedData(bytes: jpeg.bytes),
                "width": jpeg.width, "height": jpeg.height])
      }
    }
  }

  func createArgsCodec() -> (FlutterMessageCodec & NSObjectProtocol)? {
    FlutterStandardMessageCodec.sharedInstance()
  }

  func create(withViewIdentifier id: Int64, arguments args: Any?) -> NSView {
    let texture = (args as? NSNumber).flatMap { videoTexture($0.int64Value) }
    return FarlinkHdrView(id: id, texture: texture)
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

  private func showDeviceConfirmation(_ args: [String: Any], result: @escaping FlutterResult) {
    // A separate control window can be key while a home action is pending.
    // Attach only to the Flutter view that requested this sheet.
    guard let id = (args["viewId"] as? NSNumber)?.int64Value,
          let title = args["title"] as? String, !title.isEmpty,
          let message = args["message"] as? String,
          let controller = [mainViewController, sessionViewController].compactMap({ $0 })
            .first(where: { $0.attached() && $0.viewIdentifier == id }),
          let parent = controller.view.window, parent.isVisible, parent.attachedSheet == nil
    else {
      result(nil)
      return
    }

    let alert = NSAlert()
    alert.alertStyle = .informational
    alert.messageText = title
    alert.informativeText = message
    if let icon = NSImage(named: "DeviceWarning") {
      alert.icon = icon
    }
    alert.addButton(withTitle: "确认").keyEquivalent = "\r"
    alert.addButton(withTitle: "取消").keyEquivalent = "\u{1b}"
    if args["allowSuppression"] as? Bool == true {
      alert.showsSuppressionButton = true
      alert.suppressionButton?.title = "以后不再提示"
    }
    let dark = args["dark"] as? Bool == true
    alert.window.identifier = Self.confirmationID
    alert.window.appearance = NSAppearance(named: dark ? .darkAqua : .aqua)
    alert.beginSheetModal(for: parent) { [weak controller, weak parent] response in
      guard response == .alertFirstButtonReturn, let parent, parent.isVisible,
            let controller, controller.attached(), controller.viewIdentifier == id,
            controller.view.window === parent else {
        result(nil)
        return
      }
      result(["confirmed": true, "suppress": alert.suppressionButton?.state == .on])
    }
  }

  func handle(_ call: FlutterMethodCall, result: @escaping FlutterResult) {
    let args = call.arguments as? [String: Any] ?? [:]
    switch call.method {
    case "isMainWindowKey":
      result(window?.isKeyWindow == true)
    case "isSessionWindowOrdered":
      guard let target = sessionWindow ?? window,
            let vc = target.contentViewController as? FlutterViewController,
            vc.attached(), let id = args["viewId"] as? NSNumber,
            vc.viewIdentifier == id.int64Value else { result(false); return }
      // isVisible means ordered on screen, even behind another window.
      result(!NSApp.isHidden && target.isVisible && !target.isMiniaturized)
    case "showDeviceConfirmation":
      showDeviceConfirmation(args, result: result)
    case "showDeviceActionMenu":
      guard let x = args["x"] as? NSNumber, let y = args["y"] as? NSNumber,
            let items = args["items"] as? [[String: String]], !items.isEmpty,
            let view = mainViewController?.view, view.window != nil else {
        result(FlutterMethodNotImplemented)
        return
      }
      // Begin tracking after returning from Flutter's pointer-up dispatch.
      FarlinkPlatformRunLoop.perform { [weak view] in
        guard let view, view.window != nil else { result(nil); return }
        // NSMenuItem.target is weak. Keep the target alive through tracking.
        let handler = DeviceActionMenu()
        let selection = withExtendedLifetime(handler) {
          handler.present(in: view, x: CGFloat(x.doubleValue), y: CGFloat(y.doubleValue),
                          dark: args["dark"] as? Bool == true, items: items)
        }
        result(selection)
      }
    case "macHomeToolbarSupported":
      result(true)
    case "macGlassSupported":
      result(FarlinkGlassFactory.supported)
    case "macInterfacePreference":
      guard let key = args["key"] as? String,
            ["onlineTools", "offlineTools"].contains(key) else {
        result(FlutterError(code: "invalid_preference", message: nil, details: nil))
        return
      }
      let name = "Farlink.interface." + key
      if let value = args["value"] as? String {
        UserDefaults.standard.set(value, forKey: name)
      }
      result(UserDefaults.standard.string(forKey: name))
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
      let targetView = forSession ? sessionViewController?.view : currentMainView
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
      let accepted = request.withCString { invoke(core, Unmanaged.passUnretained(targetView).toOpaque(), $0) == 0 }
      if forSession && accepted { sessionDrag = (core, invoke) }
      result(accepted)

    case "hdrViewport":
      guard let tid = (args["texture"] as? NSNumber)?.int64Value,
            let viewID = (args["viewId"] as? NSNumber)?.int64Value else {
        result(-1)
        return
      }
      result(videoTexture(tid)?.syncHdr(viewID: viewID) ?? -1)
    case "videoPullStats":
      guard let remoteId = args["remoteId"] as? String,
            let id = (args["textureId"] as? NSNumber)?.int64Value else {
        result(nil)
        return
      }
      result(videoTexture(remoteId: remoteId, textureId: id)?.pullStats())
    case "captureRemoteFrame":
      captureRemoteFrame(args, result: result)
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

    case "quitApplication":
      result(nil)
      // Let Flutter finish replying before termination tears down the engine.
      DispatchQueue.main.async { NSApp.terminate(nil) }

    case "getSessionWindowFrame":
      result(sessionWindow.map { framePayload(savedNormalFrame ?? preFullscreenFrame ?? $0.frame) })

    case "setSessionWindowTitle":
      if let title = args["title"] as? String {
        sessionWindow?.title = title
      }
      result(nil)
    case "updateFullscreenNotchBar":
      lastNotchBarArgs = args
      notchBarPanel?.update(args: args)
      syncNotchBarVisibility()
      result(nil)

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
      userFrameRestored = true
      result(true)

    case "windowDisplayPixels":
      let displayKey = NSDeviceDescriptionKey("NSScreenNumber")
      guard let screen = activeSessionTargetWindow?.screen ?? window?.screen,
            let id = screen.deviceDescription[displayKey] as? NSNumber,
            let mode = CGDisplayCopyDisplayMode(id.uint32Value) else {
        result(nil)
        return
      }
      var usableHeight = mode.pixelHeight
      let top = screen.safeAreaInsets.top
      if top > 0 {
        // The menu bar includes the extra point below the housing on some panels.
        let menuBarPt = max(0, screen.frame.maxY - screen.visibleFrame.maxY)
        let notchPt = (top...top + 12).contains(menuBarPt) ? menuBarPt : top
        let scaleY = screen.frame.height > 0
          ? Double(mode.pixelHeight) / Double(screen.frame.height)
          : Double(screen.backingScaleFactor)
        let notchPx = Int((Double(notchPt) * scaleY).rounded())
        usableHeight = max(2, (mode.pixelHeight - notchPx) & ~1)
      }
      let safeTopInset = max(0, Int(top.rounded()))
      var metrics = [
        "width": mode.pixelWidth,
        "height": usableHeight,
        "safeTopInset": safeTopInset,
        "notchHeight": safeTopInset,
      ]
      if mode.refreshRate > 0 {
        metrics["refreshHz"] = Int(mode.refreshRate.rounded())
      }
      result(metrics)

    case "setTrackpadCapture":
      let target = sessionViewController?.view ?? mainViewController?.view ?? view
      result(trackpad.configure(target, token: args["token"] as? Int ?? 0,
                                 contacts: args["contacts"] as? Bool == true))

    case "setPointerLock":
      if args["enabled"] as? Bool == true {
        result(lockPointer())
      } else {
        // Only unsolicited releases need a notification. Dart uses the
        // generation-checked method result for a requested release.
        unlockPointer(notify: false)
        result(true)
      }

    case "setSystemKeyCapture":
      captureOptionTab = args["captureOptionTab"] as? Bool ?? true
      captureFunctionKeys = args["captureFunctionKeys"] as? Bool ?? true
      result(setSystemKeyCapture(args["enabled"] as? Bool == true))

    case "setRemoteCursor":
      setRemoteCursor(args)
      result(nil)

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
      var origin: NSPoint?
      if let x = (args["x"] as? NSNumber)?.doubleValue,
         let y = (args["y"] as? NSNumber)?.doubleValue, x.isFinite, y.isFinite {
        origin = NSPoint(x: x, y: y)
      }
      let viewId = openSessionWindow(
        title: title, width: width, height: height, origin: origin
      )
      result(viewId.map { NSNumber(value: $0) })

    case "openAboutWindow":
      result(openAboutWindow())
    case "closeAboutWindow":
      aboutWindow?.close()
      result(nil)
    case "openFileTransferWindow":
      let title = args["title"] as? String ?? "Farlink"
      let width = (args["width"] as? NSNumber)?.doubleValue ?? 960
      let height = (args["height"] as? NSNumber)?.doubleValue ?? 640
      var origin: NSPoint?
      if let x = (args["x"] as? NSNumber)?.doubleValue,
         let y = (args["y"] as? NSNumber)?.doubleValue, x.isFinite, y.isFinite {
        origin = NSPoint(x: x, y: y)
      }
      let viewId = openFileTransferWindow(title: title, width: width, height: height, origin: origin)
      result(viewId.map { NSNumber(value: $0) })

    case "closeFileTransferWindow":
      closeFileTransferWindow()
      result(nil)

    case "focusFileTransferWindow":
      if let win = fileTransferWindow { focusWindow(win) }
      result(nil)

    case "startFileTransferWindowDrag":
      fileTransferWindow?.beginTitleDrag()
      result(nil)

    case "zoomFileTransferWindow":
      fileTransferWindow?.performZoom(nil)
      result(nil)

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
      (sessionWindow as? FarlinkSessionWindow)?.beginTitleDrag()
      result(nil)

    case "zoomSessionWindow":
      sessionWindow?.performZoom(nil)
      result(nil)

    case "startMainWindowDrag":
      (window as? MainFlutterWindow)?.beginTitleBarDrag()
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

    case "setSessionAspect":
      if let aspect = (args["aspect"] as? NSNumber)?.doubleValue,
         let chrome = (args["chrome"] as? NSNumber)?.doubleValue,
         (0.05...20).contains(aspect), (0...512).contains(chrome) {
        resizeAspect = CGFloat(aspect)
        resizeChrome = CGFloat(chrome)
        lockWindowAspect = args["locked"] as? Bool ?? false
      }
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
        saveRestoreFrame: saveRestore,
        nativeSize: args["nativeSize"] as? Bool ?? false
      )
      result(nil)

    case "restorePreSessionWindowFrame":
      restorePreSessionWindowFrame()
      result(nil)

    default:
      result(FlutterMethodNotImplemented)
    }
  }


  // MARK: - Foreground session keyboard capture

  private var sessionHasFocus: Bool {
    NSApp.isActive && activeSessionTargetWindow?.isKeyWindow == true
  }

  // Flutter wraps its keyboard view in a non-interactive NSView. AppKit
  // suppresses ordinary keyUp: during Command chords. Flutter's local key-up
  // monitor only compensates when the inner view (or its editor) has focus.
  @discardableResult
  private func focusFlutterKeyboard(in window: NSWindow, root: NSView) -> Bool {
    guard root.window === window else { return false }
    let target = root.acceptsFirstResponder ? root : root.subviews.first { $0.acceptsFirstResponder }
    if let target {
      return window.firstResponder === target || window.makeFirstResponder(target)
    }
    // A Flutter text input client may temporarily own first responder.
    if let editor = window.firstResponder as? NSTextView, editor.window === window { return true }
    return window.makeFirstResponder(root)
  }

  @discardableResult
  private func setSystemKeyCapture(_ enabled: Bool) -> Bool {
    captureSystemKeys = enabled
    guard enabled else {
      stopSystemKeyTap()
      return true
    }
    if sessionHasFocus, let win = activeSessionTargetWindow,
       let root = sessionViewController?.view ?? mainViewController?.view ?? view {
      focusFlutterKeyboard(in: win, root: root)
    }
    return startSystemKeyTap()
  }

  @discardableResult
  private func startSystemKeyTap() -> Bool {
    guard captureSystemKeys else { return false }
    guard AXIsProcessTrusted() else {
      setSystemKeyCapture(false)
      return false
    }
    guard sessionHasFocus, systemKeyTap == nil else { return true }
    if savedMouseCoalescing == nil {
      savedMouseCoalescing = NSEvent.isMouseCoalescingEnabled
      NSEvent.isMouseCoalescingEnabled = false
    }
    let mask = (CGEventMask(1) << CGEventType.keyDown.rawValue)
      | (CGEventMask(1) << CGEventType.keyUp.rawValue)
    let callback: CGEventTapCallBack = { _, type, event, context in
      guard let context else { return Unmanaged.passUnretained(event) }
      let plugin = Unmanaged<FarlinkNativePlugin>.fromOpaque(context).takeUnretainedValue()
      if type == .tapDisabledByTimeout || type == .tapDisabledByUserInput {
        plugin.releaseInterceptedKeys()
        if let tap = plugin.systemKeyTap, plugin.captureSystemKeys, plugin.sessionHasFocus {
          CGEvent.tapEnable(tap: tap, enable: true)
        }
      } else if plugin.interceptSystemKey(type, event: event) {
        return nil
      }
      return Unmanaged.passUnretained(event)
    }
    let userInfo = Unmanaged.passUnretained(self).toOpaque()
    // Prefer HID-level tap so Fn+F11 is intercepted before macOS Mission
    // Control ("Show Desktop") consumes it; fall back to session tap if needed.
    let tap = CGEvent.tapCreate(
      tap: .cghidEventTap, place: .headInsertEventTap, options: .defaultTap,
      eventsOfInterest: mask, callback: callback, userInfo: userInfo
    ) ?? CGEvent.tapCreate(
      tap: .cgSessionEventTap, place: .headInsertEventTap, options: .defaultTap,
      eventsOfInterest: mask, callback: callback, userInfo: userInfo
    )
    guard let tap, let source = CFMachPortCreateRunLoopSource(nil, tap, 0) else {
      captureSystemKeys = false
      return false
    }

    systemKeyTap = tap
    systemKeySource = source
    CFRunLoopAddSource(CFRunLoopGetMain(), source, .commonModes)
    CGEvent.tapEnable(tap: tap, enable: true)
    startCapsLockHidMonitor()
    return true
  }

  private func startCapsLockHidMonitor() {
    guard capsLockHidManager == nil else { return }
    let manager = IOHIDManagerCreate(kCFAllocatorDefault, IOOptionBits(kIOHIDOptionsTypeNone))
    let match: [[String: Any]] = [[
      kIOHIDDeviceUsagePageKey as String: kHIDPage_GenericDesktop,
      kIOHIDDeviceUsageKey as String: kHIDUsage_GD_Keyboard,
    ]]
    IOHIDManagerSetDeviceMatchingMultiple(manager, match as CFArray)
    let cb: IOHIDValueCallback = { context, _, _, value in
      guard let context else { return }
      let plugin = Unmanaged<FarlinkNativePlugin>.fromOpaque(context).takeUnretainedValue()
      let elem = IOHIDValueGetElement(value)
      guard IOHIDElementGetUsagePage(elem) == UInt32(kHIDPage_KeyboardOrKeypad),
            IOHIDElementGetUsage(elem) == UInt32(kHIDUsage_KeyboardCapsLock) else { return }
      let down = IOHIDValueGetIntegerValue(value) != 0
      DispatchQueue.main.async { [weak plugin] in
        guard let plugin, plugin.captureSystemKeys, plugin.sessionHasFocus else { return }
        if plugin.capsLockHidDown == down { return }
        plugin.capsLockHidDown = down
        plugin.sendInterceptedKey(0x14, down: down, flags: [])
      }
    }
    IOHIDManagerRegisterInputValueCallback(
      manager, cb, Unmanaged.passUnretained(self).toOpaque()
    )
    IOHIDManagerScheduleWithRunLoop(
      manager, CFRunLoopGetMain(), CFRunLoopMode.commonModes.rawValue
    )
    if IOHIDManagerOpen(manager, IOOptionBits(kIOHIDOptionsTypeNone)) == kIOReturnSuccess {
      capsLockHidManager = manager
    } else {
      IOHIDManagerUnscheduleFromRunLoop(
        manager, CFRunLoopGetMain(), CFRunLoopMode.commonModes.rawValue
      )
    }
  }

  private func stopCapsLockHidMonitor() {
    if capsLockHidDown {
      capsLockHidDown = false
      sendInterceptedKey(0x14, down: false, flags: [])
    }
    if let manager = capsLockHidManager {
      IOHIDManagerUnscheduleFromRunLoop(
        manager, CFRunLoopGetMain(), CFRunLoopMode.commonModes.rawValue
      )
      IOHIDManagerClose(manager, IOOptionBits(kIOHIDOptionsTypeNone))
      capsLockHidManager = nil
    }
  }

  private func stopSystemKeyTap() {
    if let saved = savedMouseCoalescing {
      NSEvent.isMouseCoalescingEnabled = saved
      savedMouseCoalescing = nil
    }
    stopCapsLockHidMonitor()
    if let tap = systemKeyTap {
      CGEvent.tapEnable(tap: tap, enable: false)
      CFMachPortInvalidate(tap)
      systemKeyTap = nil
    }
    if let source = systemKeySource {
      CFRunLoopRemoveSource(CFRunLoopGetMain(), source, .commonModes)
      systemKeySource = nil
    }
    releaseInterceptedKeys()
  }

  private static let functionKeyCodes = [
    kVK_F1, kVK_F2, kVK_F3, kVK_F4, kVK_F5, kVK_F6, kVK_F7, kVK_F8, kVK_F9, kVK_F10,
    kVK_F11, kVK_F12, kVK_F13, kVK_F14, kVK_F15, kVK_F16, kVK_F17, kVK_F18, kVK_F19, kVK_F20,
  ]

  // Hardware macOS keycode -> Windows VK mapping for Option+<key> chords so
  // global macOS hotkeys (PixPin Option+A, AltTab Option+Tab, NVIDIA Alt+R,
  // macOS accent composition) never steal Option chords when controlling a
  // remote host (07-02).
  private static let optionChordVkMap: [Int: Int] = [
    kVK_ANSI_A: 0x41, kVK_ANSI_B: 0x42, kVK_ANSI_C: 0x43, kVK_ANSI_D: 0x44,
    kVK_ANSI_E: 0x45, kVK_ANSI_F: 0x46, kVK_ANSI_G: 0x47, kVK_ANSI_H: 0x48,
    kVK_ANSI_I: 0x49, kVK_ANSI_J: 0x4A, kVK_ANSI_K: 0x4B, kVK_ANSI_L: 0x4C,
    kVK_ANSI_M: 0x4D, kVK_ANSI_N: 0x4E, kVK_ANSI_O: 0x4F, kVK_ANSI_P: 0x50,
    kVK_ANSI_Q: 0x51, kVK_ANSI_R: 0x52, kVK_ANSI_S: 0x53, kVK_ANSI_T: 0x54,
    kVK_ANSI_U: 0x55, kVK_ANSI_V: 0x56, kVK_ANSI_W: 0x57, kVK_ANSI_X: 0x58,
    kVK_ANSI_Y: 0x59, kVK_ANSI_Z: 0x5A,
    kVK_ANSI_0: 0x30, kVK_ANSI_1: 0x31, kVK_ANSI_2: 0x32, kVK_ANSI_3: 0x33,
    kVK_ANSI_4: 0x34, kVK_ANSI_5: 0x35, kVK_ANSI_6: 0x36, kVK_ANSI_7: 0x37,
    kVK_ANSI_8: 0x38, kVK_ANSI_9: 0x39,
    kVK_Tab: 0x09, kVK_Return: 0x0D, kVK_Space: 0x20, kVK_Escape: 0x1B,
    kVK_Delete: 0x08, kVK_ForwardDelete: 0x2E,
    kVK_ANSI_Minus: 0xBD, kVK_ANSI_Equal: 0xBB,
    kVK_ANSI_LeftBracket: 0xDB, kVK_ANSI_RightBracket: 0xDD,
    kVK_ANSI_Backslash: 0xDC, kVK_ANSI_Semicolon: 0xBA,
    kVK_ANSI_Quote: 0xDE, kVK_ANSI_Grave: 0xC0,
    kVK_ANSI_Comma: 0xBC, kVK_ANSI_Period: 0xBE, kVK_ANSI_Slash: 0xBF,
    kVK_LeftArrow: 0x25, kVK_UpArrow: 0x26, kVK_RightArrow: 0x27, kVK_DownArrow: 0x28,
    kVK_Home: 0x24, kVK_End: 0x23, kVK_PageUp: 0x21, kVK_PageDown: 0x22,
  ]

  private func interceptSystemKey(_ type: CGEventType, event: CGEvent) -> Bool {
    guard captureSystemKeys, sessionHasFocus, type == .keyDown || type == .keyUp else {
      return false
    }
    let key = Int(event.getIntegerValueField(.keyboardEventKeycode))
    let flags = event.flags
    // Match the up to its original down even when Option has already gone up.
    if type == .keyUp {
      guard let vk = interceptedKeys.removeValue(forKey: key) else { return false }
      sendInterceptedKey(vk, down: false, flags: flags)
      return true
    }
    guard !flags.contains(.maskCommand), !flags.contains([.maskControl, .maskAlternate]) else {
      return false
    }
    let vk: Int
    if let existing = interceptedKeys[key] {
      vk = existing
    } else if captureFunctionKeys, let index = Self.functionKeyCodes.firstIndex(of: key) {
      vk = 0x70 + index // VK_F1 ... VK_F20
    } else if captureOptionTab, flags.contains(.maskAlternate), !flags.contains(.maskControl),
              let mapped = Self.optionChordVkMap[key] {
      vk = mapped
    } else {
      return false
    }
    interceptedKeys[key] = vk
    sendInterceptedKey(vk, down: true, flags: flags)
    return true
  }

  private func sendInterceptedKey(_ vk: Int, down: Bool, flags: CGEventFlags) {
    channel.invokeMethod("onInterceptedKey", arguments: [
      "vk": vk, "down": down, "alt": flags.contains(.maskAlternate),
      "ctrl": flags.contains(.maskControl), "shift": flags.contains(.maskShift),
      "win": flags.contains(.maskCommand),
    ])
  }

  private func releaseInterceptedKeys() {
    for vk in interceptedKeys.values { sendInterceptedKey(vk, down: false, flags: []) }
    interceptedKeys.removeAll(keepingCapacity: true)
  }

  // MARK: - Pointer lock

  private func centerPointer(in flutterView: NSView) -> Bool {
    guard let win = flutterView.window, let primary = NSScreen.screens.first else { return false }
    let visible = flutterView.visibleRect
    guard !visible.isEmpty else { return false }
    let point = flutterView.convert(NSPoint(x: visible.midX, y: visible.midY), to: nil)
    let cocoa = win.convertPoint(toScreen: point)
    guard NSScreen.screens.contains(where: { $0.frame.contains(cocoa) }) else { return false }
    // AppKit uses the primary screen's bottom left. Quartz uses its top left,
    // even for windows on a secondary display. Clicks stay at this position.
    let center = CGPoint(x: cocoa.x, y: primary.frame.maxY - cocoa.y)
    let old = win.convertPoint(toScreen: win.mouseLocationOutsideOfEventStream)
    guard CGWarpMouseCursorPosition(center) == .success else { return false }
    pointerWarp = (ProcessInfo.processInfo.systemUptime, cocoa.x - old.x, old.y - cocoa.y)
    return true
  }

  private func lockPointer() -> Bool {
    guard sessionHasFocus, let win = activeSessionTargetWindow,
          let flutterView = sessionViewController?.view ?? mainViewController?.view ?? view,
          focusFlutterKeyboard(in: win, root: flutterView) else { return false }
    if pointerLocked { return true }
    guard centerPointer(in: flutterView),
          CGAssociateMouseAndMouseCursorPosition(boolean_t(0)) == .success else { return false }
    let events: NSEvent.EventTypeMask = [
      .mouseMoved, .leftMouseDragged, .rightMouseDragged, .otherMouseDragged,
    ]
    guard let monitor = NSEvent.addLocalMonitorForEvents(matching: events, handler: {
      [weak self, weak win] event in
      guard let self, self.pointerLocked, let win, win.isKeyWindow,
            event.window == nil || event.window === win else {
        return event
      }
      // Ignore moves queued before the warp, and a synthesized jump to the
      // lock point. A genuine first small delta must not be discarded.
      let pointX = Double(event.deltaX), pointY = Double(event.deltaY)
      if let warp = self.pointerWarp {
        if event.timestamp < warp.time { return nil }
        self.pointerWarp = nil
        if event.timestamp - warp.time < 0.05, max(abs(warp.dx), abs(warp.dy)) >= 24,
           abs(pointX - warp.dx) < 4, abs(pointY - warp.dy) < 4 { return nil }
      }
      // Use device counts for magnitude. NSEvent mouse deltas are in
      // screen direction (positive down), unlike AppKit window positions.
      let cg = event.cgEvent
      let rawX = cg?.getDoubleValueField(.eventUnacceleratedPointerMovementX) ?? 0
      let rawY = cg?.getDoubleValueField(.eventUnacceleratedPointerMovementY) ?? 0
      let raw = rawX != 0 || rawY != 0
      let dx = raw ? rawX : pointX
      let dy = raw ? (pointY == 0 ? rawY : copysign(rawY, pointY)) : pointY
      if dx.isFinite, dy.isFinite, dx != 0 || dy != 0 {
        self.channel.invokeMethod("onRelativeMouseDelta", arguments: ["dx": dx, "dy": dy])
      }
      // The locked movement is already forwarded. Do not ask Flutter to
      // hit-test it a second time as a stationary absolute hover/drag.
      return nil
    }) else {
      CGAssociateMouseAndMouseCursorPosition(boolean_t(1))
      return false
    }
    guard let escape = NSEvent.addLocalMonitorForEvents(matching: .flagsChanged, handler: {
      [weak self] event in
      self?.handlePointerModifiers(event.modifierFlags)
      return event
    }) else {
      NSEvent.removeMonitor(monitor)
      CGAssociateMouseAndMouseCursorPosition(boolean_t(1))
      return false
    }
    pointerLockMonitor = monitor
    pointerEscapeMonitor = escape
    pointerLocked = true
    if !cursorHiddenForLock {
      NSCursor.hide()
      cursorHiddenForLock = true
    }
    pointerLockObservers = [NSWindow.didMoveNotification, NSWindow.didResizeNotification].map {
      NotificationCenter.default.addObserver(forName: $0, object: win, queue: .main) {
        [weak self, weak flutterView] _ in
        guard let self, self.pointerLocked else { return }
        guard let flutterView, self.centerPointer(in: flutterView) else {
          self.unlockPointer()
          return
        }
      }
    }
    channel.invokeMethod("onPointerLockChanged", arguments: ["locked": true])
    return true
  }

  private func handlePointerModifiers(_ flags: NSEvent.ModifierFlags) {
    if !sessionHasFocus || flags.contains([.control, .option]) { unlockPointer() }
  }

  private func unlockPointer(notify: Bool = true) {
    guard pointerLocked else { return }
    pointerLocked = false
    pointerWarp = nil
    if let monitor = pointerLockMonitor {
      NSEvent.removeMonitor(monitor)
      pointerLockMonitor = nil
    }
    if let monitor = pointerEscapeMonitor {
      NSEvent.removeMonitor(monitor)
      pointerEscapeMonitor = nil
    }
    for observer in pointerLockObservers { NotificationCenter.default.removeObserver(observer) }
    pointerLockObservers.removeAll()
    CGAssociateMouseAndMouseCursorPosition(boolean_t(1))
    if cursorHiddenForLock {
      NSCursor.arrow.set()
      NSCursor.unhide()
      cursorHiddenForLock = false
    }
    applyRemoteCursor()
    if notify { channel.invokeMethod("onPointerLockChanged", arguments: ["locked": false]) }
  }

  private func suspendPointer() {
    unlockPointer()
    // A transparent remote cursor may still be selected without a lock.
    // Keep its cached image so the active session can restore it on focus.
    if let cursor = remoteCursor, NSCursor.current === cursor { NSCursor.arrow.set() }
  }

  private static func symbolCursor(_ name: String) -> NSCursor {
    guard let image = NSImage(systemSymbolName: name, accessibilityDescription: nil) else {
      return .arrow
    }
    return NSCursor(image: image, hotSpot: NSPoint(x: image.size.width / 2, y: image.size.height / 2))
  }

  private static func systemCursor(_ shape: String) -> NSCursor {
    switch shape {
    case "none": return invisibleCursor
    case "pointer": return .pointingHand
    case "text": return .iBeam
    case "crosshair": return .crosshair
    case "grab": return .openHand
    case "grabbing": return .closedHand
    case "move", "all_scroll": return symbolCursor("arrow.up.and.down.and.arrow.left.and.right")
    case "alias": return .dragLink
    case "copy": return .dragCopy
    case "no_drop", "not_allowed": return .operationNotAllowed
    case "help": return symbolCursor("questionmark.circle")
    case "wait": return symbolCursor("hourglass")
    case "progress": return symbolCursor("arrow.clockwise")
    case "ew_resize", "col_resize": return .resizeLeftRight
    case "ns_resize", "row_resize": return .resizeUpDown
    case "n_resize": return .resizeUp
    case "s_resize": return .resizeDown
    case "e_resize": return .resizeRight
    case "w_resize": return .resizeLeft
    case "nesw_resize", "ne_resize", "sw_resize":
      if #available(macOS 15.0, *) {
        return .frameResize(position: .topRight, directions: .all)
      }
      return symbolCursor("arrow.up.right.and.arrow.down.left")
    case "nwse_resize", "nw_resize", "se_resize":
      if #available(macOS 15.0, *) {
        return .frameResize(position: .topLeft, directions: .all)
      }
      return symbolCursor("arrow.up.left.and.arrow.down.right")
    default: return .arrow
    }
  }

  private func bitmapCursor(_ args: [String: Any]) -> NSCursor? {
    guard let encoded = args["imageBase64"] as? String, !encoded.isEmpty else { return nil }
    let sequence = (args["imageSeq"] as? NSNumber)?.int64Value ?? 0
    if sequence != 0, let cachedCursor, cachedCursor.sequence == sequence {
      return cachedCursor.cursor
    }
    guard encoded.utf8.count <= 128 * 1024, let data = Data(base64Encoded: encoded),
          let provider = CGDataProvider(data: data as CFData) else { return nil }
    let width = (args["imageWidth"] as? NSNumber)?.intValue ?? 0
    let height = (args["imageHeight"] as? NSNumber)?.intValue ?? 0
    let bitmap: CGImage?
    // The core expands the wire RLE to top-down, straight RGBA8.
    if (1...128).contains(width), (1...128).contains(height), data.count == width * height * 4 {
      bitmap = CGImage(
        width: width, height: height, bitsPerComponent: 8, bitsPerPixel: 32,
        bytesPerRow: width * 4, space: CGColorSpaceCreateDeviceRGB(),
        bitmapInfo: [.byteOrder32Big, CGBitmapInfo(rawValue: CGImageAlphaInfo.last.rawValue)],
        provider: provider, decode: nil, shouldInterpolate: true, intent: .defaultIntent
      )
    } else {
      bitmap = CGImage(pngDataProviderSource: provider, decode: nil,
                       shouldInterpolate: true, intent: .defaultIntent)
    }
    guard let bitmap, bitmap.width <= 128, bitmap.height <= 128 else { return nil }
    let scale = (args["imageScale"] as? NSNumber)?.doubleValue ?? 1
    guard (0.25...8.0).contains(scale) else { return nil }
    let size = NSSize(width: Double(bitmap.width) / scale, height: Double(bitmap.height) / scale)
    let hotX = (args["hotspotX"] as? NSNumber)?.intValue ?? 0
    let hotY = (args["hotspotY"] as? NSNumber)?.intValue ?? 0
    let hotSpot = NSPoint(x: Double(max(0, min(hotX, bitmap.width - 1))) / scale,
                          y: Double(max(0, min(hotY, bitmap.height - 1))) / scale)
    let cursor = NSCursor(image: NSImage(cgImage: bitmap, size: size), hotSpot: hotSpot)
    cachedCursor = (sequence, cursor)
    return cursor
  }

  private func setRemoteCursor(_ args: [String: Any]) {
    guard args["active"] as? Bool == true else {
      clearRemoteCursor()
      return
    }
    if args["visible"] as? Bool == false {
      remoteCursor = Self.invisibleCursor
    } else {
      remoteCursor = bitmapCursor(args) ?? Self.systemCursor(args["shape"] as? String ?? "default")
    }
    updateCursorObserver()
    applyRemoteCursor()
  }

  private func updateCursorObserver() {
    if remoteCursor == nil {
      if let observer = remoteCursorObserver {
        CFRunLoopRemoveObserver(CFRunLoopGetMain(), observer, .commonModes)
        remoteCursorObserver = nil
      }
    } else if remoteCursorObserver == nil {
      // FlutterView restores its MouseRegion cursor on the next run-loop turn.
      // Reassert only when changed, after AppKit and Flutter dispatch their events.
      let observer = CFRunLoopObserverCreateWithHandler(
        nil, CFRunLoopActivity.beforeWaiting.rawValue, true, 0
      ) { [weak self] _, _ in self?.applyRemoteCursor() }
      remoteCursorObserver = observer
      CFRunLoopAddObserver(CFRunLoopGetMain(), observer, .commonModes)
    }
  }

  private func applyRemoteCursor() {
    guard !pointerLocked, let cursor = remoteCursor,
          NSCursor.current !== cursor,
          let win = activeSessionTargetWindow, win.isKeyWindow, NSApp.isActive,
          let content = win.contentView,
          content.bounds.contains(content.convert(win.mouseLocationOutsideOfEventStream, from: nil)),
          NSWindow.windowNumber(at: NSEvent.mouseLocation, belowWindowWithWindowNumber: 0)
            == win.windowNumber else { return }
    cursor.set()
  }

  private func clearRemoteCursor() {
    if let cursor = remoteCursor, NSCursor.current === cursor { NSCursor.arrow.set() }
    remoteCursor = nil
    cachedCursor = nil
    updateCursorObserver()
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
    guard let tex = removed, let tid = tex.deactivate() else { return }
    // Defer native texture unregistration & IOSurface/MTLTexture teardown so an
    // in-flight io.flutter.raster Paint() pass (wrapRGBATexture:aiksContext:)
    // never dereferences a deallocated texture wrapper during session teardown.
    let registry = textureRegistry
    DispatchQueue.main.asyncAfter(deadline: .now() + 0.5) {
      registry.unregisterTexture(tid)
      tex.releaseRetired()
    }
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

  // dispose() waits for the engine's RemoveView callback. Flutter stops
  // the engine on willTerminate, so that notification is already too late.
  func prepareForTermination() {
    removeWindowObservers()
    closeSessionWindow()
    closeFileTransferWindow()
    if let win = aboutWindow {
      aboutWindow = nil
      detachViewController(from: win)
      win.close()
    }
  }

  private func installMainWindowObservers() {
    let center = NotificationCenter.default
    mainWindowObservers.append(
      center.addObserver(
        forName: NSApplication.didBecomeActiveNotification,
        object: NSApplication.shared,
        queue: .main
      ) { [weak self] _ in self?.startSystemKeyTap() }
    )
    mainWindowObservers.append(
      center.addObserver(
        forName: NSApplication.didResignActiveNotification,
        object: NSApplication.shared,
        queue: .main
      ) { [weak self] _ in
        self?.stopSystemKeyTap()
        self?.suspendPointer()
      }
    )
    guard let win = window else { return }
    mainWindowObservers.append(
      center.addObserver(
        forName: NSWindow.didBecomeKeyNotification,
        object: win,
        queue: .main
      ) { [weak self] _ in
        self?.startSystemKeyTap()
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
        if self?.sessionWindow == nil {
          self?.stopSystemKeyTap()
          self?.suspendPointer()
        }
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
    // window_manager owns the main window's delegate, so observe its
    // fullscreen notifications directly to report green-button/Esc toggles.
    mainWindowObservers.append(
      center.addObserver(
        forName: NSWindow.didEnterFullScreenNotification,
        object: win,
        queue: .main
      ) { [weak self] _ in
        guard let self, self.sessionWindow == nil else { return }
        self.channel.invokeMethod(
          "onSessionFullscreenChanged", arguments: ["fullscreen": true]
        )
      }
    )
    mainWindowObservers.append(
      center.addObserver(
        forName: NSWindow.didExitFullScreenNotification,
        object: win,
        queue: .main
      ) { [weak self] _ in
        guard let self, self.sessionWindow == nil else { return }
        self.channel.invokeMethod(
          "onSessionFullscreenChanged", arguments: ["fullscreen": false]
        )
      }
    )
  }

  private func makeAuxiliaryWindow(
    title: String, width: Double, height: Double, origin: NSPoint?, forSession: Bool
  ) -> (FarlinkAuxiliaryWindow, FlutterViewController)? {
    guard width.isFinite, height.isFinite, let engine = self.engine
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

    let screen = origin.flatMap { point in NSScreen.screens.first { $0.frame.contains(point) } }
      ?? (window ?? NSApp.keyWindow)?.screen ?? NSScreen.main
    let visible = screen?.visibleFrame ?? NSRect(x: 0, y: 0, width: 1440, height: 900)
    let targetW = max(480, min(CGFloat(width), floor(visible.width * 0.85)))
    let targetH = max(320, min(CGFloat(height), floor(visible.height * 0.85)))
    let x = origin?.x ?? round(visible.midX - targetW / 2.0)
    let y = origin?.y ?? round(visible.midY - targetH / 2.0)
    let initialRect = NSRect(
      x: max(visible.minX, min(x, visible.maxX - targetW)),
      y: max(visible.minY, min(y, visible.maxY - targetH)), width: targetW, height: targetH
    )
    let style: NSWindow.StyleMask = [
      .titled, .closable, .miniaturizable, .resizable, .fullSizeContentView
    ]
    let win: FarlinkAuxiliaryWindow = forSession
      ? FarlinkSessionWindow(contentRect: initialRect, styleMask: style, backing: .buffered, defer: false)
      : FarlinkFileWindow(contentRect: initialRect, styleMask: style, backing: .buffered, defer: false)
    win.isReleasedWhenClosed = false
    win.tabbingMode = .disallowed
    win.title = title
    win.acceptsMouseMovedEvents = true
    // AppKit owns the traffic lights and the Window menu title. The visible
    // title and tools share the first row of the full-size Flutter content.
    win.titlebarAppearsTransparent = true
    win.titleVisibility = .hidden
    win.toolbar = nil
    if !forSession { win.titlebarSeparatorStyle = .none }
    win.isMovableByWindowBackground = false
    win.backgroundColor = darkBg
    win.minSize = NSSize(width: 480, height: 320)
    win.collectionBehavior.insert(.fullScreenPrimary)
    win.delegate = self
    win.contentViewController = vc
    win.setFrame(initialRect, display: true)
    return (win, vc)
  }

  private func openSessionWindow(
    title: String, width: Double, height: Double, origin: NSPoint?
  ) -> Int64? {
    if let win = sessionWindow, let vc = sessionViewController {
      win.title = title
      focusWindow(win)
      return vc.viewIdentifier
    }
    guard let (win, vc) = makeAuxiliaryWindow(
      title: title, width: width, height: height, origin: origin, forSession: true
    ) else { return nil }
    setSystemKeyCapture(false)
    clearRemoteCursor()
    unlockPointer()
    savedNormalFrame = nil
    savedMinSize = nil
    userFrameRestored = origin != nil
    sessionViewController = vc
    sessionWindow = win
    focusWindow(win)
    return vc.viewIdentifier
  }

  private func openAboutWindow() -> Int64? {
    if let win = aboutWindow, let vc = win.contentViewController as? FlutterViewController {
      focusWindow(win)
      return vc.viewIdentifier
    }
    guard let main = mainViewController ?? (window?.contentViewController as? FlutterViewController),
          main.attached(), main.viewIdentifier != 0 else { return nil }
    let vc = FlutterViewController(engine: main.engine, nibName: nil, bundle: nil)
    let win = NSWindow(contentRect: NSRect(x: 0, y: 0, width: 280, height: 362),
                       styleMask: [.titled, .closable, .fullSizeContentView], backing: .buffered, defer: false)
    win.title = "关于 Farlink"
    win.titleVisibility = .hidden
    win.titlebarAppearsTransparent = true
    win.titlebarSeparatorStyle = .none
    win.isReleasedWhenClosed = false
    win.isMovableByWindowBackground = true
    win.tabbingMode = .disallowed
    win.contentViewController = vc
    // A new Flutter view initially has zero bounds. AppKit adopts those
    // bounds on attachment unless we restore the intended content size.
    win.setContentSize(NSSize(width: 280, height: 362))
    win.standardWindowButton(.miniaturizeButton)?.isHidden = true
    win.standardWindowButton(.zoomButton)?.isHidden = true
    win.delegate = self
    win.center()
    aboutWindow = win
    focusWindow(win)
    return vc.viewIdentifier
  }

  private func openFileTransferWindow(
    title: String, width: Double, height: Double, origin: NSPoint?
  ) -> Int64? {
    if let win = fileTransferWindow, let vc = win.contentViewController as? FlutterViewController {
      win.title = title
      focusWindow(win)
      return vc.viewIdentifier
    }
    guard let (win, vc) = makeAuxiliaryWindow(
      title: title, width: width, height: height, origin: origin, forSession: false
    ) else { return nil }
    fileTransferWindow = win
    focusWindow(win)
    (win as? FarlinkFileWindow)?.alignTrafficLights()
    return vc.viewIdentifier
  }

  private func closeFileTransferWindow() {
    guard let win = fileTransferWindow else { return }
    fileTransferWindow = nil
    detachViewController(from: win)
    win.close()
  }

  private func closeSessionWindow() {
    controlMenus?.cancel()
    hideNotchBar()
    lastNotchBarArgs = nil
    if notchFullscreenActive {
      notchFullscreenActive = false
      preFullscreenStyleMask = nil
      preFullscreenFrame = nil
      NSApp.presentationOptions = []
    }
    setSystemKeyCapture(false)
    clearRemoteCursor()
    unlockPointer()
    trackpad.stop()
    guard let win = sessionWindow else { return }
    let vc = sessionViewController
    if let sheet = win.attachedSheet, sheet.identifier == Self.confirmationID {
      win.endSheet(sheet, returnCode: .cancel)
    }
    if let drag = sessionDrag, let target = vc?.view {
      _ = drag.invoke(drag.core, Unmanaged.passUnretained(target).toOpaque(), nil)
    }
    sessionDrag = nil
    detachViewController(from: win)
    win.close()
    sessionWindow = nil
    resizeAspect = 0
    sessionViewController = nil
    preFullscreenFrame = nil
    savedNormalFrame = nil
    savedMinSize = nil
    userFrameRestored = false
    if let mainWin = window, mainWin.isKeyWindow,
       let controller = mainViewController, controller.attached() {
      notifyEngineWindowKey(viewIdentifier: controller.viewIdentifier, becameKey: true)
    }
  }

  private func detachViewController(from win: NSWindow) {
    win.delegate = nil
    if let vc = win.contentViewController as? FlutterViewController {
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
    win.contentViewController = nil
  }

  private func focusSessionWindow() {
    if let win = sessionWindow { focusWindow(win) }
  }

  private func focusWindow(_ win: NSWindow) {
    if win.isMiniaturized { win.deminiaturize(nil) }
    win.acceptsMouseMovedEvents = true
    win.makeKeyAndOrderFront(nil)
    NSApp.activate(ignoringOtherApps: true)
    if let vc = win.contentViewController as? FlutterViewController {
      focusFlutterKeyboard(in: win, root: vc.view)
      refreshMouseTrackingRecursive(vc.view)
      if win.isKeyWindow, vc.attached() {
        notifyEngineWindowKey(viewIdentifier: vc.viewIdentifier, becameKey: true)
      }
    }
  }

  private func refreshMouseTrackingRecursive(_ root: NSView) {
    root.updateTrackingAreas()
    root.window?.invalidateCursorRects(for: root)
    for sub in root.subviews {
      refreshMouseTrackingRecursive(sub)
    }
  }

  private func rearmSessionHoverTracking() {
    guard let win = sessionWindow else { return }
    win.acceptsMouseMovedEvents = true
    if let vc = sessionViewController {
      focusFlutterKeyboard(in: win, root: vc.view)
      refreshMouseTrackingRecursive(vc.view)
      if win.isKeyWindow, vc.attached() {
        notifyEngineWindowKey(viewIdentifier: vc.viewIdentifier, becameKey: true)
      }
    }
  }

  private func fullscreenNotchPayload(for win: NSWindow, fullscreen: Bool) -> [String: Any] {
    guard fullscreen, let screen = win.screen ?? NSScreen.main else {
      return ["fullscreen": fullscreen, "notchHeight": 0.0, "notchWidth": 0.0]
    }
    let safeTop = Double(screen.safeAreaInsets.top)
    var notchWidth = 0.0
    if safeTop > 0 {
      notchWidth = 200.0
      if let left = screen.auxiliaryTopLeftArea, let right = screen.auxiliaryTopRightArea {
        let gap = Double(right.minX - left.maxX)
        if gap > 40 && gap < Double(screen.frame.width) * 0.6 {
          notchWidth = gap
        }
      }
    }
    return [
      "fullscreen": true,
      "notchHeight": safeTop,
      "notchWidth": notchWidth,
    ]
  }

  func windowDidBecomeKey(_ notification: Notification) {
    guard let win = notification.object as? NSWindow else { return }
    win.acceptsMouseMovedEvents = true
    if let vc = win.contentViewController as? FlutterViewController, vc.attached() {
      focusFlutterKeyboard(in: win, root: vc.view)
      refreshMouseTrackingRecursive(vc.view)
      notifyEngineWindowKey(viewIdentifier: vc.viewIdentifier, becameKey: true)
    }
    if win === sessionWindow {
      startSystemKeyTap()
      channel.invokeMethod("onSessionWindowFocusChanged", arguments: ["focused": true])
    }
  }

  func windowDidResignKey(_ notification: Notification) {
    guard let win = notification.object as? NSWindow else { return }
    if let vc = win.contentViewController as? FlutterViewController, vc.attached() {
      notifyEngineWindowKey(viewIdentifier: vc.viewIdentifier, becameKey: false)
    }
    if win === sessionWindow {
      if notchFullscreenActive {
        NSApp.presentationOptions = []
      }
      stopSystemKeyTap()
      suspendPointer()
      channel.invokeMethod("onSessionWindowFocusChanged", arguments: ["focused": false])
    }
  }

  func windowWillClose(_ notification: Notification) {
    if let win = notification.object as? NSWindow, win === aboutWindow {
      let id = (win.contentViewController as? FlutterViewController)?.viewIdentifier
      aboutWindow = nil
      detachViewController(from: win)
      channel.invokeMethod("onAboutWindowClosed", arguments: id)
      return
    }
    guard let win = notification.object as? NSWindow, win === fileTransferWindow else { return }
    fileTransferWindow = nil
    detachViewController(from: win)
    channel.invokeMethod("onFileTransferWindowCloseRequested", arguments: nil)
  }

  private func setSessionFullscreen(enabled: Bool) {
    guard let win = sessionWindow else { return }
    let isFull = win.styleMask.contains(.fullScreen)
    if isFull != enabled {
      win.toggleFullScreen(nil)
    }
  }

  func window(
    _ window: NSWindow,
    willUseFullScreenPresentationOptions proposedOptions: NSApplication.PresentationOptions
  ) -> NSApplication.PresentationOptions {
    if window === sessionWindow {
      return [.fullScreen, .autoHideMenuBar, .autoHideDock]
    }
    return proposedOptions
  }

  func window(_ window: NSWindow, willUseFullScreenContentSize proposedSize: NSSize) -> NSSize {
    if window === sessionWindow, let screen = window.screen ?? NSScreen.main {
      return screen.frame.size
    }
    return proposedSize
  }

  func windowShouldClose(_ sender: NSWindow) -> Bool {
    if sender === sessionWindow {
      setSystemKeyCapture(false)
      unlockPointer()
      DispatchQueue.main.async { [weak self] in
        self?.channel.invokeMethod("onSessionWindowCloseRequested", arguments: nil)
      }
      return false
    }
    return true
  }

  private func ensureNotchBarPanel() -> FullscreenNotchBarPanel {
    if let existing = notchBarPanel { return existing }
    let panel = FullscreenNotchBarPanel()
    panel.onSelectDisplay = { [weak self] displayId in
      self?.channel.invokeMethod("onNotchBarSelectDisplay", arguments: ["displayId": displayId])
    }
    notchBarPanel = panel
    return panel
  }

  private func hideNotchBar() {
    notchBarPanel?.orderOut(nil)
  }

  private func syncNotchBarVisibility() {
    guard let win = sessionWindow,
          win.styleMask.contains(.fullScreen),
          win.isOnActiveSpace,
          let screen = win.screen ?? NSScreen.main,
          screen.safeAreaInsets.top > 0 else {
      hideNotchBar()
      return
    }
    let panel = ensureNotchBarPanel()
    panel.layoutForScreen(screen, sessionWindow: win)
    if let args = lastNotchBarArgs {
      panel.update(args: args)
    }
    panel.orderFrontRegardless()
  }

  func windowWillEnterFullScreen(_ notification: Notification) {
    if let win = sessionWindow, notification.object as? NSWindow === win {
      preFullscreenFrame = win.frame
    }
  }

  func windowDidEnterFullScreen(_ notification: Notification) {
    if let win = notification.object as? NSWindow, win === sessionWindow {
      NSApp.activate(ignoringOtherApps: true)
      win.makeKeyAndOrderFront(nil)
      rearmSessionHoverTracking()
      syncNotchBarVisibility()
      DispatchQueue.main.asyncAfter(deadline: .now() + 0.08) { [weak self] in
        self?.rearmSessionHoverTracking()
        self?.syncNotchBarVisibility()
      }
      DispatchQueue.main.asyncAfter(deadline: .now() + 0.25) { [weak self] in
        self?.rearmSessionHoverTracking()
        self?.syncNotchBarVisibility()
      }
      channel.invokeMethod(
        "onSessionFullscreenChanged",
        arguments: fullscreenNotchPayload(for: win, fullscreen: true)
      )
    }
  }

  func windowWillExitFullScreen(_ notification: Notification) {
    if let win = notification.object as? NSWindow, win === sessionWindow {
      hideNotchBar()
    }
  }

  func windowDidExitFullScreen(_ notification: Notification) {
    if let win = notification.object as? NSWindow, win === sessionWindow {
      hideNotchBar()
      preFullscreenFrame = nil
      rearmSessionHoverTracking()
      channel.invokeMethod(
        "onSessionFullscreenChanged",
        arguments: fullscreenNotchPayload(for: win, fullscreen: false)
      )
    }
  }

  func windowDidResize(_ notification: Notification) {
    if let win = notification.object as? NSWindow, win === sessionWindow, win.styleMask.contains(.fullScreen) {
      rearmSessionHoverTracking()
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

  func windowWillStartLiveResize(_ notification: Notification) {
    guard let win = notification.object as? NSWindow, win === sessionWindow else { return }
    resizeStart = win.frame.size
    resizeFromHeight = nil
  }

  func windowDidEndLiveResize(_ notification: Notification) {
    guard let win = notification.object as? NSWindow, win === sessionWindow else { return }
    resizeStart = nil
    resizeFromHeight = nil
  }

  func windowWillResize(_ sender: NSWindow, to proposed: NSSize) -> NSSize {
    guard sender === sessionWindow, sender.inLiveResize, resizeAspect > 0,
          savedNormalFrame == nil, !sender.styleMask.contains(.fullScreen),
          lockWindowAspect || NSEvent.modifierFlags.contains(.shift) else { return proposed }
    let start = resizeStart ?? sender.frame.size
    if resizeFromHeight == nil {
      guard proposed != start else { return proposed }
      resizeFromHeight = abs(proposed.height - start.height) * resizeAspect >
        abs(proposed.width - start.width)
    }
    let desired = resizeFromHeight == true ? (proposed.height - resizeChrome) * resizeAspect : proposed.width
    let scale = max(1, sender.backingScaleFactor)
    let width = max(desired, sender.minSize.width, (sender.minSize.height - resizeChrome) * resizeAspect)
    return NSSize(width: (width * scale).rounded() / scale,
                  height: ((width / resizeAspect + resizeChrome) * scale).rounded() / scale)
  }

  private func fitWindowToRemoteAspect(
    videoWidth: Int,
    videoHeight: Int,
    topChromeHeight: CGFloat,
    saveRestoreFrame: Bool,
    nativeSize: Bool
  ) {
    guard videoWidth > 0, videoHeight > 0, let win = activeSessionTargetWindow else { return }
    if win.inLiveResize || win.styleMask.contains(.fullScreen) || (!nativeSize && win.isZoomed) || savedNormalFrame != nil {
      return
    }
    if !nativeSize && win === sessionWindow && userFrameRestored {
      return
    }
    if saveRestoreFrame && sessionWindow == nil && savedPreSessionFrame == nil {
      savedPreSessionFrame = win.frame
      savedPreSessionMinSize = win.minSize
    }
    let visible = (win.screen ?? NSScreen.main)?.visibleFrame
      ?? NSRect(x: 0, y: 0, width: 1440, height: 900)
    let chrome = max(0, topChromeHeight)
    let fraction: CGFloat = nativeSize ? 1 : 0.90
    let maxVideoW = max(320, floor(visible.width * fraction))
    let maxVideoH = max(240, floor(visible.height * fraction - chrome))
    let aspect = CGFloat(videoWidth) / CGFloat(videoHeight)
    let backingScale = max(win.backingScaleFactor, 1.0)
    let naturalW = CGFloat(videoWidth) / backingScale

    var targetVideoW = naturalW
    if !nativeSize && aspect >= 1.0 {
      targetVideoW = max(targetVideoW, min(780, maxVideoW))
    }
    targetVideoW = min(targetVideoW, maxVideoW)
    var targetVideoH = targetVideoW / aspect
    if targetVideoH > maxVideoH {
      targetVideoH = maxVideoH
      targetVideoW = targetVideoH * aspect
    }

    let finalW = max(320, round(targetVideoW * backingScale) / backingScale)
    let finalH = max(240, round(targetVideoH * backingScale) / backingScale + chrome)
    if nativeSize { userFrameRestored = true }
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
