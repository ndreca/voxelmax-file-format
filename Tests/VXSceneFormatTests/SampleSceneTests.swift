import CryptoKit
import Foundation
import ImageIO
import XCTest

import VXSceneFormat

final class SampleSceneTests: XCTestCase {
    let root = URL(fileURLWithPath: #filePath).deletingLastPathComponent().deletingLastPathComponent().deletingLastPathComponent()

    func number(_ value: Any?) -> String {
        String(format: "%g", (value as? NSNumber)?.doubleValue ?? .nan)
    }

    func unzip(_ archive: String, _ name: String) throws -> Data {
        let process = Process()
        let pipe = Pipe()
        process.executableURL = URL(fileURLWithPath: "/usr/bin/unzip")
        process.arguments = ["-p", root.appendingPathComponent("Samples/\(archive)").path, "Beacon.vmax/\(name)"]
        process.standardOutput = pipe
        try process.run()
        let data = pipe.fileHandleForReading.readDataToEndOfFile()
        process.waitUntilExit()
        XCTAssertEqual(process.terminationStatus, 0)
        return data
    }

    func voxels(_ contents: Data) throws -> [[Int]] {
        let plist = try ObjectTranscoder.convert(contents, kind: .contents, to: .binaryPlist)
        let metadata = try XCTUnwrap(PropertyListSerialization.propertyList(from: plist, format: nil) as? [String: Any])
        let version = (metadata["v"] as? NSNumber)?.intValue ?? 0
        XCTAssertLessThan(version, 4)
        let chunks = try XCTUnwrap(metadata["chunks"] as? Data)
        let arrays = try XCTUnwrap(metadata["voxels"] as? [Data])
        XCTAssertEqual(chunks.count, 16 * arrays.count)
        var cells: [[Int]] = []
        for (i, data) in arrays.enumerated() {
            let base = (0..<4).map { axis in
                Int(Int32(littleEndian: chunks.subdata(in: (16 * i + 4 * axis)..<(16 * i + 4 * axis + 4)).withUnsafeBytes { $0.loadUnaligned(as: Int32.self) }))
            }
            let stride = version > 0 && base[3] == 1 ? 2 : 1
            let bytes = [UInt8](data)
            for local in 0..<(bytes.count / stride) {
                let colour = Int(bytes[local * stride + stride - 1])
                guard colour != 0 else { continue }
                var position = [0, 0, 0]
                for bit in 0..<5 {
                    for axis in 0..<3 { position[axis] |= ((local >> (3 * bit + axis)) & 1) << bit }
                }
                cells.append([base[0] + position[0], base[1] + position[1], base[2] + position[2], colour - 1])
            }
        }
        return cells.sorted { $0.lexicographicallyPrecedes($1) }
    }

    func palette(_ png: Data) throws -> [UInt8] {
        let source = try XCTUnwrap(CGImageSourceCreateWithData(png as CFData, nil))
        let image = try XCTUnwrap(CGImageSourceCreateImageAtIndex(source, 0, nil))
        XCTAssertEqual(image.bitsPerPixel, 32)
        XCTAssertEqual(image.height, 1)
        let pixels = try XCTUnwrap(image.dataProvider?.data as Data?)
        return [UInt8](pixels.prefix(4 * image.width))
    }

    func summary(contents: Data, png: Data, scene: Data, animations: Data) throws -> String {
        let cells = try voxels(contents)
        let rgba = try palette(png)
        let manifest = try XCTUnwrap(JSONSerialization.jsonObject(with: scene) as? [String: Any])
        let objects = try XCTUnwrap(manifest["objects"] as? [[String: Any]])
        var names: [String: String] = [:]
        for object in objects { names[(object["id"] as? String ?? "").uppercased()] = object["name"] as? String }
        let used = Set(cells.map { $0[3] }).sorted()
        let hex = { (bytes: ArraySlice<UInt8>) in bytes.map { String(format: "%02x", $0) }.joined() }
        let listing = cells.map { "\($0[0]) \($0[1]) \($0[2]) \($0[3])\n" }.joined()
        let bounds = [cells.map { $0[0] }.min()!, cells.map { $0[1] }.min()!, cells.map { $0[2] }.min()!,
                      cells.map { $0[0] }.max()!, cells.map { $0[1] }.max()!, cells.map { $0[2] }.max()!]
        var lines = [
            "voxels \(cells.count)",
            "voxel-sha256 " + hex(ArraySlice(SHA256.hash(data: Data(listing.utf8)))),
            "bounds " + bounds.map(String.init).joined(separator: " "),
            "colours " + used.map { c in "\(c):\(cells.filter { $0[3] == c }.count)" }.joined(separator: " "),
            "palette " + used.map { hex(rgba[(4 * $0)..<(4 * $0 + 4)]) }.joined(separator: " "),
            "palette-sha256 " + hex(ArraySlice(SHA256.hash(data: Data(rgba)))),
        ]
        let doc = try XCTUnwrap(JSONSerialization.jsonObject(with: animations) as? [String: Any])
        let clips = try XCTUnwrap(doc["clips"] as? [[String: Any]])
        lines.append("animation-format \(number(doc["format_version"])) clips \(clips.count)")
        for clip in clips {
            let markers = (clip["markers"] as? [[String: Any]] ?? []).map { "\($0["name"] as? String ?? "")@\(number($0["time"]))" }
            lines.append("clip \(clip["name"] as? String ?? "") duration \(number(clip["duration"])) fps \(number(clip["frameRate"])) "
                + "loop \(clip["loopMode"] as? String ?? "") markers \(markers.joined(separator: ","))")
            for track in clip["tracks"] as? [[String: Any]] ?? [] {
                let keys = (track["keyframes"] as? [[String: Any]] ?? []).map { key -> String in
                    let value = (key["value"] as? [String: Any])?["vector3"] as? [String: Any] ?? [:]
                    return number(key["time"]) + "=" + ["x", "y", "z"].map { number(value[$0]) }.joined(separator: ",")
                        + ":" + (key["interpolation"] as? String ?? "")
                }
                let target = (track["targetID"] as? String ?? "").uppercased()
                lines.append("track \(track["channel"] as? String ?? "") \(names[target] ?? "?") \(keys.joined(separator: ";"))")
            }
        }
        for action in doc["scene_composition"] as? [[String: Any]] ?? [] {
            let clip = clips.first { $0["id"] as? String == action["clip_id"] as? String }?["name"] as? String ?? "?"
            let target = (action["element_id"] as? String ?? "").uppercased()
            lines.append("plays \(clip) on \(names[target] ?? "?") at \(number(action["start_time"])) speed \(number(action["playback_speed"]))")
        }
        return lines.joined(separator: "\n") + "\n"
    }

    func testBeaconEncodingsMatchTheSharedSummary() throws {
        let expected = try String(contentsOf: root.appendingPathComponent("interop/vectors/beacon-summary.txt"), encoding: .utf8)
        let scene = root.appendingPathComponent("Samples/Beacon.vmax")
        let file = { (name: String) in try Data(contentsOf: scene.appendingPathComponent(name)) }
        let compact = try file("contents.vmaxb")
        let original = try unzip("Beacon.vmax.zip", "contents.vmaxb")
        XCTAssertFalse(SceneFileEncoding.isNewFormat(original))
        XCTAssertTrue(SceneFileEncoding.isNewFormat(compact))
        let inputs = [
            compact,
            try unzip("Beacon-compact.vmax.zip", "contents.vmaxb"),
            original,
            try ObjectTranscoder.convert(original, kind: .contents, to: .compact),
            try ObjectTranscoder.convert(compact, kind: .contents, to: .original),
        ]
        for contents in inputs {
            XCTAssertEqual(try summary(contents: contents, png: file("palette.png"), scene: file("scene.json"),
                                       animations: file("animations.vmaxa")), expected)
        }
        XCTAssertEqual(try unzip("Beacon.vmax.zip", "palette.png"), try file("palette.png"))
        XCTAssertEqual(try unzip("Beacon.vmax.zip", "animations.vmaxa"), try file("animations.vmaxa"))
    }
}
