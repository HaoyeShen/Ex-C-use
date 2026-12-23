import AppKit
import ArchiveClient
import Foundation
import Testing
@testable import ArchiveApp

struct BrandIconTests {
    @Test func variantsUseTheSameSilhouetteAndSeparatePalettes() throws {
        func pixels(_ variant: BrandIcon, _ part: BrandIcon.Part) throws -> [UInt8] {
            let image = try #require(variant.render(part, pixels: 128))
            #expect(image.width == 128 && image.height == 128)
            var data = [UInt8](repeating: 0, count: 128 * 128 * 4)
            try data.withUnsafeMutableBytes { bytes in
                let c = try #require(CGContext(data: bytes.baseAddress, width: 128, height: 128, bitsPerComponent: 8,
                    bytesPerRow: 512, space: CGColorSpace(name: CGColorSpace.sRGB)!,
                    bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue))
                c.draw(image, in: CGRect(x: 0, y: 0, width: 128, height: 128))
            }
            return data
        }
        let day = try pixels(.light, .application), night = try pixels(.dark, .application)
        #expect(day[3] == 0 && night[3] == 0)
        let plate = 4 * (22 * 128 + 64)
        #expect(day[plate] > 180 && night[plate] < 80)
        let alphas = stride(from: 3, to: day.count, by: 4)
        #expect(alphas.allSatisfy { day[$0] == night[$0] })
        for variant in BrandIcon.allCases {
            let layer = try pixels(variant, .backgroundLayer)
            #expect(alphas.allSatisfy { layer[$0] == 255 })
            let symbol = try pixels(variant, .emblem)
            #expect(symbol[3] == 0 && symbol[4 * (64 * 128 + 64) + 3] > 240)
        }
        #expect(BrandIcon.light.render(pixels: -1) == nil)
        #expect(BrandIcon.dark.render(pixels: Int.max) == nil)
    }

    @MainActor @Test func menuUsesTemplateOnlyWhenIdle() throws {
        for (appearance, variant) in [(NSAppearance.Name.aqua, BrandIcon.light), (.darkAqua, .dark),
                                      (.accessibilityHighContrastDarkAqua, .dark)] {
            let app = try #require(NSAppearance(named: appearance))
            #expect(BrandIcon.resolve(app) == variant)
            let idle = StatusIcon.image(running: false, variant: variant)
            let running = StatusIcon.image(running: true, variant: variant)
            #expect(idle.isTemplate && !running.isTemplate)
            #expect(running.size == CGSize(width: 18, height: 18))
            #expect(running.tiffRepresentation != nil)
        }
        #expect(StatusIcon.image(running: true, variant: .dark).tiffRepresentation !=
                StatusIcon.image(running: true, variant: .light).tiffRepresentation)
        #expect(AzureArtwork.smallMark.boundingBoxOfPath.minX > 0)
        #expect(AzureArtwork.smallDrop.boundingBoxOfPath.maxY < 100)
    }

    @Test func generatedIconDocumentIncludesBothUnmaskedRenditions() throws {
        let tmp = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        defer { try? FileManager.default.removeItem(at: tmp) }
        try BrandIcon.exportLayers(to: tmp)
        let data = try Data(contentsOf: tmp.appendingPathComponent("icon.json"))
        let json = try #require(JSONSerialization.jsonObject(with: data) as? [String: Any])
        let groups = try #require(json["groups"] as? [[String: Any]])
        #expect(groups.count == 2)
        for group in groups {
            let layer = try #require((group["layers"] as? [[String: Any]])?.first)
            let images = try #require(layer["image-name-specializations"] as? [[String: String]])
            #expect(images.count == 2 && images[0]["appearance"] == nil && images[1]["appearance"] == "dark")
            for image in images {
                let filename = try #require(image["value"])
                let png = try #require(DrawShots.loadPNG(tmp.appendingPathComponent("Assets").appendingPathComponent(filename)))
                #expect(png.width == 1024 && png.height == 1024)
            }
        }
    }
}
