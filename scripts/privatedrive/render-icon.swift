// Render an SVG to a square PNG with macOS's own SVG support (NSImage):
//   swift scripts/privatedrive/render-icon.swift <svg> <png> <size>
// The app icons come from PrivateDrive's icon this way:
//   swift scripts/privatedrive/render-icon.swift apps/qt/icons/PrivateDriveIcon.svg packages/assets/images/PrivateDriveIcon-1024.png 1024
//   (cd apps/tauri && bunx tauri icon ../../packages/assets/images/PrivateDriveIcon-1024.png -o src-tauri/icons)
import AppKit
// render <svg> <png> <size>
let args = CommandLine.arguments
let size = Int(args[3])!
guard let image = NSImage(contentsOf: URL(fileURLWithPath: args[1])) else { print("cannot read svg"); exit(1) }
let rep = NSBitmapImageRep(bitmapDataPlanes: nil, pixelsWide: size, pixelsHigh: size, bitsPerSample: 8, samplesPerPixel: 4, hasAlpha: true, isPlanar: false, colorSpaceName: .deviceRGB, bytesPerRow: 0, bitsPerPixel: 0)!
NSGraphicsContext.saveGraphicsState()
NSGraphicsContext.current = NSGraphicsContext(bitmapImageRep: rep)
NSGraphicsContext.current?.imageInterpolation = .high
image.draw(in: NSRect(x: 0, y: 0, width: size, height: size), from: .zero, operation: .copy, fraction: 1)
NSGraphicsContext.restoreGraphicsState()
try! rep.representation(using: .png, properties: [:])!.write(to: URL(fileURLWithPath: args[2]))
print("wrote \(args[2])")
