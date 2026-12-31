#!/usr/bin/env swift

import CoreGraphics
import Foundation
import ImageIO
import UniformTypeIdentifiers

// Draws OpenSCP's application icon in each of its styles and sizes: the
// standard icon, and the macOS tile with a light or a dark background. Its
// shapes are those of two public-domain Tango drawings, the padlock of
// Rocket000's lock.svg and the arrow of Jakub Steiner's edit-redo.svg. One
// arrow passes in front of the padlock and the other behind it. They have the
// finish of the interface's icons in assets/icons: light from above, one
// outline, and one light edge inside it. Each size is drawn for its own
// pixels, since a small icon shrunk from a large one is blurred. Each image is
// drawn and saved in sRGB, so each color comes out as written.

// MARK: - Configuration

/// CMakeLists.txt and AppIcon.cpp list these sizes too, except the last one.
let sizes = [16, 24, 32, 48, 64, 128, 256, 512, 1024]

/// Where the styles' folders go: the repository's icon folder, unless an
/// argument names another one.
let outputDirectory: URL = {
    let arguments = CommandLine.arguments
    if arguments.count > 1 {
        return URL(fileURLWithPath: NSString(string: arguments[1]).expandingTildeInPath)
    }
    return URL(fileURLWithPath: #filePath)
        .deletingLastPathComponent()
        .appendingPathComponent("../../assets/icons/app")
        .standardizedFileURL
}()

/// How the drawing is finished at one size, in pixels.
struct Finish {
    /// The padlock's body with its outline, which sets the drawing's scale. It
    /// has whole pixels, so that its edges are sharp.
    let body: (width: CGFloat, height: CGFloat)
    /// The outlines' width.
    let line: CGFloat
    /// The shackle's outline, where the others' would leave no metal inside.
    var shackleLine: CGFloat?
    /// The width of the light edge inside the outlines.
    var light: CGFloat = 0
    /// The lid's height, from the middle of the outline, and the width of the
    /// light line at its foot.
    var lid: CGFloat = 0
    var seam: CGFloat = 0
    /// How much the grooves across the body show.
    var grooves: CGFloat = 0
    /// How dark the shadow is that each piece casts on the one behind it.
    var shadow: CGFloat = 0.45
    /// How much nearer the padlock the arrows go, where they would reach out
    /// of the canvas or of the tile.
    var arrowShift: CGFloat = 0
    /// The clear space around the tile, for the drawing on one.
    var margin: CGFloat = 0

    /// The drawing alone. What does not fit in the small sizes is left out.
    static func freeStanding(_ size: Int) -> Finish {
        switch size {
        case 16: return Finish(body: (9, 7), line: 0.8, shackleLine: 0.7, shadow: 0, arrowShift: 1)
        case 24: return Finish(body: (13, 10), line: 1, shadow: 0)
        case 32: return Finish(body: (18, 14), line: 1, light: 0.6, shadow: 0.3)
        case 48: return Finish(body: (26, 20), line: 1, light: 0.8, lid: 3.5, seam: 1, shadow: 0.35)
        case 64: return Finish(body: (34, 26), line: 1, light: 1, lid: 4.5, seam: 1)
        case 128: return Finish(body: (62, 48), line: 2, light: 1.4, lid: 8, seam: 1.5, grooves: 0.25)
        default:
            let unit = CGFloat(size) / 1024
            return Finish(
                body: (488 * unit, 380 * unit), line: 16 * unit, light: 11.5 * unit,
                lid: 62 * unit, seam: 12 * unit, grooves: 0.25
            )
        }
    }

    /// The drawing on a tile, which leaves it less room. The margins are those
    /// of Apple's macOS icon grid, in whole pixels.
    static func onTile(_ size: Int) -> Finish {
        switch size {
        case 16: return Finish(body: (8, 6), line: 0.7, shackleLine: 0.55, shadow: 0, arrowShift: 1, margin: 1)
        case 24: return Finish(body: (10, 8), line: 0.9, shackleLine: 0.6, shadow: 0, margin: 2)
        case 32: return Finish(body: (14, 11), line: 1, shadow: 0.3, margin: 2)
        case 48: return Finish(body: (20, 16), line: 1, light: 0.7, shadow: 0.35, margin: 4)
        case 64: return Finish(body: (26, 20), line: 1, light: 0.8, lid: 3.5, seam: 1, margin: 6)
        case 128:
            return Finish(body: (50, 39), line: 1.5, light: 1.1, lid: 6.25, seam: 1.2, grooves: 0.12, margin: 12)
        default:
            let unit = CGFloat(size) / 1024
            return Finish(
                body: (392 * unit, 304 * unit), line: 12 * unit, light: 9 * unit,
                lid: 50 * unit, seam: 9.5 * unit, grooves: 0.25, margin: 100 * unit
            )
        }
    }
}

struct Style {
    let name: String
    /// The tile's colors at its top and at its bottom, and the line around it,
    /// for a style on a tile.
    let tile: (top: UInt32, bottom: UInt32, edge: CGColor)?
    /// The arrows' size against the padlock's.
    let arrowScale: CGFloat
    let finish: (Int) -> Finish
}

let styles = [
    Style(name: "standard", tile: nil, arrowScale: 1, finish: Finish.freeStanding),
    Style(
        name: "macos-light", tile: (top: 0xFFFFFF, bottom: 0xEAEDF1, edge: color(0x8B97A3, alpha: 0.35)),
        arrowScale: 0.95, finish: Finish.onTile
    ),
    Style(
        name: "macos-dark", tile: (top: 0x535C65, bottom: 0x292F36, edge: color(0xFFFFFF, alpha: 0.12)),
        arrowScale: 0.95, finish: Finish.onTile
    ),
]

// MARK: - SVG Path Data

/// Builds a path from SVG path data. It reads the commands the two drawings
/// use, M, L, H, V, C and Z, absolute or relative, with implicit repeats.
func svgPath(_ data: String) -> CGPath {
    let characters = Array(data.utf8)
    var index = 0

    func isDigit(_ character: UInt8) -> Bool { character >= 0x30 && character <= 0x39 }

    func skipSeparators() {
        while index < characters.count, [0x20, 0x2C, 0x09, 0x0A, 0x0D].contains(characters[index]) {
            index += 1
        }
    }

    func number() -> CGFloat {
        skipSeparators()
        let start = index
        if index < characters.count, characters[index] == UInt8(ascii: "-") || characters[index] == UInt8(ascii: "+") {
            index += 1
        }
        var seenDot = false
        while index < characters.count {
            if isDigit(characters[index]) {
                index += 1
            } else if characters[index] == UInt8(ascii: "."), !seenDot {
                seenDot = true
                index += 1
            } else {
                break
            }
        }
        if index < characters.count, characters[index] == UInt8(ascii: "e") || characters[index] == UInt8(ascii: "E") {
            index += 1
            if index < characters.count, characters[index] == UInt8(ascii: "-") || characters[index] == UInt8(ascii: "+") {
                index += 1
            }
            while index < characters.count, isDigit(characters[index]) {
                index += 1
            }
        }
        guard let value = Double(String(decoding: characters[start..<index], as: UTF8.self)) else {
            fatalError("Bad number in SVG path data at offset \(start)")
        }
        return CGFloat(value)
    }

    let path = CGMutablePath()
    var current = CGPoint.zero
    var subpathStart = CGPoint.zero
    var command: UInt8 = 0

    while true {
        skipSeparators()
        guard index < characters.count else { break }
        let character = characters[index]
        if (character | 0x20) >= UInt8(ascii: "a") && (character | 0x20) <= UInt8(ascii: "z") {
            command = character
            index += 1
        } else if command == 0 || (command | 0x20) == UInt8(ascii: "z") {
            fatalError("SVG path data has numbers without a command at offset \(index)")
        }
        let relative = command >= UInt8(ascii: "a")

        func point() -> CGPoint {
            let x = number()
            let y = number()
            return relative ? CGPoint(x: current.x + x, y: current.y + y) : CGPoint(x: x, y: y)
        }

        switch command | 0x20 {
        case UInt8(ascii: "m"):
            current = point()
            subpathStart = current
            path.move(to: current)
            // Coordinates that follow a move draw lines.
            command = relative ? UInt8(ascii: "l") : UInt8(ascii: "L")
        case UInt8(ascii: "l"):
            current = point()
            path.addLine(to: current)
        case UInt8(ascii: "h"):
            let x = number()
            current = CGPoint(x: relative ? current.x + x : x, y: current.y)
            path.addLine(to: current)
        case UInt8(ascii: "v"):
            let y = number()
            current = CGPoint(x: current.x, y: relative ? current.y + y : y)
            path.addLine(to: current)
        case UInt8(ascii: "c"):
            let control1 = point()
            let control2 = point()
            current = point()
            path.addCurve(to: current, control1: control1, control2: control2)
        case UInt8(ascii: "z"):
            path.closeSubpath()
            current = subpathStart
        default:
            fatalError("Unsupported SVG path command \(Character(UnicodeScalar(command)))")
        }
    }
    return path
}

// The reader's own check: in this path each relative, repeated or absolute
// command leaves the pen where a mistake in reading it would show.
precondition(
    svgPath("M2 2c0 0 1 0 1 0 0 0 0 1 0 1h-3v1z").boundingBoxOfPath == CGRect(x: 0, y: 2, width: 3, height: 2),
    "The SVG path reader is broken"
)

// MARK: - Paint

let sRGB: CGColorSpace = {
    guard let space = CGColorSpace(name: CGColorSpace.sRGB) else {
        fatalError("Could not create the sRGB color space")
    }
    return space
}()

/// An sRGB color from `0xRRGGBB`.
func color(_ hex: UInt32, alpha: CGFloat = 1.0) -> CGColor {
    CGColor(
        srgbRed: CGFloat((hex >> 16) & 0xFF) / 255.0,
        green: CGFloat((hex >> 8) & 0xFF) / 255.0,
        blue: CGFloat(hex & 0xFF) / 255.0,
        alpha: alpha
    )
}

/// `hex` moved toward white, all the way at 1.
func lightened(_ hex: UInt32, by light: CGFloat) -> CGColor {
    let parts = [16, 8, 0].map { shift -> CGFloat in
        let part = CGFloat((hex >> UInt32(shift)) & 0xFF) / 255.0
        return part + (1 - part) * light
    }
    return CGColor(srgbRed: parts[0], green: parts[1], blue: parts[2], alpha: 1)
}

/// A gradient from its stops: offset, `0xRRGGBB` and opacity.
func gradient(_ stops: [(CGFloat, UInt32, CGFloat)]) -> CGGradient {
    let colors = stops.map { _, hex, alpha in color(hex, alpha: alpha) }
    guard let gradient = CGGradient(colorsSpace: sRGB, colors: colors as CFArray, locations: stops.map { $0.0 }) else {
        fatalError("Could not create CGGradient")
    }
    return gradient
}

/// A flat color, or a gradient downward from one height to another.
enum Paint {
    case color(CGColor)
    case down(from: CGFloat, to: CGFloat, [(CGFloat, UInt32, CGFloat)])
}

func makeCanvas(_ size: Int) -> CGContext {
    guard
        let canvas = CGContext(
            data: nil,
            width: size,
            height: size,
            bitsPerComponent: 8,
            bytesPerRow: 0,
            space: sRGB,
            bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue
        )
    else {
        fatalError("Could not create the sRGB canvas")
    }
    canvas.setShouldAntialias(true)
    canvas.interpolationQuality = .high
    return canvas
}

func finishedImage(_ canvas: CGContext) -> CGImage {
    guard let image = canvas.makeImage() else {
        fatalError("Could not finish the image")
    }
    return image
}

extension CGContext {
    /// Runs `draw` with what it draws clipped to `shape`.
    func clipped(to shape: CGPath, _ draw: () -> Void) {
        saveGState()
        addPath(shape)
        clip()
        draw()
        restoreGState()
    }

    func fill(_ shape: CGPath, _ paint: Paint) {
        switch paint {
        case let .color(color):
            addPath(shape)
            setFillColor(color)
            fillPath()
        case let .down(top, bottom, stops):
            clipped(to: shape) {
                drawLinearGradient(
                    gradient(stops),
                    start: CGPoint(x: 0, y: top),
                    end: CGPoint(x: 0, y: bottom),
                    options: [.drawsBeforeStartLocation, .drawsAfterEndLocation]
                )
            }
        }
    }

    func stroke(_ shape: CGPath, _ paint: Paint, width: CGFloat, join: CGLineJoin = .round) {
        fill(shape.copy(strokingWithWidth: width, lineCap: .butt, lineJoin: join, miterLimit: 20), paint)
    }
}

// MARK: - Shapes

/// Moves a copy of `shape`.
func moved(_ shape: CGPath, _ transform: CGAffineTransform) -> CGPath {
    var transform = transform
    guard let copy = shape.copy(using: &transform) else {
        fatalError("Could not move a shape")
    }
    return copy
}

/// `shape` with its corners rounded, except those that point inward.
func roundedCorners(_ shape: CGPath, radius: CGFloat) -> CGPath {
    func edge(_ shape: CGPath, _ join: CGLineJoin) -> CGPath {
        shape.copy(strokingWithWidth: 2 * radius, lineCap: .butt, lineJoin: join, miterLimit: 20)
    }
    let inner = shape.subtracting(edge(shape, .miter))
    return inner.union(edge(inner, .round))
}

/// Moves the given columns and rows of `shape` to their places, and stretches
/// evenly what lies between them.
func fitted(_ shape: CGPath, columns: [(CGFloat, CGFloat)], rows: [(CGFloat, CGFloat)]) -> CGPath {
    func place(_ value: CGFloat, _ stops: [(CGFloat, CGFloat)]) -> CGFloat {
        let next = stops.dropFirst().dropLast().firstIndex { value <= $0.0 } ?? stops.count - 1
        let (from, to) = (stops[next - 1], stops[next])
        return from.1 + (value - from.0) * (to.1 - from.1) / (to.0 - from.0)
    }
    let path = CGMutablePath()
    shape.applyWithBlock { element in
        let points = element.pointee.points
        func point(_ index: Int) -> CGPoint {
            CGPoint(x: place(points[index].x, columns), y: place(points[index].y, rows))
        }
        switch element.pointee.type {
        case .moveToPoint: path.move(to: point(0))
        case .addLineToPoint: path.addLine(to: point(0))
        case .addQuadCurveToPoint: path.addQuadCurve(to: point(1), control: point(0))
        case .addCurveToPoint: path.addCurve(to: point(2), control1: point(0), control2: point(1))
        case .closeSubpath: path.closeSubpath()
        @unknown default: fatalError("Unknown path element")
        }
    }
    return path
}

// The padlock, in lock.svg's units, which are the drawing's.
let bodyRect = CGRect(x: 6.5, y: 17.5, width: 34.993771, height: 27.009277)
let bodyRadius: CGFloat = 2.6
let shackleShape = moved(
    svgPath("M10.5 20.234846V13c0-7.8701334 5.397609-11.6089934 13.520027-11.5107079C32.18664 1.5875777 37.5 5.0372782 37.5 13v7.234846c-.083947 1.703585-4.963388 1.697303-5 0V15c0-2 .638264-8.471853-8.422759-8.471853-9.123523 0-8.587252 6.511738-8.554561 8.463879v5.276498C15.3125 21.859846 10.5 21.797346 10.5 20.234846z"),
    CGAffineTransform(translationX: 0, y: -0.987405)
)
/// The line along the middle of the shackle's bar.
let shackleAxis = svgPath("M13.01 20.5V13C12.995 8.1 15.43 2.97 24.05 3.02C32.66 3.07 35 8.03 35 13V20.5")

/// edit-redo.svg's arrow with the middle of its head's back edge at the
/// origin. It points right, and its tail bends down and back below the head.
let arrowShape = moved(
    roundedCorners(
        svgPath("M 38.37476,45.034369 C -1.6510486,46.355509 4.6747954,12.29355 25.49479,12.49765 L 25.49479,3.1222396 L 42.143271,17.708819 L 25.49479,33.006349 C 25.49479,33.006349 25.49479,23.337969 25.49479,23.337969 C 11.43168,22.751999 7.3172614,44.770549 38.37476,45.034369 z"),
        radius: 0.75
    ),
    CGAffineTransform(translationX: -25.49479, y: -17.708819)
)
/// Where the outer edge of the arrow's band meets its head.
let bandCorner = CGPoint(x: 0, y: -5.211169)
/// The center of the tail's bend. The angles about it, in degrees, grow from
/// the tail's end, at 49, over its left side, at 180, toward the head.
let bendCenter = CGPoint(x: 0, y: 12.3)
/// The tail, up to where it nears the padlock.
let tailRegion: CGPath = {
    let start: CGFloat = 20 * .pi / 180, end: CGFloat = 206 * .pi / 180
    let path = CGMutablePath()
    path.addArc(center: bendCenter, radius: 40, startAngle: start, endAngle: end, clockwise: false)
    path.addArc(center: bendCenter, radius: 8, startAngle: end, endAngle: start, clockwise: true)
    path.closeSubpath()
    return path
}()

/// Where the origin of the arrow in front goes, from the center of the
/// padlock's body. The arrow is upside down, and its tip rests on the body's
/// light edge. The one behind is its half-turn about that center, so its head
/// rises just clear of the shackle's right leg.
let arrowOffset = CGPoint(x: -15.503, y: 12.502)

// MARK: - Drawing

/// A material of the interface's icons: its color at the top and at the
/// bottom of a piece, its outline's, and its light edge's.
struct Material {
    let top: UInt32
    let bottom: UInt32
    let line: UInt32
    let light: UInt32
}

let gold = Material(top: 0xFFE87C, bottom: 0xF4B41C, line: 0xA87604, light: 0xFFFBDC)
let green = Material(top: 0xA3DD5E, bottom: 0x58A922, line: 0x3A7A14, light: 0xE4F9C4)

/// The drawing at one size, with its pieces placed on the canvas's pixels.
struct Drawing {
    let canvas: CGContext
    let finish: Finish
    /// The pixels in a unit of lock.svg, across and down.
    let across: CGFloat
    let down: CGFloat
    let body: CGPath
    let shackle: CGPath
    let shackleLine: CGFloat
    /// The middle line of the shackle's bar, and its width inside the outline.
    let bar: CGPath
    let barWidth: CGFloat
    let frontPlace: CGAffineTransform
    let backPlace: CGAffineTransform

    init(size: Int, finish: Finish, arrowScale: CGFloat) {
        canvas = makeCanvas(size)
        // As in SVG, y grows downward.
        canvas.translateBy(x: 0, y: CGFloat(size))
        canvas.scaleBy(x: 1, y: -1)
        self.finish = finish

        let line = finish.line
        across = (finish.body.width - line) / bodyRect.width
        down = (finish.body.height - line) / bodyRect.height

        // Every straight edge goes on whole pixels. The body has the origin at
        // its corner.
        let box = CGRect(
            x: line / 2, y: line / 2, width: finish.body.width - line, height: finish.body.height - line
        )
        let radius = bodyRadius * across
        body = CGPath(roundedRect: box, cornerWidth: radius, cornerHeight: radius, transform: nil)

        // The shackle's are the sides of its legs and the top of its bow.
        shackleLine = finish.shackleLine ?? line
        barWidth = (5 * across + shackleLine).rounded() - shackleLine
        let barHeight = (5.04 * down + shackleLine).rounded() - shackleLine
        let left = (4 * across + (line - shackleLine) / 2).rounded() + shackleLine / 2
        let top = -(17 * down + (shackleLine - line) / 2).rounded() + shackleLine / 2
        let right = finish.body.width - left
        let columns: [(CGFloat, CGFloat)] = [
            (10.5, left), (15.52, left + barWidth), (32.5, right - barWidth), (37.5, right),
        ]
        let rows: [(CGFloat, CGFloat)] = [
            (0.502, top), (5.541, top + barHeight), (17.5, box.minY), (20.5, box.minY + 3 * down),
        ]
        shackle = fitted(shackleShape, columns: columns, rows: rows)
        bar = fitted(shackleAxis, columns: columns, rows: rows)

        // An arrow's are its head's back edge and the end of its band.
        let place = CGAffineTransform(
            a: arrowScale * across, b: 0, c: 0, d: -arrowScale * down,
            tx: box.midX + arrowOffset.x * across, ty: box.midY + arrowOffset.y * down
        )
        let corner = bandCorner.applying(place)
        frontPlace = place.concatenating(CGAffineTransform(
            translationX: (corner.x - line / 2).rounded() + line / 2 - corner.x + finish.arrowShift,
            y: (corner.y - line / 2).rounded() + line / 2 - corner.y
        ))
        backPlace = frontPlace.concatenating(
            CGAffineTransform(a: -1, b: 0, c: 0, d: -1, tx: 2 * box.midX, ty: 2 * box.midY)
        )

        // Then the whole is centered on the canvas, also by whole pixels. The
        // arrows reach as far to one side of the body as to the other.
        let bounds = [body, shackle, moved(arrowShape, frontPlace), moved(arrowShape, backPlace)]
            .reduce(CGRect.null) { $0.union($1.boundingBoxOfPath) }
            .insetBy(dx: -line / 2, dy: -line / 2)
        let shift = CGPoint(
            x: ((CGFloat(size) - finish.body.width) / 2).rounded(.down), y: (CGFloat(size) / 2 - bounds.midY).rounded()
        )
        canvas.translateBy(x: shift.x, y: shift.y)
        let room = CGRect(x: 0, y: 0, width: size, height: size).insetBy(dx: finish.margin, dy: finish.margin)
        precondition(
            room.contains(bounds.offsetBy(dx: shift.x, dy: shift.y)), "The drawing does not fit at \(size) pixels"
        )
    }

    func draw() -> CGImage {
        drawArrow(backPlace, shadowOf: outlined(body).union(outlined(shackle)))
        drawBody()
        drawShackle()
        // The tail casts no shadow, as it fades out.
        drawShadow(of: outlined(moved(arrowShape.subtracting(tailRegion), frontPlace)), on: outlined(body))
        drawArrow(frontPlace, shadowOf: nil)
        return finishedImage(canvas)
    }

    func outlined(_ shape: CGPath) -> CGPath {
        shape.copy(strokingWithWidth: finish.line, lineCap: .butt, lineJoin: .round, miterLimit: 4).union(shape)
    }

    /// The light edge just inside a piece's outline, which fades downward.
    func drawLightEdge(_ shape: CGPath, _ material: Material) {
        guard finish.light > 0 else { return }
        let box = shape.boundingBoxOfPath
        canvas.clipped(to: shape) {
            canvas.stroke(
                shape,
                .down(from: box.minY, to: box.maxY, [(0, material.light, 0.95), (0.8, material.light, 0)]),
                width: finish.line + 2 * finish.light,
                join: .miter
            )
        }
    }

    /// The shadow of `piece` on the piece behind it, and nowhere else: a
    /// desktop that wants a shadow around its icons adds it.
    func drawShadow(of piece: CGPath, on behind: CGPath) {
        guard finish.shadow > 0 else { return }
        canvas.clipped(to: behind) {
            // The piece is filled off the canvas, so only its shadow shows.
            let away: CGFloat = 4096
            canvas.setShadow(
                offset: CGSize(width: -away, height: -0.4 * across),
                blur: 2 * across,
                color: color(0x2A2000, alpha: finish.shadow)
            )
            canvas.fill(moved(piece, CGAffineTransform(translationX: away, y: 0)), .color(color(0x000000)))
        }
    }

    func drawBody() {
        let box = body.boundingBoxOfPath
        func band(_ y: CGFloat, _ height: CGFloat) -> CGPath {
            CGPath(rect: CGRect(x: box.minX, y: y, width: box.width, height: height), transform: nil)
        }
        canvas.clipped(to: body) {
            // The front is lit from its own top, right under the lid.
            let front = box.minY + finish.lid
            canvas.fill(
                band(front, box.maxY - front), .down(from: front, to: box.maxY, [(0, gold.top, 1), (1, gold.bottom, 1)])
            )
            for groove in 0..<10 where finish.grooves > 0 {
                let y = box.minY + (5.5 + 2 * CGFloat(groove)) * down
                canvas.fill(
                    band(y, 0.97 * down),
                    .down(from: y, to: y + 0.97 * down, [
                        (0, gold.line, 0.42 * finish.grooves), (1, gold.line, 0.08 * finish.grooves),
                    ])
                )
            }
            if finish.lid > 0 {
                canvas.fill(
                    band(box.minY, finish.lid), .down(from: box.minY, to: front, [(0, 0xE09C14, 1), (1, 0xFFD95A, 1)])
                )
                canvas.fill(band(front - finish.seam, finish.seam), .color(color(gold.light)))
            }
        }
        drawLightEdge(body, gold)
        canvas.stroke(body, .color(color(gold.line)), width: finish.line)
    }

    /// The shackle is a round steel bar: its light grows in one smooth step
    /// from its edges to its middle, and it is darker toward its feet.
    func drawShackle() {
        canvas.clipped(to: shackle) {
            let width = barWidth + 1
            let strokes = 80
            for stroke in 0..<strokes {
                let depth = CGFloat(stroke) / CGFloat(strokes - 1)
                let light = (1 - cos(.pi * min(depth / 0.9, 1))) / 2
                // The light comes from above, so it lies above the middle.
                canvas.stroke(
                    moved(bar, CGAffineTransform(translationX: 0, y: -0.14 * width * depth)),
                    .color(lightened(0xCCD5DD, by: light)),
                    width: max(width * (1 - depth), 0.5)
                )
            }
            let box = shackle.boundingBoxOfPath
            canvas.fill(shackle, .down(from: box.minY, to: box.maxY, [(0.35, 0x5B7186, 0), (1, 0x5B7186, 0.42)]))
        }
        canvas.stroke(shackle, .color(color(0x66727D)), width: shackleLine)
    }

    /// Draws an arrow whose tail fades out along its bend. Its outline fades
    /// before its green, or it would end in two thin lines.
    func drawArrow(_ place: CGAffineTransform, shadowOf front: CGPath?) {
        let arrow = moved(arrowShape, place)
        let box = arrow.boundingBoxOfPath
        drawFading(place, from: 188, to: 114) {
            canvas.fill(
                outlined(arrow), .down(from: box.minY, to: box.maxY, [(0, green.top, 1), (1, green.bottom, 1)])
            )
            drawFading(place, from: 205, to: 140) {
                drawLightEdge(arrow, green)
                canvas.stroke(arrow, .color(color(green.line)), width: finish.line)
            }
            if let front {
                drawShadow(of: front, on: outlined(arrow))
            }
        }
    }

    /// Runs `draw`, then fades what it drew along the arrow's tail, from the
    /// angle where it is whole to the one where nothing is left.
    func drawFading(_ place: CGAffineTransform, from whole: CGFloat, to gone: CGFloat, _ draw: () -> Void) {
        let start: CGFloat = 20
        let fade = (0...8).map { step -> (CGFloat, UInt32, CGFloat) in
            let part = CGFloat(step) / 8
            return ((gone + part * (whole - gone) - start) / 360, 0x000000, part * part * (3 - 2 * part))
        }
        canvas.saveGState()
        canvas.beginTransparencyLayer(auxiliaryInfo: nil)
        draw()
        canvas.concatenate(place)
        canvas.clipped(to: tailRegion) {
            canvas.setBlendMode(.destinationIn)
            CGContextDrawConicGradient(canvas, gradient([(0, 0x000000, 0)] + fade), bendCenter, start * .pi / 180)
        }
        canvas.endTransparencyLayer()
        canvas.restoreGState()
    }
}

// MARK: - Tile

/// A rounded rectangle whose corners ease into their curve, as Apple's icon
/// shapes do, instead of the sudden change of a circular arc. Each corner
/// spans 1.528 radii of its edges; the control points are the usual cubic
/// fit for that curve.
func continuousRoundedRect(_ rect: CGRect, radius: CGFloat) -> CGPath {
    let span: CGFloat = 1.52866483
    let r = min(radius, min(rect.width, rect.height) / (2 * span))
    let path = CGMutablePath()

    // Arrives at `corner` heading along `incoming` and leaves along `outgoing`.
    func corner(_ corner: CGPoint, _ incoming: CGVector, _ outgoing: CGVector) {
        func point(_ back: CGFloat, _ forward: CGFloat) -> CGPoint {
            CGPoint(
                x: corner.x - back * r * incoming.dx + forward * r * outgoing.dx,
                y: corner.y - back * r * incoming.dy + forward * r * outgoing.dy
            )
        }
        path.addLine(to: point(span, 0))
        path.addCurve(
            to: point(0.63149399, 0.07491100),
            control1: point(1.08849299, 0),
            control2: point(0.86840701, 0)
        )
        path.addCurve(
            to: point(0.07491100, 0.63149399),
            control1: point(0.37282401, 0.16905001),
            control2: point(0.16905001, 0.37282401)
        )
        path.addCurve(
            to: point(0, span),
            control1: point(0, 0.86840701),
            control2: point(0, 1.08849299)
        )
    }

    path.move(to: CGPoint(x: rect.minX + span * r, y: rect.minY))
    corner(CGPoint(x: rect.maxX, y: rect.minY), CGVector(dx: 1, dy: 0), CGVector(dx: 0, dy: 1))
    corner(CGPoint(x: rect.maxX, y: rect.maxY), CGVector(dx: 0, dy: 1), CGVector(dx: -1, dy: 0))
    corner(CGPoint(x: rect.minX, y: rect.maxY), CGVector(dx: -1, dy: 0), CGVector(dx: 0, dy: -1))
    corner(CGPoint(x: rect.minX, y: rect.minY), CGVector(dx: 0, dy: -1), CGVector(dx: 1, dy: 0))
    path.closeSubpath()
    return path
}

/// The tile in `top` and `bottom`, with `drawing` on it under one soft shadow.
func drawTile(size: Int, margin: CGFloat, top: UInt32, bottom: UInt32, edge: CGColor, drawing: CGImage) -> CGImage {
    let canvas = makeCanvas(size)
    let unit = CGFloat(size) / 1024
    let whole = CGRect(x: 0, y: 0, width: size, height: size)
    let rect = whole.insetBy(dx: margin, dy: margin)
    let shape = continuousRoundedRect(rect, radius: 0.225 * rect.width)

    canvas.saveGState()
    canvas.setShadow(offset: CGSize(width: 0, height: -24 * unit), blur: 46 * unit, color: color(0x000000, alpha: 0.34))
    canvas.fill(shape, .color(color(bottom)))
    canvas.restoreGState()

    canvas.clipped(to: shape) {
        canvas.drawLinearGradient(
            gradient([(0, bottom, 1), (1, top, 1)]),
            start: CGPoint(x: rect.midX, y: rect.minY),
            end: CGPoint(x: rect.midX, y: rect.maxY),
            options: []
        )
        // A faint light over the top of the shape.
        canvas.drawLinearGradient(
            gradient([(0, 0xFFFFFF, 0), (1, 0xFFFFFF, 0.045)]),
            start: CGPoint(x: rect.midX, y: rect.maxY - 309 * unit),
            end: CGPoint(x: rect.midX, y: rect.maxY),
            options: []
        )
        // Half of the line lies outside the shape, where the clip drops it.
        canvas.stroke(shape, .color(edge), width: max(6 * unit, 2))

        canvas.setShadow(
            offset: CGSize(width: 0, height: -14 * unit), blur: 26 * unit, color: color(0x000000, alpha: 0.27)
        )
        canvas.draw(drawing, in: whole)
    }
    return finishedImage(canvas)
}

// MARK: - PNG Export

/// Writes `image` as a PNG, which carries the sRGB profile it was drawn in.
func writePNG(_ image: CGImage, to url: URL) {
    do {
        try FileManager.default.createDirectory(
            at: url.deletingLastPathComponent(),
            withIntermediateDirectories: true
        )
    } catch {
        fputs("Error creating \(url.deletingLastPathComponent().path): \(error)\n", stderr)
        exit(EXIT_FAILURE)
    }
    guard
        let destination = CGImageDestinationCreateWithURL(
            url as CFURL,
            UTType.png.identifier as CFString,
            1,
            nil
        )
    else {
        fputs("Error writing PNG: cannot create \(url.path)\n", stderr)
        exit(EXIT_FAILURE)
    }
    CGImageDestinationAddImage(destination, image, nil)
    guard CGImageDestinationFinalize(destination) else {
        fputs("Error writing PNG: \(url.path)\n", stderr)
        exit(EXIT_FAILURE)
    }
}

for style in styles {
    for size in sizes {
        let finish = style.finish(size)
        let drawing = Drawing(size: size, finish: finish, arrowScale: style.arrowScale).draw()
        let image = style.tile.map {
            drawTile(size: size, margin: finish.margin, top: $0.top, bottom: $0.bottom, edge: $0.edge, drawing: drawing)
        } ?? drawing
        writePNG(image, to: outputDirectory.appendingPathComponent("\(style.name)/openscp-\(size).png"))
    }
    print("OpenSCP icon (\(style.name)) written to \(outputDirectory.appendingPathComponent(style.name).path)")
}
