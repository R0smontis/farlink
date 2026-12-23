// Run from the repository root on macOS: xcrun swift scripts/generate-app-icons.swift
// AppKit rasterizes the supplied SVG directly at each target scale.
import AppKit

let fm = FileManager.default
let resources = "apps/desktop/resources"
let flutter = "apps/flutter"
let source = try Data(contentsOf: URL(fileURLWithPath: "\(resources)/branding/farlink.svg"))
guard let mark = NSImage(data: source) else { fatalError("Invalid Farlink SVG") }
let temp = fm.temporaryDirectory.appendingPathComponent(UUID().uuidString + ".iconset")
try fm.createDirectory(at: temp, withIntermediateDirectories: true)
defer { try? fm.removeItem(at: temp) }

func save(_ data: Data, _ path: String) throws {
    let url = URL(fileURLWithPath: path)
    try fm.createDirectory(at: url.deletingLastPathComponent(), withIntermediateDirectories: true)
    try data.write(to: url, options: .atomic)
}

enum Style { case transparent, mac, ios, adaptive }
func png(_ pixels: Int, _ style: Style = .transparent) -> Data {
    let opaque = style == .ios
    let alpha: CGImageAlphaInfo = opaque ? .noneSkipLast : .premultipliedLast
    let bitmap = CGContext(data: nil, width: pixels, height: pixels, bitsPerComponent: 8,
        bytesPerRow: 0, space: CGColorSpace(name: CGColorSpace.sRGB)!, bitmapInfo: alpha.rawValue)!
    NSGraphicsContext.saveGraphicsState()
    defer { NSGraphicsContext.restoreGraphicsState() }
    let context = NSGraphicsContext(cgContext: bitmap, flipped: false)
    NSGraphicsContext.current = context
    context.imageInterpolation = .high
    let n = CGFloat(pixels)
    let bounds = NSRect(x: 0, y: 0, width: n, height: n)
    var inset: CGFloat = 0
    switch style {
    case .mac:
        NSColor.white.setFill()
        let padding = (n * 0.098).rounded()
        NSBezierPath(roundedRect: bounds.insetBy(dx: padding, dy: padding),
                     xRadius: n * 0.18, yRadius: n * 0.18).fill()
        inset = n * 0.11
    case .ios:
        NSColor.white.setFill()
        bounds.fill()
        inset = n * 0.045
    case .adaptive: inset = n * 0.15
    case .transparent: break
    }
    mark.draw(in: bounds.insetBy(dx: inset, dy: inset))
    let data = NSMutableData()
    let destination = CGImageDestinationCreateWithData(data, "public.png" as CFString, 1, nil)!
    CGImageDestinationAddImage(destination, bitmap.makeImage()!, nil)
    precondition(CGImageDestinationFinalize(destination))
    return data as Data
}

try save(png(256), "\(flutter)/assets/app_icon.png")
for scale in 1...2 {
    try save(png(22 * scale), "\(flutter)/macos/Runner/Assets.xcassets/StatusMark.imageset/mark@\(scale)x.png")
}
for side in [16, 24, 32, 48, 64, 96, 128, 256, 512] {
    try save(png(side), "\(resources)/linux/farlink_\(side)x\(side).png")
}
for (platform, style) in [("macos", Style.mac), ("ios", .ios)] {
    let folder = "\(flutter)/\(platform)/Runner/Assets.xcassets/AppIcon.appiconset"
    struct Catalog: Decodable {
        struct Entry: Decodable { let size, scale, filename: String }
        let images: [Entry]
    }
    let input = try Data(contentsOf: URL(fileURLWithPath: "\(folder)/Contents.json"))
    for entry in try JSONDecoder().decode(Catalog.self, from: input).images {
        let points = Double(entry.size.split(separator: "x")[0])!
        let pixels = Int(points * Double(entry.scale.dropLast())!)
        let data = png(pixels, style)
        try save(data, "\(folder)/\(entry.filename)")
        if platform == "macos" {
            let suffix = entry.scale == "1x" ? "" : "@2x"
            try save(data, temp.path + "/icon_\(entry.size)\(suffix).png")
        }
    }
}
let convert = Process()
convert.executableURL = URL(fileURLWithPath: "/usr/bin/iconutil")
convert.arguments = ["-c", "icns", temp.path, "-o", "\(resources)/macos/farlink.icns"]
try convert.run()
convert.waitUntilExit()
precondition(convert.terminationStatus == 0, "iconutil failed")

let android = "\(flutter)/android/app/src/main/res"
for (dpi, side) in [("m", 48), ("h", 72), ("xh", 96), ("xxh", 144), ("xxxh", 192)] {
    try save(png(side), "\(android)/mipmap-\(dpi)dpi/ic_launcher.png")
    try save(png(side * 108 / 48, .adaptive), "\(android)/drawable-\(dpi)dpi/farlink_foreground.png")
}

// Modern Windows accepts PNG payloads in ICO. Store the small sizes too so
// the taskbar and title bar don't have to resample a single 256px raster.
extension Data {
    mutating func le<T: FixedWidthInteger>(_ value: T) {
        Swift.withUnsafeBytes(of: value.littleEndian) { append(contentsOf: $0) }
    }
}
let sizes = [16, 20, 24, 32, 40, 48, 64, 96, 128, 256]
var ico = Data([0, 0, 1, 0, UInt8(sizes.count), 0])
var images = Data()
for side in sizes {
    let data = png(side)
    let dimension = UInt8(truncatingIfNeeded: side)
    ico.append(contentsOf: [dimension, dimension, 0, 0, 1, 0, 32, 0])
    ico.le(UInt32(data.count))
    ico.le(UInt32(6 + 16 * sizes.count + images.count))
    images.append(data)
}
ico.append(images)
try save(ico, "\(flutter)/windows/runner/resources/app_icon.ico")
try save(ico, "\(resources)/windows/farlink.ico")
