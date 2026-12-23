// The app, alias and their localized labels are real Finder items. Paint only
// the static artwork, in Finder points. No GUI session is required on the runner.
import AppKit

let folder = URL(fileURLWithPath: CommandLine.arguments[1], isDirectory: true)
let width = 620, height = 360
let ink = NSColor(srgbRed: 0.055, green: 0.092, blue: 0.16, alpha: 1)
let blue = NSColor(srgbRed: 0.03, green: 0.39, blue: 0.94, alpha: 1)
let cyan = NSColor(srgbRed: 0, green: 0.74, blue: 0.9, alpha: 1)
func point(_ x: CGFloat, _ y: CGFloat) -> NSPoint { NSPoint(x: x, y: CGFloat(height) - y) }
func line(_ path: NSBezierPath, _ color: NSColor, _ weight: CGFloat) {
    color.setStroke()
    path.lineCapStyle = .round
    path.lineJoinStyle = .round
    path.lineWidth = weight
    path.stroke()
}
func centered(_ text: String, _ size: CGFloat, _ weight: NSFont.Weight, _ color: NSColor, _ y: CGFloat) {
    let string = NSAttributedString(string: text, attributes: [
        .font: NSFont.systemFont(ofSize: size, weight: weight), .foregroundColor: color,
    ])
    let bounds = string.size()
    string.draw(at: point(round((CGFloat(width) - bounds.width) / 2), round(y + bounds.height / 2)))
}
func draw() {
    let bounds = NSRect(x: 0, y: 0, width: width, height: height)
    NSGradient(starting: .white, ending: NSColor(srgbRed: 0.945, green: 0.969, blue: 1, alpha: 1))!
        .draw(in: bounds, angle: -90)
    centered("Farlink", 46, .bold, ink, 58)
    centered("将 Farlink 拖到「应用程序」即可安装", 16, .regular,
             NSColor(srgbRed: 0.32, green: 0.39, blue: 0.48, alpha: 1), 107)

    // Leave the two 128pt icon bounds and the entire label row clear.
    let arrow = NSBezierPath()
    arrow.move(to: point(228, 219))
    arrow.curve(to: point(391, 219), controlPoint1: point(298, 187), controlPoint2: point(307, 184))
    arrow.move(to: point(381, 204))
    arrow.line(to: point(393, 220))
    arrow.line(to: point(372, 222))
    line(arrow, blue, 4.6)
    let spark = NSBezierPath()
    for (x, y, endX, endY) in [(525, 145, 528, 131), (541, 152, 555, 138), (550, 166, 566, 164)] {
        spark.move(to: point(CGFloat(x), CGFloat(y)))
        spark.line(to: point(CGFloat(endX), CGFloat(endY)))
    }
    line(spark, cyan, 3.2)
    let cursor = NSBezierPath()
    cursor.move(to: point(77, 134))
    cursor.line(to: point(84, 159))
    cursor.line(to: point(60, 148))
    cursor.line(to: point(71, 145))
    cursor.close()
    NSGradient(starting: cyan, ending: blue)!.draw(in: cursor, angle: -55)
}
for scale in [1, 2] {
    let rep = NSBitmapImageRep(bitmapDataPlanes: nil, pixelsWide: width * scale, pixelsHigh: height * scale,
        bitsPerSample: 8, samplesPerPixel: 4, hasAlpha: true, isPlanar: false,
        colorSpaceName: .deviceRGB, bytesPerRow: 0, bitsPerPixel: 0)!
    rep.size = NSSize(width: width, height: height)
    NSGraphicsContext.saveGraphicsState()
    NSGraphicsContext.current = NSGraphicsContext(bitmapImageRep: rep)!
    draw()
    NSGraphicsContext.restoreGraphicsState()
    let name = scale == 1 ? "background.png" : "background@2x.png"
    try rep.representation(using: .png, properties: [:])!.write(to: folder.appendingPathComponent(name))
}
