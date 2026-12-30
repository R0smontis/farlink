// SPDX-License-Identifier: GPL-3.0-only
import Cocoa
import CoreImage
import CoreVideo
import FlutterMacOS
import ImageIO
import Metal
import QuartzCore

// The core hands off SDR 4:4:4 as a color-converted BGRA IOSurface. Only
// the 10-bit HDR path needs BT.2020 NCL / ST 2084 decoding and tone mapping.
private final class FarlinkMetalRenderer {
  private static let shader = """
    #include <metal_stdlib>
    using namespace metal;
    struct Vertex { float4 pos [[position]]; float2 uv; };
    vertex Vertex fullScreen(uint id [[vertex_id]]) {
      float2 uv = float2((id << 1) & 2, id & 2);
      return {float4(uv * float2(2,-2) + float2(-1,1), 0, 1), uv};
    }
    fragment half4 copySDR(Vertex v [[stage_in]], texture2d<half> bgra [[texture(0)]]) {
      constexpr sampler filter(coord::normalized, address::clamp_to_edge, filter::linear);
      return half4(bgra.sample(filter, v.uv).rgb, 1);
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
  private let sdr: MTLRenderPipelineState?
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
    desc.fragmentFunction = library.makeFunction(name: "copySDR")
    desc.colorAttachments[0].pixelFormat = .bgra8Unorm
    sdr = try? gpu.makeRenderPipelineState(descriptor: desc)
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
    let rgb = CVPixelBufferGetPixelFormatType(image) == kCVPixelFormatType_32BGRA
    guard let pipeline = rgb ? sdr : hdr,
          let yRef = plane(image, 0, rgb ? .bgra8Unorm : .r16Unorm),
          let y = CVMetalTextureGetTexture(yRef),
          let buffer = queue.makeCommandBuffer() else { finished(false); return }
    let uvRef = rgb ? nil : plane(image, 1, .rg16Unorm)
    let uv = uvRef.flatMap(CVMetalTextureGetTexture)
    guard rgb || uv != nil else { finished(false); return }
    let pass = MTLRenderPassDescriptor()
    pass.colorAttachments[0].texture = drawable.texture
    pass.colorAttachments[0].loadAction = .dontCare
    pass.colorAttachments[0].storeAction = .store
    guard let encoder = buffer.makeRenderCommandEncoder(descriptor: pass) else { finished(false); return }
    let format = CVPixelBufferGetPixelFormatType(image)
    let full = format == kCVPixelFormatType_444YpCbCr10BiPlanarFullRange ||
               format == kCVPixelFormatType_420YpCbCr10BiPlanarFullRange
    var params = SIMD2<Float>(full ? 1 : 0, max(1, headroom))
    encoder.setRenderPipelineState(pipeline)
    encoder.setFragmentTexture(y, index: 0)
    if !rgb {
      encoder.setFragmentTexture(uv, index: 1)
      encoder.setFragmentBytes(&params, length: MemoryLayout<SIMD2<Float>>.size, index: 0)
    }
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
final class FarlinkMetalView: NSView {
  let id: Int64
  let output = CAMetalLayer()
  private weak var texture: FarlinkVideoTexture?

  let sdr: Bool

  init(id: Int64, texture: FarlinkVideoTexture?, sdr: Bool) {
    self.sdr = sdr
    self.id = id
    self.texture = texture
    super.init(frame: .zero)
    output.device = MTLCreateSystemDefaultDevice()
    output.pixelFormat = sdr ? .bgra8Unorm : .rgba16Float
    output.colorspace = CGColorSpace(name: sdr ? CGColorSpace.sRGB : CGColorSpace.extendedLinearSRGB)
    output.wantsExtendedDynamicRangeContent = !sdr
    if sdr {
      wantsLayer = true
      layerContentsRedrawPolicy = .never
      output.isOpaque = true
      output.autoresizingMask = [.layerWidthSizable, .layerHeightSizable]
      output.frame = bounds
      layer?.addSublayer(output)
    } else {
      layer = output
      wantsLayer = true
    }
  }

  required init?(coder: NSCoder) { return nil }
  override func hitTest(_ point: NSPoint) -> NSView? { nil }

  override func viewDidMoveToWindow() {
    super.viewDidMoveToWindow()
    if window == nil { texture?.detachSurface(self) }
    else { texture?.attachSurface(self) }
  }

  override func layout() {
    super.layout()
    _ = texture?.syncSurface(viewID: id)
  }

  override func viewDidChangeBackingProperties() {
    super.viewDidChangeBackingProperties()
    _ = texture?.syncSurface(viewID: id)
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
  private let surfaceLock = NSLock()
  private let surfaceQueue = DispatchQueue(label: "cn.farlink.video.surface", qos: .userInteractive)
  private var surfaceFrames = FarlinkFramePacer<CVPixelBuffer>()
  private var presentations = FarlinkSurfaceStats()
  private var surfaceScheduled = false
  private var surfaceLayer: CAMetalLayer?
  private weak var surfaceView: FarlinkMetalView?
  private var surfaceHeadroom: Float = 1
  private var layerUsesSDR = false
  private var surfaceStatus = 0
  private var surfaceFailures = 0
  private lazy var renderer = FarlinkMetalRenderer()
  private let surfaceSlots = DispatchSemaphore(value: 2)

  fileprivate func attachSurface(_ view: FarlinkMetalView) {
    guard surfaceView !== view else { return }
    surfaceView = view
    // Compile once on the render queue. Reparenting the view when Flutter
    // repaints a toolbar must not reschedule compilation or flush the stream.
    surfaceQueue.async { [weak self] in _ = self?.renderer }
    _ = syncSurface(viewID: view.id)
  }

  fileprivate func detachSurface(_ view: FarlinkMetalView) {
    guard surfaceView === view else { return }
    surfaceView = nil
    surfaceLock.lock()
    surfaceLayer = nil
    var wake = false
    if layerUsesSDR, let frame = surfaceFrames.latest,
       CVPixelBufferGetPixelFormatType(frame) == kCVPixelFormatType_32BGRA {
      // A paused desktop can have no future frame to prime the fallback.
      wake = mailbox.publish(frame, layout: FarlinkFrameLayout(frame))
      surfaceFrames.reset()
    } else {
      surfaceFrames.discardPending()
    }
    layerUsesSDR = false
    surfaceStatus = 0
    surfaceLock.unlock()
    if wake { notifyVideoFrame() }
  }

  // Main thread only. Platform-view creation precedes attachment and layout.
  // Never acknowledge an old view while its replacement is mounting.
  func syncSurface(viewID: Int64) -> Int {
    guard let view = surfaceView, view.id == viewID, let window = view.window,
          let screen = window.screen, !view.bounds.isEmpty else { return 0 }
    let layer = view.output
    guard layer.device != nil, view.sdr || screen.maximumPotentialExtendedDynamicRangeColorComponentValue > 1 else {
      return -1
    }
    let size = view.convertToBacking(view.bounds).integral.size
    let resized = layer.drawableSize != size
    if resized {
      CATransaction.begin()
      CATransaction.setDisableActions(true)
      if view.sdr { layer.frame = view.bounds }
      layer.drawableSize = size
      CATransaction.commit()
    }
    let headroom = view.sdr ? 1 : Float(screen.maximumExtendedDynamicRangeColorComponentValue)
    surfaceLock.lock()
    defer { surfaceLock.unlock() }
    let replaced = surfaceLayer !== layer
    if replaced {
      surfaceLayer = layer
      presentations = FarlinkSurfaceStats()
      layerUsesSDR = view.sdr
      if layerUsesSDR, surfaceFrames.latest == nil, let image = mailbox.snapshot(),
         CVPixelBufferGetPixelFormatType(image) == kCVPixelFormatType_32BGRA {
        surfaceFrames.push(image, layout: FarlinkFrameLayout(image), at: ProcessInfo.processInfo.systemUptime)
        mailbox.clearPending()
      }
      surfaceStatus = 0
      surfaceFailures = 0
    }
    // Repaint a still image on attach, resize or a change in EDR headroom.
    let redraw = replaced || resized || headroom != surfaceHeadroom || surfaceStatus == 0
    surfaceHeadroom = headroom
    if redraw { surfaceFrames.redrawIfIdle() }
    scheduleSurface()
    return surfaceStatus
  }

  private func submitHdr(_ image: CVPixelBuffer) {
    surfaceLock.lock()
    if surfaceFrames.latest == nil { mailbox.clearPending() }
    surfaceFrames.push(image, layout: FarlinkFrameLayout(image), at: ProcessInfo.processInfo.systemUptime)
    scheduleSurface()
    surfaceLock.unlock()
  }

  // Switching HDR/SDR changes the AppKit view and decoded format independently.
  // Never encode a frame into a drawable with the previous pixel format.
  private var hasMatchingFrame: Bool {
    guard surfaceFrames.hasPending, let frame = surfaceFrames.latest else { return false }
    return layerUsesSDR == (CVPixelBufferGetPixelFormatType(frame) == kCVPixelFormatType_32BGRA)
  }

  // Called under surfaceLock. Coalesce queued frames, never wait for a drawable
  // or compile shaders on the decode or Flutter platform thread.
  private func scheduleSurface() {
    guard !surfaceScheduled, surfaceLayer != nil, hasMatchingFrame else { return }
    surfaceScheduled = true
    surfaceQueue.async { [weak self] in autoreleasepool { self?.displaySurface() } }
  }

  private func displaySurface() {
    surfaceSlots.wait()
    surfaceLock.lock()
    let layer = surfaceLayer
    surfaceLock.unlock()
    // Select the picture after Metal backpressure and shader compilation.
    // Neither wait holds surfaceLock or pins an increasingly stale picture.
    let renderer = self.renderer
    let drawable = layer?.nextDrawable()
    surfaceLock.lock()
    surfaceScheduled = false
    guard let layer, surfaceLayer === layer, hasMatchingFrame else {
      scheduleSurface()
      surfaceLock.unlock()
      surfaceSlots.signal()
      return
    }
    let counter = surfaceFrames.hasFreshPicture ? presentations : nil
    guard let renderer, let drawable,
          let image = surfaceFrames.pull(at: ProcessInfo.processInfo.systemUptime) else {
      // Do not count an unavailable drawable as a rendered picture. Leave
      // its latest image available for the next submission or layout probe.
      surfaceFailures += 1
      if renderer == nil || surfaceFailures >= 3 { surfaceStatus = -1 }
      surfaceLock.unlock()
      surfaceSlots.signal()
      return
    }
    let headroom = surfaceHeadroom
    scheduleSurface()
    surfaceLock.unlock()
    let finished: (Bool) -> Void = { [self] success in
      surfaceLock.lock()
      // A completed present on the currently attached layer is authoritative;
      // composited drawables need not provide a presentation timestamp.
      if surfaceLayer === layer {
        surfaceFailures = success ? 0 : surfaceFailures + 1
        if success { surfaceStatus = 1 }
        else if surfaceFailures >= 3 { surfaceStatus = -1 }
      }
      surfaceLock.unlock()
      surfaceSlots.signal()
    }
    if let counter {
      drawable.addPresentedHandler { counter.record($0.presentedTime) }
    }
    renderer.draw(image, drawable: drawable, headroom: headroom, finished: finished)
  }

  private weak var registry: FlutterTextureRegistry?

  var textureId: Int64? { mailbox.registeredID }

  func setSource(android: Bool, fps: Int) {
    surfaceLock.lock()
    defer { surfaceLock.unlock() }
    surfaceFrames.setSource(android: android, fps: fps)
    mailbox.setSource(android: android, fps: fps)
  }

  func pullStats() -> [String: Any]? {
    let now = ProcessInfo.processInfo.systemUptime
    surfaceLock.lock()
    defer { surfaceLock.unlock() }
    if surfaceFrames.latest == nil { return mailbox.sample(at: now) }
    guard var sample = surfaceFrames.sample(at: now) else { return nil }
    sample["presentedFps"] = presentations.sample(at: now)
    return sample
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
    if let surfaceView { detachSurface(surfaceView) }
    surfaceLock.lock()
    surfaceFrames.reset()
    presentations = FarlinkSurfaceStats()
    surfaceLock.unlock()
    return mailbox.deactivate()
  }

  func releaseRetired() {
    mailbox.releaseRetired()
  }

  private func publish(_ buffer: CVPixelBuffer) {
    surfaceLock.lock()
    if layerUsesSDR && CVPixelBufferGetPixelFormatType(buffer) == kCVPixelFormatType_32BGRA {
      surfaceFrames.push(buffer, layout: FarlinkFrameLayout(buffer), at: ProcessInfo.processInfo.systemUptime)
      scheduleSurface()
      surfaceLock.unlock()
      return
    }
    if surfaceFrames.latest != nil {
      surfaceFrames.reset()
      presentations = FarlinkSurfaceStats()
    }
    let wake = mailbox.publish(buffer, layout: FarlinkFrameLayout(buffer))
    surfaceLock.unlock()
    if wake { notifyVideoFrame() }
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
  // A Metal plane owns its own newest picture. The Flutter mailbox may
  // still hold the last image from before the format switch.
  func captureJPEG(textureId: Int64, maxWidth: Int, maxHeight: Int)
    -> (bytes: Data, width: Int, height: Int)? {
    guard mailbox.registeredID == textureId else { return nil }
    surfaceLock.lock()
    let frame = surfaceFrames.latest ?? mailbox.snapshot()
    let hdr = surfaceFrames.latest.map {
      CVPixelBufferGetPixelFormatType($0) != kCVPixelFormatType_32BGRA
    } ?? false
    surfaceLock.unlock()
    guard let frame else { return nil }

    let w = CVPixelBufferGetWidth(frame), h = CVPixelBufferGetHeight(frame)
    guard w > 0, h > 0, let sRGB = CGColorSpace(name: CGColorSpace.sRGB) else { return nil }
    let scale = min(1, Double(maxWidth) / Double(w), Double(maxHeight) / Double(h))
    let width = max(1, Int((Double(w) * scale).rounded()))
    let height = max(1, Int((Double(h) * scale).rounded()))

    var options: [CIImageOption: Any] = [:]
    if hdr {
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
