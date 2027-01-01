// Shared drag-and-drop DMG background for AXRB and RinCast.
// Window 660×400, icons at (180, 190) and (480, 190). Brand colours differ.
import AppKit
import Foundation

let args = CommandLine.arguments
guard args.count >= 3 else {
    fputs("usage: make_dmg_background.swift OUTPUT.png TITLE [SUBTITLE]\n", stderr)
    exit(2)
}
let output = args[1]
let title = args[2]
let subtitle = args.count > 3 ? args[3] : "Drag the app onto Applications"

let width = 660.0, height = 400.0
let image = NSImage(size: NSSize(width: width, height: height))
image.lockFocus()
let bounds = NSRect(x: 0, y: 0, width: width, height: height)

NSColor(calibratedRed: 0.078, green: 0.078, blue: 0.078, alpha: 1).setFill()
bounds.fill()

let green = NSColor(calibratedRed: 0.239, green: 0.863, blue: 0.518, alpha: 1)
let red = NSColor(calibratedRed: 0.898, green: 0.224, blue: 0.208, alpha: 1)
green.setFill()
NSBezierPath(rect: NSRect(x: 0, y: height - 8, width: width, height: 8)).fill()
red.setFill()
NSBezierPath(roundedRect: NSRect(x: 70, y: 78, width: 520, height: 18), xRadius: 9, yRadius: 9).fill()
NSColor(calibratedRed: 0.12, green: 0.12, blue: 0.12, alpha: 1).setFill()
NSBezierPath(roundedRect: NSRect(x: 118, y: 78, width: 18, height: 36), xRadius: 4, yRadius: 4).fill()
NSBezierPath(roundedRect: NSRect(x: 524, y: 78, width: 18, height: 36), xRadius: 4, yRadius: 4).fill()

let titleAttrs: [NSAttributedString.Key: Any] = [
    .font: NSFont.systemFont(ofSize: 28, weight: .semibold),
    .foregroundColor: NSColor(calibratedWhite: 0.93, alpha: 1),
]
let subAttrs: [NSAttributedString.Key: Any] = [
    .font: NSFont.systemFont(ofSize: 13, weight: .regular),
    .foregroundColor: NSColor(calibratedWhite: 0.63, alpha: 1),
]
let titleSize = (title as NSString).size(withAttributes: titleAttrs)
(title as NSString).draw(at: NSPoint(x: (width - titleSize.width) / 2, y: height - 58), withAttributes: titleAttrs)
let subSize = (subtitle as NSString).size(withAttributes: subAttrs)
(subtitle as NSString).draw(at: NSPoint(x: (width - subSize.width) / 2, y: 36), withAttributes: subAttrs)

let arrow = NSBezierPath()
arrow.move(to: NSPoint(x: 292, y: 198))
arrow.line(to: NSPoint(x: 352, y: 198))
arrow.line(to: NSPoint(x: 340, y: 210))
arrow.move(to: NSPoint(x: 352, y: 198))
arrow.line(to: NSPoint(x: 340, y: 186))
NSColor(calibratedWhite: 0.55, alpha: 1).setStroke()
arrow.lineWidth = 3
arrow.lineCapStyle = .round
arrow.stroke()

image.unlockFocus()
guard let tiff = image.tiffRepresentation, let rep = NSBitmapImageRep(data: tiff),
      let png = rep.representation(using: .png, properties: [:]) else {
    fputs("could not encode PNG\n", stderr)
    exit(1)
}
try png.write(to: URL(fileURLWithPath: output))
