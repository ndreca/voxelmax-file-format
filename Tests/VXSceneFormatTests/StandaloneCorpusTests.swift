import Foundation
import XCTest

@testable import VXSceneFormat

final class StandaloneCorpusTests: XCTestCase {
    enum Part: String {
        case contents, archive, snapshots, scene

        init?(_ name: String) {
            if name == "scene.vmaxhb" { self = .scene; return }
            func matches(_ prefix: String, _ suffix: String) -> Bool {
                name.hasPrefix(prefix) && name.hasSuffix(suffix) &&
                    name.dropFirst(prefix.count).dropLast(suffix.count).allSatisfy { $0.isASCII && $0.isNumber }
            }
            if matches("contents", ".vmaxb") { self = .contents }
            else if matches("history", ".vmaxhb") { self = .archive }
            else if matches("history", ".vmaxhvsb") { self = .snapshots }
            else { return nil }
        }
    }

    static var generated: [URL] {
        guard let root = ProcessInfo.processInfo.environment["VXSCENE_SCENES"] else { return [] }
        return ["Dense256", "Dense512", "MosqueX4"]
            .map { URL(fileURLWithPath: root).appendingPathComponent($0 + ".vmax") }
            .filter { FileManager.default.fileExists(atPath: $0.path) }
    }

    func each(_ selected: Set<String>?, includeSamples: Bool = false, _ body: (Part, URL, String) throws -> Void) throws {
        var paths = repository()
        if paths.isEmpty && includeSamples {
            let samples = URL(fileURLWithPath: #filePath).deletingLastPathComponent()
                .deletingLastPathComponent().deletingLastPathComponent().appendingPathComponent("Samples")
            if FileManager.default.fileExists(atPath: samples.path) {
                paths = try FileManager.default.contentsOfDirectory(at: samples, includingPropertiesForKeys: nil)
                    .filter { $0.pathExtension == "vmax" }.sorted { $0.lastPathComponent < $1.lastPathComponent }
            }
        }
        paths += Self.generated
        for scene in paths where selected == nil || selected!.contains(scene.deletingPathExtension().lastPathComponent) {
            let files = try FileManager.default.contentsOfDirectory(at: scene, includingPropertiesForKeys: nil).sorted { $0.lastPathComponent < $1.lastPathComponent }
            for file in files {
                let path = scene.deletingLastPathComponent().lastPathComponent + "/" + scene.lastPathComponent + "/" + file.lastPathComponent
                guard let type = Part(file.lastPathComponent) else { continue }
                do { try autoreleasepool { try body(type, file, path) } }
                catch { throw VXFormatError.malformed("\(path): \(error)") }
            }
        }
    }

    func repository() -> [URL] {
        var root = URL(fileURLWithPath: #filePath).deletingLastPathComponent()
        while root.path != "/", !FileManager.default.fileExists(atPath: root.appendingPathComponent("VoxelMax-UnitTests/TestScenes").path) {
            root.deleteLastPathComponent()
        }
        var result: [URL] = []
        for directory in ["VoxelMax-UnitTests/TestScenes", "VoxelMax-Shared/Art.scnassets"] {
            guard let files = FileManager.default.enumerator(at: root.appendingPathComponent(directory), includingPropertiesForKeys: nil) else { continue }
            for case let url as URL in files where url.pathExtension == "vmax" {
                files.skipDescendants()
                if FileManager.default.fileExists(atPath: url.appendingPathComponent("scene.json").path) { result.append(url) }
            }
        }
        return result.sorted { $0.path < $1.path }
    }

    private func checkConversionBytes(_ input: Data, path: String) throws {
        let first = try ObjectContentsFile.fromV1(input)
        guard try ObjectContentsFile.fromV1(input) == first else {
            throw VXFormatError.malformed("\(path): repeated fromV1 differs")
        }
        let older = try ObjectContentsFile.toV1(first)
        guard try ObjectContentsFile.toV1(first) == older else {
            throw VXFormatError.malformed("\(path): repeated toV1 differs")
        }
        let second = try ObjectContentsFile.fromV1(older)
        guard first == second else { throw VXFormatError.malformed("\(path): new bytes changed after an older copy") }
        guard try ObjectContentsFile.toV1(second) == older else {
            throw VXFormatError.malformed("\(path): older bytes changed after a second conversion")
        }
    }

    func testEmptyFileContentsConversionIsByteStable() throws {
        guard let scene = repository().first(where: { $0.lastPathComponent == "EmptyFile.vmax" }) else { throw XCTSkip("repository corpus unavailable") }
        let file = scene.appendingPathComponent("contents.vmaxb")
        try checkConversionBytes(Data(contentsOf: file), path: file.path)
    }

    func testEveryRepositoryContentsConversionIsByteStable() throws {
        let scenes = repository()
        if scenes.isEmpty { throw XCTSkip("repository corpus unavailable") }
        let names = Set(scenes.map { $0.deletingPathExtension().lastPathComponent })
        var count = 0
        try each(names) { type, url, path in
            guard type == .contents else { return }
            try checkConversionBytes(Data(contentsOf: url), path: path)
            count += 1
        }
        XCTAssertGreaterThan(count, 0)
        print("DETERMINISTIC_REPOSITORY_CONTENTS files=\(count) scenes=\(scenes.count)")
    }

    func testEveryFileRoundTrips() throws {
        var counts: [Part: Int] = [:]
        try each(nil, includeSamples: true) { type, url, _ in
            let source = try Data(contentsOf: url)
            if SceneFileEncoding.isNewFormat(source) {
                switch type {
                case .contents:
                    let older = try ObjectContentsFile.toV1(source)
                    let newer = try ObjectContentsFile.fromV1(older)
                    XCTAssertEqual(try ObjectContentsFile.toV1(newer), older)
                case .snapshots:
                    XCTAssertEqual(try ObjectSnapshotsFile.decode(source),
                                   try ObjectSnapshotsFile.decode(ObjectSnapshotsFile.fromV1(ObjectSnapshotsFile.toV1(source))))
                case .archive, .scene:
                    XCTFail("Unexpected compact undo-session archive")
                }
                counts[type, default: 0] += 1
                return
            }
            let raw = try V1File.plist(source)
            switch type {
            case .contents:
                let file = try ObjectContentsFile.fromV1(source)
                let parsed = try ObjectContentsFile.v1Contents(source)
                let decoded = try ObjectContentsFile.decode(file)
                let voxels = parsed.snapshots
                XCTAssertEqual(decoded.snapshots, voxels)
                XCTAssertEqual(try HistoryCoder.plistRoot(decoded.metadata) as? NSDictionary, try HistoryCoder.plistRoot(parsed.metadata) as? NSDictionary)
                let older = try ObjectContentsFile.toV1(file)
                guard (try HistoryCoder.plistRoot(source) as? NSDictionary)?.isEqual(try HistoryCoder.plistRoot(older)) == true else {
                    throw VXFormatError.malformed("older-copy contents property list differs")
                }
            case .snapshots:
                let file = try ObjectSnapshotsFile.fromV1(source)
                XCTAssertEqual(try ObjectSnapshotsFile.decode(file), try ObjectSnapshotsFile.v1Snapshots(source))
                guard (try HistoryCoder.plistRoot(source) as? NSArray)?.isEqual(try HistoryCoder.plistRoot(ObjectSnapshotsFile.toV1(file))) == true else {
                    throw VXFormatError.malformed("older-copy snapshot property list differs")
                }
            case .archive, .scene:
                XCTAssertFalse(ObjectContentsFile.isNewFormat(source))
                XCTAssertFalse(ObjectSnapshotsFile.isNewFormat(source))
                XCTAssertNotNil(try HistoryCoder.plistRoot(raw) as? NSDictionary)
                let copied = try Data(contentsOf: url)
                XCTAssertEqual(copied, source)
            }
            counts[type, default: 0] += 1
        }
        let count = counts.values.reduce(0, +)
        if count == 0 { throw XCTSkip("repository corpus unavailable") }
        print("STANDALONE_ROUND_TRIP files=\(count) contents=\(counts[.contents, default: 0]) snapshots=\(counts[.snapshots, default: 0]) unchangedObjectArchives=\(counts[.archive, default: 0]) unchangedSceneArchives=\(counts[.scene, default: 0])")
    }
    func testSmallSparseExampleModelsContentsStayWithinV1Size() throws {
        guard let scene = repository().first(where: { $0.lastPathComponent == "Example Models.vmax" }) else { throw XCTSkip("repository corpus unavailable") }
        for id in [44, 186, 214, 319, 337] {
            let old = try Data(contentsOf: scene.appendingPathComponent("contents\(id).vmaxb"))
            let raw = try V1File.plist(old)
            let object = try ObjectContentsFile.v1Contents(raw)
            let live = object.snapshots.map { snapshot in
                var value = snapshot
                value.v1Extras = nil
                return value
            }
            let file = try ObjectContentsFile.encode(metadata: object.metadata, snapshots: live)
            let v1Size = try V1File.lzfse(raw).count
            XCTAssertLessThanOrEqual(file.count, v1Size, "contents\(id)")
            XCTAssertLessThanOrEqual(try ObjectContentsFile.fromV1(old).count, v1Size + 9, "lossless import contents\(id)")
            XCTAssertEqual(try ObjectContentsFile.decode(file).snapshots, live)
        }
    }

    func testReleaseBenchmark() throws {
        let env = ProcessInfo.processInfo.environment
        guard let path = env["VX_FILE_BENCH"] else { throw XCTSkip("opt-in Release benchmark") }
        #if DEBUG
        XCTFail("Release build required")
        #else
        let iterations = max(1, Int(env["VX_FILE_REPS"] ?? "") ?? 7)
        let selected = env["VX_FILE_SCENES"].map { Set($0.split(separator: ",").map(String.init)) }
        let stream = try XCTUnwrap(OutputStream(toFileAtPath: path, append: false))
        stream.open()
        defer { stream.close() }
        var seen = 0
        try each(selected) { type, url, name in
            if let names = env["VX_FILE_PATHS"], !names.split(separator: "|").contains(Substring(name)) { return }
            guard type == .contents || type == .snapshots else { return }
            let input = try Data(contentsOf: url)
            let raw = try V1File.plist(input)
            let encode: () throws -> Data
            let decode: (Data) throws -> Void
            let oldRead: (Data) throws -> Void
            let converted: Data
            let preSnapshot: Bool
            let snapshotCount: Int
            switch type {
            case .contents:
                let contents = try ObjectContentsFile.v1Contents(raw)
                converted = try ObjectContentsFile.encode(metadata: contents.metadata, snapshots: contents.snapshots)
                let live = contents.snapshots.map { s in
                    var snapshot = s
                    snapshot.v1Extras = nil
                    return snapshot
                }
                snapshotCount = live.count
                encode = { try ObjectContentsFile.encode(metadata: contents.metadata, snapshots: live) }
                decode = { _ = try ObjectContentsFile.decode($0) }
                if live.isEmpty, let root = try HistoryCoder.plistRoot(contents.metadata) as? [String: Any] {
                    preSnapshot = (root["v"] as? NSNumber)?.intValue ?? 0 < 4
                } else { preSnapshot = false }
                oldRead = { data in
                    if preSnapshot { _ = try V1File.plist(data); return }
                    guard let root = try HistoryCoder.plistRoot(data) as? [String: Any],
                          let items = root["snapshots"] as? [[String: Any]] else { throw VXFormatError.malformed("v1 contents") }
                    _ = try items.map(HistoryCoder.snapshot)
                }
            case .snapshots:
                preSnapshot = false
                let archived = try ObjectSnapshotsFile.v1Snapshots(raw)
                converted = try ObjectSnapshotsFile.encode(archived)
                let live = archived.map { s in
                    var snapshot = s
                    snapshot.v1Extras = nil
                    return snapshot
                }
                snapshotCount = live.count
                encode = { try ObjectSnapshotsFile.encode(live) }
                decode = { _ = try ObjectSnapshotsFile.decode($0) }
                oldRead = { data in
                    guard let list = try HistoryCoder.plistRoot(data) as? [[String: Any]] else { throw VXFormatError.malformed("snapshot list") }
                    _ = try list.map(HistoryCoder.snapshot)
                }
            case .archive, .scene:
                return
            }
            let old = try V1File.lzfse(raw)
            let new = try encode()
            try oldRead(old)
            try decode(new)
            func us(_ body: () throws -> Void) rethrows -> Double {
                let t = DispatchTime.now().uptimeNanoseconds
                try autoreleasepool(invoking: body)
                return Double(DispatchTime.now().uptimeNanoseconds - t) / 1000
            }
            func load() -> Double {
                var value = 0.0
                return getloadavg(&value, 1) == 1 ? value : -1
            }
            let start = load()
            var a: [Double] = [], b: [Double] = [], c: [Double] = [], d: [Double] = [], inflate: [Double] = []
            for i in 0..<iterations {
                func v1() throws {
                    a.append(try us { _ = try V1File.lzfse(raw) })
                    c.append(try us { try oldRead(old) })
                }
                func candidate() throws {
                    b.append(try us { _ = try encode() })
                    d.append(try us { try decode(new) })
                }
                if i.isMultiple(of: 2) { try v1(); try candidate() } else { try candidate(); try v1() }
                inflate.append(try us { _ = try V1File.plist(old) })
            }
            let row: [String: Any] = ["path": name, "type": type.rawValue, "preSnapshot": preSnapshot, "snapshotCount": snapshotCount, "inputBytes": input.count, "plistBytes": raw.count,
                "v1Bytes": old.count, "newBytes": new.count, "convertedBytes": converted.count,
                "v1Encode": a, "newEncode": b, "v1Decode": c, "newDecode": d, "v1Inflate": inflate, "startLoad": start, "endLoad": load()]
            let line = try JSONSerialization.data(withJSONObject: row) + Data([10])
            try line.withUnsafeBytes { raw in
                var i = 0
                while i < raw.count {
                    let n = stream.write(raw.bindMemory(to: UInt8.self).baseAddress! + i, maxLength: raw.count - i)
                    guard n > 0 else { throw VXFormatError.io("benchmark output") }
                    i += n
                }
            }
            seen += 1
        }
        XCTAssertGreaterThan(seen, 0)
        #endif
    }
}
