import Foundation

@main struct FrameGateBench {
    static func main() {
        for (width, height) in [(668, 416), (1280, 800)] {
            let rowBytes = ((width * 4 + 63) / 64) * 64
            var pixels: [UInt8] = (0..<(rowBytes * height)).map { UInt8(truncatingIfNeeded: ($0 * 31) ^ ($0 >> 9)) }
            var elapsed = [Double]()
            var checksum: UInt64 = 0
            var gate = FrameGate()
            for i in 0..<1030 {
                let start = DispatchTime.now().uptimeNanoseconds
                let grid = pixels.withUnsafeBytes {
                    FrameGate.grid(bytes: $0.baseAddress!, width: width, height: height, bytesPerRow: rowBytes)
                }
                let changed = gate.feed(grid, width: width, height: height)
                elapsed.append(Double(DispatchTime.now().uptimeNanoseconds - start) * 1e-3)
                checksum = checksum &* 1099511628211 &+ UInt64(grid[i % grid.count]) &+ UInt64(changed?.reduce(0, +) ?? 0)
                let row = (i * 21) % (height - 12)
                let col = (i * 31) % (width - 12)
                for y in row..<(row + 12) {
                    for x in col..<(col + 12) {
                        for channel in 0..<3 { pixels[rowBytes * y + 4 * x + channel] ^= 255 }
                    }
                }
            }
            let samples = elapsed.dropFirst(30).sorted()
            let fields = [String(width), String(height), String(elapsed[0]),
                          String((samples[499] + samples[500]) / 2), String(samples[949]), String(checksum)]
            print(fields.joined(separator: ","))
        }
    }
}
