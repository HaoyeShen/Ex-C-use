// Benchmark-only receiver for ControlFixture. No desktop capture or input APIs.
// Only the state of the synthetic indicator is emitted, never image pixels.
import ArchiveClient
import CoreImage
import CoreVideo
import Foundation

let context = CIContext(options: [.cacheIntermediates: false])
let colorSpace = CGColorSpace(name: CGColorSpace.sRGB)!

func indicator(_ buffer: CVPixelBuffer) -> String {
    // The fixture has one long horizontal indicator, alternating indigo/green.
    // Test a run of saturated pixels rather than the color of a single pixel,
    // so the small window buttons and compressed edges cannot signal success.
    let src = CIImage(cvPixelBuffer: buffer)
    let w = 256, h = 144
    let image = src.transformed(by: .init(scaleX: CGFloat(w)/src.extent.width, y: CGFloat(h)/src.extent.height))
    var pixels = [UInt8](repeating: 0, count: w*h*4)
    pixels.withUnsafeMutableBytes {
        context.render(image, toBitmap: $0.baseAddress!, rowBytes: w*4,
                       bounds: CGRect(x: 0, y: 0, width: w, height: h),
                       format: .RGBA8, colorSpace: colorSpace)
    }
    var green = false, indigo = false
    for y in 0..<h {
        var gRun = 0, iRun = 0
        for x in 0..<w {
            let k = (y*w+x)*4
            let r = Int(pixels[k]), g = Int(pixels[k+1]), b = Int(pixels[k+2])
            gRun = g > r+50 && g > b+32 ? gRun+1 : 0
            iRun = b > r+55 && b > g+45 && abs(g-r)<42 ? iRun+1 : 0
            if gRun >= w/4 { green = true }
            if iRun >= w/4 { indigo = true }
        }
    }
    if green == indigo { return "unknown" }
    return green ? "green" : "indigo"
}

guard let receiver = LocalVideoReceiver() else { exit(1) }
func line(_ text: String) {
    print(text)
    fflush(stdout)
}
receiver.allowZeroCopy = false
receiver.onListening = { line($0.absoluteString) }
receiver.onMessage = { line(String(decoding: $0, as: UTF8.self)) }
receiver.onMatchedVideo = { seq, pixels in
    line("{\"type\":\"decoded\",\"frame\":\(seq),\"lamp\":\"\(indicator(pixels))\"}")
}
receiver.onEnded = { exit(0) }
receiver.start()
DispatchQueue.global(qos: .userInitiated).async {
    while let command = readLine() {
        if !receiver.send(Data(command.utf8)) { exit(2) }
    }
    exit(0)
}
withExtendedLifetime(receiver) { dispatchMain() }
