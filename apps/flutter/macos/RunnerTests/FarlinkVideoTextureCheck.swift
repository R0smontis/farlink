// SPDX-License-Identifier: GPL-3.0-only
// Off-screen checks. Never capture a display or interact with the user.
import Cocoa
import CoreVideo
import FlutterMacOS
import Metal

private final class Registry: NSObject, FlutterTextureRegistry {
  var wakes = 0
  func register(_ texture: FlutterTexture) -> Int64 { 41 }
  func unregisterTexture(_ textureId: Int64) {}
  func textureFrameAvailable(_ textureId: Int64) { wakes += 1 }
}

@main
enum FarlinkVideoTextureCheck {
  static func image(_ format: OSType, width: Int, height: Int) -> CVPixelBuffer {
    var buffer: CVPixelBuffer?
    let attrs: [CFString: Any] = [
      kCVPixelBufferIOSurfacePropertiesKey: [:],
      kCVPixelBufferMetalCompatibilityKey: true
    ]
    let result = CVPixelBufferCreate(nil, width, height, format, attrs as CFDictionary, &buffer)
    precondition(result == kCVReturnSuccess)
    return buffer!
  }

  static func submit(_ picture: CVPixelBuffer, to texture: FarlinkVideoTexture) {
    texture.submitNativePixelBuffer(Unmanaged.passUnretained(picture).toOpaque())
  }

  @MainActor static func main() {
    _ = NSApplication.shared
    let registry = Registry()
    let video = FarlinkVideoTexture(registry: registry)
    video.activate(41)
    let first = image(kCVPixelFormatType_32BGRA, width: 64, height: 48)
    let last = image(kCVPixelFormatType_32BGRA, width: 48, height: 64)
    video.setSource(android: true, fps: 120)
    submit(first, to: video)
    // An update can freeze the current image without draining the renderer
    // or reading a texture belonging to another session.
    precondition(video.captureJPEG(textureId: 42, maxWidth: 32, maxHeight: 32) == nil)
    let still = video.captureJPEG(textureId: 41, maxWidth: 32, maxHeight: 32)
    precondition(still?.width == 32 && still?.height == 24)
    precondition(still?.bytes.starts(with: [0xff, 0xd8]) == true)
    precondition(video.copyPixelBuffer()?.takeRetainedValue() === first)
    video.setSource(android: false, fps: 120)
    let view = FarlinkMetalView(id: 21, texture: video, sdr: true)
    let hdr = FarlinkMetalView(id: 22, texture: video, sdr: false)
    precondition(view.output.pixelFormat == .bgra8Unorm && !view.output.wantsExtendedDynamicRangeContent)
    precondition(hdr.output.pixelFormat == .rgba16Float && hdr.output.wantsExtendedDynamicRangeContent)
    precondition(view.hitTest(.zero) == nil && hdr.hitTest(.zero) == nil)
    let window = NSWindow(contentRect: NSRect(x: 10, y: 10, width: 128, height: 96),
                          styleMask: [.borderless], backing: .buffered, defer: false)
    window.isReleasedWhenClosed = false
    window.contentView = view
    view.layoutSubtreeIfNeeded()
    let status = video.syncSurface(viewID: 21)
    precondition(video.syncSurface(viewID: 22) == 0)
    video.setSource(android: true, fps: 120)
    submit(last, to: video)
    if status >= 0, window.screen != nil, view.output.device != nil {
      precondition(view.output.drawableSize.width > 0)
      // A native surface has ownership. Flutter cannot drain these frames.
      precondition(video.copyPixelBuffer()?.takeRetainedValue() !== last)
    }
    window.contentView = nil
    precondition(video.syncSurface(viewID: 21) == 0)
    // Even a paused stream must display its latest image after fallback.
    precondition(video.copyPixelBuffer()?.takeRetainedValue() === last)
    let nv12 = image(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange, width: 48, height: 64)
    window.contentView = view
    _ = video.syncSurface(viewID: 21)
    submit(nv12, to: video)
    window.contentView = nil
    precondition(video.copyPixelBuffer()?.takeRetainedValue() === nv12)
    precondition(video.deactivate() == 41)
    precondition(video.captureJPEG(textureId: 41, maxWidth: 32, maxHeight: 32) == nil)
    submit(last, to: video)
    precondition(video.copyPixelBuffer() == nil)
    video.releaseRetired()
    window.close()
    print("PASS: macOS SDR/HDR plane handoff, static-image fallback, rotation and teardown")
  }
}
