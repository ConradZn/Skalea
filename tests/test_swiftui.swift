// Runs the patches of sequoia/swiftui.py on the SwiftUI of this process only and
// composites the result with an off-screen CARenderer. Needs macOS 15.8.2 (24H232).
// The scale is the one of the display. No window is ever ordered in.
//   python3 -I tests/swiftui_bytes.py
//   swiftc -O -Xcc -Ibuild -import-objc-header tests/test_swiftui.h tests/test_swiftui.swift -o build/test_swiftui
//   build/test_swiftui
import AppKit
import Metal
import SwiftUI

setvbuf(stdout, nil, _IONBF, 0)
NSApplication.shared.setActivationPolicy(.prohibited)
let scale = NSScreen.main!.backingScaleFactor
let device = MTLCreateSystemDefaultDevice()!
let queue = device.makeCommandQueue()!

func check(_ ok: Bool, _ what: String) {
    print(ok ? "[PASS]" : "[FAIL]", what)
    if !ok { exit(1) }
}

// The green channel of the layer, in a tree scaled like the one of a window, moved by
// "shift" pixels, with "zoom" as a transform inside.
func composite(_ layer: CALayer, _ w: Int, _ h: Int, shift: CGFloat, zoom: CGFloat = 1) -> [UInt8] {
    let d = MTLTextureDescriptor.texture2DDescriptor(pixelFormat: .bgra8Unorm, width: w, height: h, mipmapped: false)
    d.usage = [.renderTarget, .shaderRead]
    d.storageMode = .managed
    let texture = device.makeTexture(descriptor: d)!
    let root = CALayer(), points = CALayer()
    CATransaction.begin()
    CATransaction.setDisableActions(true)
    root.frame = CGRect(x: 0, y: 0, width: w, height: h)
    root.backgroundColor = CGColor(gray: 1, alpha: 1)
    points.anchorPoint = .zero
    points.position = CGPoint(x: shift, y: shift)
    points.transform = CATransform3DMakeScale(scale * zoom, scale * zoom, 1)
    root.addSublayer(points)
    let parent = layer.superlayer
    points.addSublayer(layer)
    let renderer = CARenderer(mtlTexture: texture, options: [kCARendererMetalCommandQueue: queue])
    renderer.layer = root
    renderer.bounds = root.frame
    CATransaction.commit()
    CATransaction.flush()
    renderer.beginFrame(atTime: CACurrentMediaTime(), timeStamp: nil)
    renderer.addUpdate(renderer.bounds)
    renderer.render()
    renderer.endFrame()
    let buffer = queue.makeCommandBuffer()!, blit = buffer.makeBlitCommandEncoder()!
    blit.synchronize(resource: texture)
    blit.endEncoding()
    buffer.commit()
    buffer.waitUntilCompleted()
    var bytes = [UInt8](repeating: 0, count: w * h * 4)
    texture.getBytes(&bytes, bytesPerRow: w * 4, from: MTLRegionMake2D(0, 0, w, h), mipmapLevel: 0)
    renderer.layer = nil
    layer.removeFromSuperlayer()
    parent?.addSublayer(layer)
    CATransaction.flush()
    return (0..<w * h).map { bytes[$0 * 4 + 1] }
}

func aligns(_ layer: CALayer) -> Bool { layer.value(forKey: "contentsAlignsToPixels") as! Bool }
let shifts: [CGFloat] = [0, 0.25, 0.5, 0.75]

// One-pixel stripes and squares: any resampling makes grey pixels.
let pattern: CGImage = {
    let n = 32
    let c = CGContext(data: nil, width: n, height: n, bitsPerComponent: 8, bytesPerRow: n * 4, space: CGColorSpaceCreateDeviceRGB(),
                      bitmapInfo: CGImageAlphaInfo.noneSkipLast.rawValue)!
    for y in 0..<n { for x in 0..<n {
        c.setFillColor(gray: (x % 2 == 0) != (y % 8 == 0) ? 0 : 1, alpha: 1)
        c.fill(CGRect(x: x, y: y, width: 1, height: 1))
    } }
    return c.makeImage()!
}()
func grey(_ layer: CALayer) -> [Int] {
    layer.bounds = CGRect(x: 0, y: 0, width: 32 / scale, height: 32 / scale)
    layer.position = CGPoint(x: 8 / scale, y: 8 / scale)
    layer.contentsScale = scale
    layer.contents = pattern
    return shifts.map { s in composite(layer, 64, 64, shift: s).filter { $0 > 8 && $0 < 247 }.count }
}

// The labels of real buttons, and plain text.
struct Sample: View {
    var body: some View {
        VStack(alignment: .leading, spacing: 7) {
            ForEach(0..<4) { i in
                HStack { Text("Row number \(i) illWM"); Spacer(); Button("Go Hill") {} }
            }
        }.padding(11).frame(width: 300, height: 160).background(Color.white)
    }
}
func drawingLayers(_ layer: CALayer) -> [CALayer] {
    layer.displayIfNeeded()
    return (NSStringFromClass(type(of: layer)).hasSuffix("CGDrawingLayer") ? [layer] : []) + (layer.sublayers ?? []).flatMap(drawingLayers)
}
var windows: [NSWindow] = []
func host() -> (NSView, [CALayer]) {
    let w = NSWindow(contentRect: NSRect(x: 100, y: 100, width: 300, height: 160), styleMask: [.titled], backing: .buffered, defer: true)
    w.isReleasedWhenClosed = false
    w.appearance = NSAppearance(named: .aqua)
    windows.append(w)
    let view = NSHostingView(rootView: Sample())
    view.frame = NSRect(x: 0, y: 0, width: 300, height: 160)
    w.contentView = view
    view.layoutSubtreeIfNeeded()
    RunLoop.main.run(until: Date(timeIntervalSinceNow: 0.3))
    return (view, drawingLayers(view.layer!))
}

// Contrast between neighbouring pixels inside each layer: resampling lowers it.
func contrast(_ view: NSView, _ layers: [CALayer]) -> [[Int]] {
    let w = Int(300 * scale), h = Int(160 * scale)
    return shifts.map { s in
        let p = composite(view.layer!, w, h, shift: s)
        return layers.map { l in
            let r = l.convert(l.bounds, to: view.layer!)
            let x0 = Int(r.minX * scale) - 1, x1 = Int(r.maxX * scale) + 3, y0 = Int(r.minY * scale) - 1, y1 = Int(r.maxY * scale) + 3
            var sum = 0
            for y in y0..<y1 { for x in x0..<x1 {
                let v = Int(p[y * w + x]), dx = Int(p[y * w + x + 1]) - v, dy = Int(p[(y + 1) * w + x]) - v
                sum += dx * dx + dy * dy
            } }
            return sum / 1000
        }
    }
}

print("scale", scale)
check(selector_distance_ok(), "setContentsAlignsToPixels: is 0x8e694 after setOpaque:")

set_patches(false)
let oldCG = core_layer(false)!, oldRB = core_layer(true)!
let oldHost = host()
set_patches(true)
let newCG = core_layer(false)!, newRB = core_layer(true)!
let newHost = host()

print("factory layers:", type(of: newCG), type(of: newRB))
check(!aligns(oldCG) && !aligns(oldRB) && aligns(newCG) && aligns(newRB), "SwiftUICore layers opt in")
check(newCG.anchorPoint == .zero && newRB.anchorPoint == .zero && newCG.contentsGravity == .topLeft && newCG.isOpaque == oldCG.isOpaque, "and are otherwise set up as before")
let g = [oldCG, newCG, oldRB, newRB].map(grey)
print("grey pixels per shift: CG", g[0], "->", g[1], " RB", g[2], "->", g[3])
check(g[0][2] > 500 && g[1] == [0, 0, 0, 0], "stripes at a fraction of a pixel: blurred before, exact after")

check(oldHost.1.count == 8 && newHost.1.count == 8, "eight drawing layers in the hosting view")
check(!oldHost.1.contains(where: aligns) && newHost.1.allSatisfy(aligns), "SwiftUI layers opt in")
check(zip(oldHost.1, newHost.1).allSatisfy { $0.frame == $1.frame }, "same layout")
let before = contrast(oldHost.0, oldHost.1), after = contrast(newHost.0, newHost.1)
for (i, s) in shifts.enumerated() { print("shift \(s): contrast", before[i], "->", after[i]) }
for i in 0..<8 {
    let old = before.map { $0[i] }, new = after.map { $0[i] }
    check(Double(new.max()! - new.min()!) < 0.02 * Double(new.max()!) && new.min()! * 100 >= old.max()! * 98 && old.min()! * 100 < new.min()! * 90,
          "layer \(i): as sharp at every shift as on the grid, \(old.min()! * 100 / new.min()!)% before")
}
check(windows.allSatisfy { $0.windowNumber <= 0 && !$0.isVisible }, "no window reached the window server")
