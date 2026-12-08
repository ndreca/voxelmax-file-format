import CryptoKit
import Foundation
import XCTest

@testable import VXSceneFormat

enum VectorSummary {
    static func hex<S: Sequence>(_ bytes: S) -> String where S.Element == UInt8 { bytes.map { String(format: "%02x", $0) }.joined() }
    static func sha(_ data: Data) -> String { hex(SHA256.hash(data: data)) }
    static func vector(_ v: SIMD4<Int>) -> String { "\(v.x),\(v.y),\(v.z),\(v.w)" }
    static func vector<T: SIMD>(_ v: T) -> String { (0..<T.scalarCount).map { "\(v[$0])" }.joined(separator: ",") }

    static func canonical(_ value: Any, into out: inout Data) throws {
        func text(_ s: String) { out.append(Data(s.utf8)) }
        switch value {
        case let n as NSNumber:
            if CFGetTypeID(n) == CFBooleanGetTypeID() { text(n.boolValue ? "T" : "F") }
            else if CFNumberIsFloatType(n) {
                if String(cString: n.objCType) == "f" { text("f" + String(format: "%08x", n.floatValue.bitPattern)) }
                else { text("r" + String(format: "%016llx", n.doubleValue.bitPattern)) }
            } else if n.compare(NSNumber(value: Int64.max)) == .orderedDescending { text("i\(n.uint64Value)") }
            else { text("i\(n.int64Value)") }
        case let s as String:
            let u = Data(s.utf8)
            text("s\(u.count):")
            out.append(u)
        case let d as Data:
            text("d\(d.count):")
            out.append(d)
        case let d as Date: text("t" + String(format: "%016llx", d.timeIntervalSinceReferenceDate.bitPattern))
        case let a as [Any]:
            text("[")
            for item in a { try canonical(item, into: &out); text(",") }
            text("]")
        case let m as [String: Any]:
            text("{")
            for key in m.keys.sorted(by: { Array($0.utf8).lexicographicallyPrecedes(Array($1.utf8)) }) {
                try canonical(key, into: &out)
                text("=")
                try canonical(m[key]!, into: &out)
                text(",")
            }
            text("}")
        default: throw VXFormatError.malformed("unsupported property list value")
        }
    }

    static func unmorton(_ index: Int, bits: Int) -> SIMD3<Int> {
        var p = SIMD3<Int>.zero
        for bit in 0..<bits { for axis in 0..<3 { p[axis] |= ((index >> (3 * bit + axis)) & 1) << bit } }
        return p
    }

    static func legacyCells(_ root: [String: Any]) throws -> [[Int]] {
        let version = (root["v"] as? NSNumber)?.intValue ?? 0
        guard let chunks = root["chunks"] as? Data, let arrays = root["voxels"] as? [Data], chunks.count == 16 * arrays.count else {
            throw VXFormatError.malformed("legacy voxel arrays")
        }
        var cells: [[Int]] = []
        for (i, data) in arrays.enumerated() {
            func int32(_ at: Int) -> Int { Int(Int32(bitPattern: chunks[16 * i + at..<16 * i + at + 4].reversed().reduce(0) { $0 << 8 | UInt32($1) })) }
            let stride = version >= 1 && int32(12) == 1 ? 2 : 1
            guard data.count % stride == 0, data.count / stride <= ChunkVoxels.voxelsPerChunk else { throw VXFormatError.malformed("legacy chunk size") }
            let bytes = [UInt8](data)
            for local in 0..<(bytes.count / stride) {
                let colour = Int(bytes[local * stride + stride - 1])
                guard colour != 0 else { continue }
                let p = unmorton(local, bits: 5)
                cells.append([int32(0) + p.x, int32(4) + p.y, int32(8) + p.z, stride == 2 ? Int(bytes[local * 2]) : 0, colour])
            }
        }
        return cells
    }

    static func snapshotCells(_ snapshots: [HistorySnapshot]) -> [[Int]] {
        var latest: [Int: HistorySnapshot] = [:]
        for s in snapshots { latest[s.chunk] = s }
        var cells: [[Int]] = []
        for s in latest.values {
            guard let voxels = s.voxels else { continue }
            let origin = unmorton(s.chunk, bits: 4) &* 32
            let bytes = [UInt8](voxels.data)
            for j in 0..<voxels.count where bytes[2 * j + 1] != 0 {
                let p = origin &+ unmorton(voxels.first + j, bits: 5)
                cells.append([p.x, p.y, p.z, Int(bytes[2 * j]), Int(bytes[2 * j + 1])])
            }
        }
        return cells
    }

    static func read(_ data: Data, contents: Bool) throws -> (metadata: Data?, snapshots: [HistorySnapshot]) {
        if data.starts(with: VXCFile.magic) {
            if contents { return try ObjectContentsFile.decode(data) }
            return (nil, try ObjectSnapshotsFile.decode(data))
        }
        if contents { return try ObjectContentsFile.v1Contents(data) }
        return (nil, try ObjectSnapshotsFile.v1Snapshots(V1File.plist(data)))
    }

    static func text(_ data: Data, contents: Bool) throws -> String {
        let (metadata, snapshots) = try read(data, contents: contents)
        var lines = ["kind " + (contents ? "contents" : "history")]
        var root: [String: Any] = [:]
        if let metadata {
            guard let dict = try PropertyListSerialization.propertyList(from: metadata, format: nil) as? [String: Any] else {
                throw VXFormatError.malformed("object metadata")
            }
            root = dict
            var dump = Data()
            try canonical(root, into: &dump)
            lines.append("metadata \(sha(dump))")
        }
        lines.append("snapshots \(snapshots.count)")
        for (i, s) in snapshots.enumerated() {
            lines.append("snapshot \(i) session \(s.session) chunk \(s.chunk) type \(s.type)")
            if let v = s.voxels {
                lines.append(v.data.isEmpty ? "voxels empty first \(v.first)" : "voxels first \(v.first) count \(v.count) \(sha(v.data))")
            } else {
                lines.append("voxels absent")
            }
            let t = s.stats
            let region = t.extentRegion.map { "\(vector($0.min)) \(vector($0.max)) \($0.flat ? 1 : 0)" } ?? "none"
            lines.append("stats count \(t.count) scount \(t.selectedCount) order \(t.extentOrder) min \(vector(t.min)) max \(vector(t.max)) "
                + "smin \(vector(t.selectedMin)) smax \(vector(t.selectedMax)) emin \(vector(t.extentMin)) emax \(vector(t.extentMax)) "
                + "region \(region) psum \(t.positionSum.map { vector($0) } ?? "none") ecnt \(t.extentCount.map { "\($0)" } ?? "none") "
                + "spsum \(t.selectedPositionSum.map { vector($0) } ?? "none")")
            func mask(_ d: Data?) -> String { d.map { $0.isEmpty ? "empty" : sha($0) } ?? "absent" }
            lines.append(s.masks.map { "masks occupied \(mask($0.occupied)) deselected \(mask($0.deselected))" } ?? "masks absent")
            lines.append("extras " + (s.v1Extras.map { hex($0) } ?? "none"))
        }
        if contents {
            let legacy = ((root["v"] as? NSNumber)?.intValue ?? 0) < 4
            let cells = try (legacy ? legacyCells(root) : snapshotCells(snapshots)).sorted { $0.lexicographicallyPrecedes($1) }
            let listing = cells.map { $0.map(String.init).joined(separator: " ") + "\n" }.joined()
            lines.append("geometry \(cells.count) \(sha(Data(listing.utf8)))")
        }
        return lines.joined(separator: "\n") + "\n"
    }
}

final class VectorTests: XCTestCase {
    static let directory = URL(fileURLWithPath: #filePath).deletingLastPathComponent().appendingPathComponent("../../interop/vectors").standardized

    struct Vector {
        let file: String
        let contents: Bool
        let data: Data
        let summary: String?
    }

    func testCheckedInVectorsDecodeToTheirSummaries() throws {
        let manifest = try String(contentsOf: Self.directory.appendingPathComponent("manifest.txt"), encoding: .utf8)
        var checked = 0
        for line in manifest.split(separator: "\n") where !line.hasPrefix("#") {
            let fields = line.split(separator: " ").map(String.init)
            XCTAssertEqual(fields.count, 3, line.description)
            let data = try Data(contentsOf: Self.directory.appendingPathComponent(fields[0]))
            let contents = fields[1] == "contents"
            if fields[2] == "error" {
                XCTAssertThrowsError(try VectorSummary.text(data, contents: contents), fields[0])
            } else {
                let expected = try String(contentsOf: Self.directory.appendingPathComponent("expected/" + fields[2]), encoding: .utf8)
                XCTAssertEqual(try VectorSummary.text(data, contents: contents), expected, fields[0])
            }
            checked += 1
        }
        XCTAssertGreaterThan(checked, 50)
    }

    func testReaderLimitVectors() throws {
        let limits = Self.directory.appendingPathComponent("limits")
        var differ: [String] = []
        for line in try String(contentsOf: limits.appendingPathComponent("manifest.txt"), encoding: .utf8).split(separator: "\n") {
            let fields = line.split(separator: " ").map(String.init)
            guard fields[1] != "scene" else { continue }
            let data = try Data(contentsOf: limits.appendingPathComponent(fields[0]))
            let contents = fields[1] == "contents"
            if fields[2] == "error" {
                if (try? VectorSummary.read(data, contents: contents)) != nil { differ.append(fields[0]) }
            } else if try String(contentsOf: limits.appendingPathComponent(fields[2]), encoding: .utf8) != (try? VectorSummary.text(data, contents: contents)) {
                differ.append(fields[0])
            }
        }
        XCTAssertEqual(differ, ["plist-shared.plist.vmaxb", "plist-depth-101.plist.vmaxb", "uid-metadata.plist.vmaxb"])
    }

    func testSnapshotsTheOriginalEncodingCannotHoldAreNotWritten() throws {
        for name in ["history-dense-planes", "history-sparse-planes", "history-pair-runs", "history-mask-example"] {
            let compact = try Data(contentsOf: Self.directory.appendingPathComponent("\(name).compact.vmaxhvsb"))
            XCTAssertNoThrow(try ObjectSnapshotsFile.decode(compact), name)
            for encoding in [ObjectTranscoder.Encoding.original, .binaryPlist] {
                XCTAssertThrowsError(try ObjectTranscoder.convert(compact, kind: .history, to: encoding), "\(name) \(encoding)")
            }
        }
    }

    func testSnapshotsAreNotWrittenWithFewerVoxels() throws {
        var pairs = Data(count: 2 * ChunkVoxels.voxelsPerChunk)
        for i in stride(from: 0, to: ChunkVoxels.voxelsPerChunk, by: 8) {
            pairs[2 * i] = 1
            pairs[2 * i + 1] = UInt8(1 + i % 200)
        }
        let voxels = ChunkVoxels(first: 0, data: pairs)
        func compact(count: Int, type: Int = 0, selected: Int = 0) throws -> Data {
            let stats = Self.stats(0, ChunkVoxels.voxelsPerChunk - 1, count: count, selected: selected)
            return try ObjectSnapshotsFile.encode([HistorySnapshot(session: 1, chunk: 0, type: type, stats: stats, voxels: voxels)])
        }
        for (count, type, selected) in [(0, 0, 0), (0, 5, 4096)] {
            let input = try compact(count: count, type: type, selected: selected)
            XCTAssertEqual(try ObjectSnapshotsFile.decode(input).first?.voxels, voxels)
            for encoding in [ObjectTranscoder.Encoding.original, .binaryPlist] {
                XCTAssertThrowsError(try ObjectTranscoder.convert(input, kind: .history, to: encoding), "count \(count) type \(type) \(encoding)")
            }
        }
        for (count, type, selected) in [(1, 0, 0), (9999, 0, 0), (5000, 5, 1), (5000, 5, 4097)] {
            let original = try ObjectTranscoder.convert(try compact(count: count, type: type, selected: selected), kind: .history, to: .original)
            XCTAssertEqual(try ObjectSnapshotsFile.v1Snapshots(V1File.plist(original)).first?.voxels, voxels, "count \(count) type \(type)")
        }
    }

    static func readBackEntry(_ snapshot: HistorySnapshot) throws -> PlistValue {
        let entry = SnapshotFileFields.generated(snapshot)
        guard let written = try PropertyListSerialization.propertyList(from: PlistValue.binary(entry), format: nil) as? [String: Any] else {
            throw VXFormatError.malformed("entry")
        }
        func occupied(_ voxels: ChunkVoxels?) -> Int { voxels.map { v in (0..<v.count).filter { v.data[v.data.startIndex + 2 * $0] | v.data[v.data.startIndex + 2 * $0 + 1] != 0 }.count } ?? 0 }
        let (read, valid) = try HistoryCoder.snapshot(written)
        guard valid, occupied(read.voxels) >= occupied(snapshot.voxels) else { throw VXFormatError.malformed("entry") }
        return entry
    }

    static func sameDecision(_ snapshot: HistorySnapshot) -> Bool? {
        switch (Result { try PlistValue.binary(readBackEntry(snapshot)) }, Result { try PlistValue.binary(SnapshotFileFields.olderEntry(snapshot)) }) {
        case (.success(let a), .success(let b)): return a == b ? true : nil
        case (.failure, .failure): return false
        default: return nil
        }
    }

    func testOriginalEncodingChecksMatchReadingTheEntryBack() throws {
        var state: UInt64 = 29
        func random(_ n: Int) -> Int {
            guard n > 1 else { return 0 }
            state &+= 0x9E37_79B9_7F4A_7C15
            var z = state
            z = (z ^ (z >> 30)) &* 0xBF58_476D_1CE4_E5B9
            z = (z ^ (z >> 27)) &* 0x94D0_49BB_1331_11EB
            return Int((z ^ (z >> 31)) % UInt64(n))
        }
        let edges = [-2, -1, 0, 1, 2, 7, 31, 4095, 4096, 32766, 32767, 32768]
        func value(_ near: Int) -> Int { random(3) == 0 ? edges[random(edges.count)] : near }
        var accepted = 0, refused = 0
        for _ in 0..<6000 {
            let type = [0, 1, 5, 5, 3][random(5)]
            let first = random(4) == 0 ? edges[random(edges.count)] : random(32768)
            let last = random(4) == 0 ? edges[random(edges.count)] : first + random(min(64, 32768 - first))
            let sFirst = value(first + random(4)), sLast = value(max(sFirst, last - random(4)))
            let count = [0, 0, 1, 5, 400, -1][random(6)], selected = [0, 0, 1, 3, -1][random(5)]
            func w(_ v: Int) -> SIMD4<Int> { SIMD4(random(2), random(2), random(2), v) }
            let extent = random(3) == 0 ? (value(first), value(last)) : (first, last)
            let stats = SnapshotStats(count: count, selectedCount: selected, min: w(first), max: w(last),
                                      extentMin: random(2) == 0 ? w(extent.0) : SIMD4(0, 0, 0, extent.0), extentMax: w(extent.1),
                                      selectedMin: w(sFirst), selectedMax: w(sLast), extentOrder: random(8), extentRegion: nil,
                                      positionSum: random(2) == 0 ? nil : [1, -2, 3], extentCount: random(2) == 0 ? nil : 4, selectedPositionSum: nil)
            let span = type == 5 ? (selected > 0 ? sLast - sFirst + 1 : 0) : last - first + 1
            let length = max(0, [span, span, span + 1, span - 1, 0, 3][random(6)])
            var pairs = Data(count: 2 * min(length, 32768))
            if random(3) > 0 { for _ in 0..<random(9) where !pairs.isEmpty { pairs[random(pairs.count)] = UInt8(1 + random(255)) } }
            let voxels = random(6) == 0 ? nil : ChunkVoxels(first: max(0, type == 5 ? sFirst : first), data: pairs)
            let masks = random(4) == 0 ? try SnapshotLayerMasks(occupied: Data(repeating: 1, count: 256), deselected: nil) : nil
            let chunk = random(8) == 0 ? edges[random(edges.count)] : random(4096)
            let snapshot = HistorySnapshot(session: random(5), chunk: chunk, type: type, stats: stats, voxels: voxels, masks: masks)
            switch Self.sameDecision(snapshot) {
            case true?: accepted += 1
            case false?: refused += 1
            case nil: XCTFail("\(snapshot)")
            }
        }
        XCTAssertGreaterThan(accepted, 1000)
        XCTAssertGreaterThan(refused, 1000)
        for file in try FileManager.default.contentsOfDirectory(atPath: Self.directory.path) where file.contains(".compact") && file.hasSuffix(".vmaxhvsb") {
            guard let snapshots = try? ObjectSnapshotsFile.decode(Data(contentsOf: Self.directory.appendingPathComponent(file))) else { continue }
            for snapshot in snapshots where snapshot.v1Extras == nil { XCTAssertNotNil(Self.sameDecision(snapshot), file) }
        }
    }

    func testWriteVectors() throws {
        guard ProcessInfo.processInfo.environment["VXSCENE_WRITE_VECTORS"] == "1" else { throw XCTSkip("set VXSCENE_WRITE_VECTORS=1 to regenerate") }
        let vectors = try Self.build()
        let fm = FileManager.default
        let expected = Self.directory.appendingPathComponent("expected")
        try? fm.removeItem(at: expected)
        try fm.createDirectory(at: expected, withIntermediateDirectories: true)
        let reject = Self.directory.appendingPathComponent("reject")
        try? fm.removeItem(at: reject)
        try fm.createDirectory(at: reject, withIntermediateDirectories: true)
        for name in try fm.contentsOfDirectory(atPath: Self.directory.path) where name.contains(".vmaxb") || name.contains(".vmaxhvsb") {
            if name != "one-voxel.vmaxhvsb" { try fm.removeItem(at: Self.directory.appendingPathComponent(name)) }
        }
        var manifest = "# file kind expected-summary-or-error; generated by Tests/VXSceneFormatTests/VectorTests.swift\n"
        for v in vectors {
            let file = v.summary == nil ? "reject/" + v.file : v.file
            try v.data.write(to: Self.directory.appendingPathComponent(file))
            let kind = v.contents ? "contents" : "history"
            if let summary = v.summary {
                var name = String(v.file.split(separator: ".")[0]) + ".txt"
                if let existing = try? String(contentsOf: expected.appendingPathComponent(name), encoding: .utf8), existing != summary {
                    name = v.file.split(separator: ".").dropLast().joined(separator: ".") + ".txt"
                }
                let path = expected.appendingPathComponent(name)
                if !fm.fileExists(atPath: path.path) { try summary.write(to: path, atomically: true, encoding: .utf8) }
                manifest += "\(v.file) \(kind) \(name)\n"
            } else {
                manifest += "\(file) \(kind) error\n"
            }
        }
        try manifest.write(to: Self.directory.appendingPathComponent("manifest.txt"), atomically: true, encoding: .utf8)
    }

    static func split(_ w: Int) -> SIMD4<Int> { SIMD4(w & 4681, w & 9362, w & 18724, w) }

    static func stats(_ first: Int, _ last: Int, count: Int, selected: Int = 0) -> SnapshotStats {
        SnapshotStats(count: count, selectedCount: selected, min: split(first), max: split(last), extentMin: split(first), extentMax: split(last),
                      selectedMin: selected > 0 ? split(first) : [32, 32, 32, -1], selectedMax: selected > 0 ? split(last) : [-1, -1, -1, -1],
                      extentOrder: 5, extentRegion: nil, positionSum: nil, extentCount: nil, selectedPositionSum: nil)
    }

    static func rich(_ first: Int, _ last: Int) -> SnapshotStats {
        SnapshotStats(count: 67, selectedCount: 3, min: [0, 2, 0, first], max: [1, 2, 4, last],
                                         extentMin: [-8, 3, 5, 102], extentMax: [64, 96, 28, 3], selectedMin: [1, 2, 3, 3],
                                         selectedMax: [4, 5, 6, 6], extentOrder: 7,
                                         extentRegion: SnapshotRegion(min: [-3, 4, 8], max: [16, 21, 47], flat: true),
                                         positionSum: [Int64.min, 0, Int64.max], extentCount: 12, selectedPositionSum: [-4, 5, 6])
    }

    static func pairs(_ count: Int, _ f: (Int) -> (UInt8, UInt8)) -> Data {
        var d = Data(capacity: 2 * count)
        for i in 0..<count { let (a, b) = f(i); d.append(a); d.append(b) }
        return d
    }

    static func snapshot(_ session: Int, _ chunk: Int, _ type: Int, _ first: Int, _ data: Data?, masks: SnapshotLayerMasks? = nil, stats: SnapshotStats? = nil) -> HistorySnapshot {
        let count = (data?.count ?? 0) / 2
        let bytes = [UInt8](data ?? Data())
        let occupied: Int = stride(from: 1, to: bytes.count, by: 2).reduce(0) { $0 + (bytes[$1] != 0 ? 1 : 0) }
        return HistorySnapshot(session: session, chunk: chunk, type: type,
                               stats: stats ?? Self.stats(first, first + max(count, 1) - 1, count: occupied),
                               voxels: data.map { ChunkVoxels(first: first, data: $0) }, masks: masks)
    }

    static func random(_ seed: inout UInt32) -> UInt8 {
        seed = seed &* 1_103_515_245 &+ 12345
        return UInt8(truncatingIfNeeded: seed >> 16)
    }

    static func mask(_ f: (Int) -> UInt8) -> Data { Data((0..<256).map(f)) }

    static func plist(_ v: Any) throws -> Data { try PropertyListSerialization.data(fromPropertyList: v, format: .binary, options: 0) }

    static func metadata(padding: Int = 0) throws -> Data {
        var root: [String: Any] = [
            "v": 4, "uuid": "6F9619FF-8B86-D011-B42D-00C04FC964FF", "eo": 9, "snapshots": [Any](),
            "brush": ["c": 3, "s": NSNumber(value: Float(1.5)), "n": "Brush ✏️"],
            "tools": ["m": "build", "x": true, "y": false, "d": Date(timeIntervalSinceReferenceDate: 12345.5)],
            "cam": ["p": [NSNumber(value: Float(1)), NSNumber(value: Float(2.5)), NSNumber(value: Float(-3))], "f": 0.1 as Double],
            "bbr": [["k": Data([1, 2, 3]), "i": -5]], "big": NSNumber(value: Int64.max), "neg": Int64.min,
        ]
        if padding > 0 { root["pad"] = Data((0..<padding).map { UInt8(($0 / 7) % 13) }) }
        return try plist(root)
    }

    static func masksSet() throws -> [SnapshotLayerMasks?] {
        let sparse = mask { $0 == 5 ? 0x80 : $0 == 200 ? 3 : 0 }
        let dense = mask { UInt8(($0 * 7) % 255 + 1) }
        let zero = Data(count: 256)
        return [nil, try SnapshotLayerMasks(occupied: sparse, deselected: Data()), try SnapshotLayerMasks(occupied: sparse, deselected: zero),
                try SnapshotLayerMasks(occupied: dense, deselected: nil), try SnapshotLayerMasks(occupied: nil, deselected: dense),
                try SnapshotLayerMasks(occupied: Data(), deselected: dense)]
    }

    static func modeSnapshots() throws -> [HistorySnapshot] {
        var seed: UInt32 = 7
        let dense = pairs(4096) { (UInt8($0 % 2), UInt8($0 % 3 + 1)) }
        let sparse = pairs(3000) { $0 % 7 == 0 ? (2, UInt8($0 % 5 + 1)) : (0, 0) }
        let literal = pairs(3000) { _ in (random(&seed), random(&seed) | 1) }
        let full = pairs(32768) { (0, UInt8(($0 / 3) % 16 + 1)) }
        let m = try masksSet()
        return [snapshot(1, 0, 4, 0, dense, masks: m[1]), snapshot(1, 1, 4, 100, sparse, masks: m[2]), snapshot(1, 2, 4, 50, literal),
                snapshot(1, 3, 4, 0, nil), snapshot(1, 4, 4, 777, Data(), masks: m[3]), snapshot(1, 5, 4, 60, literal, masks: m[3]),
                snapshot(1, 9, 4, 0, dense, stats: rich(0, 4095)), snapshot(1, 4095, 4, 0, full, masks: m[5])]
    }

    static func manySnapshots(types: [Int]) throws -> [HistorySnapshot] {
        var seed: UInt32 = 99
        let m = try masksSet()
        let big = pairs(32768) { (0, UInt8(($0 / 50) % 9 + 1)) }
        let noisy = pairs(20000) { _ in (random(&seed) & 7, random(&seed)) }
        let tiny = pairs(40) { (1, UInt8($0 % 2 + 1)) }
        return (0..<12).map { i in
            let data: Data? = [big, noisy, pairs(9000) { (0, UInt8(($0 + i) % 4)) }, big, nil, noisy, Data(), big][i % 8]
            let first = data?.isEmpty == false ? max(0, ChunkVoxels.voxelsPerChunk - data!.count / 2 - i) : i
            return snapshot(-3 + i, i * 300, types[i % types.count], first, i == 11 ? tiny : data, masks: m[i % m.count], stats: i == 2 ? rich(first, first + 8999) : nil)
        }
    }

    static func extrasV1(history: Bool) throws -> Data {
        let st: [String: Any] = ["count": 2, "scount": 0, "min": [1, 0, 0, 1], "max": [0, 1, 0, 2], "smin": [32, 32, 32, -1],
                                 "smax": [-1, -1, -1, -1], "emin": [1, 0, 0, 1], "extent": ["o": 5, "r": ["min": [0, 0, 0], "max": [1, 1, 0]]],
                                 "ecnt": 3.0 as Double]
        let empty: [String: Any] = ["count": 0, "scount": 0, "min": [0, 0, 0, 0], "max": [0, 0, 0, 0], "smin": [0, 0, 0, 0],
                                    "smax": [0, 0, 0, 0], "extent": ["o": 5]]
        let entries: [[String: Any]] = [
            ["s": ["id": ["c": 1, "s": 2, "t": 4], "st": st, "ds": Data([1, 3, 0, 0]), "note": "kept", "lc": Data(count: 256)], "w": 1],
            ["s": ["id": ["c": 2, "s": 2, "t": 4, "x": NSNumber(value: Float(0.5))], "st": empty, "ds": Data()]],
            ["s": ["id": ["c": 3, "s": -2, "t": 5], "st": stats(4, 6, count: 3, selected: 2).plist, "ds": Data([0, 1, 0, 2, 0, 3])], "z": Date(timeIntervalSince1970: 0)],
        ]
        if history { return try V1File.lzfse(plist(entries)) }
        return try V1File.lzfse(plist(["v": 4, "uuid": "00000000-0000-0000-0000-000000000001", "eo": 5, "snapshots": entries, "keep": ["a": [1, 2.5]]]))
    }

    static func legacyV1(version: Int?) throws -> Data {
        var chunks = Data()
        func put(_ v: Int32) { withUnsafeBytes(of: v.littleEndian) { chunks.append(contentsOf: $0) } }
        put(0); put(32); put(-64); put(version == nil ? 0 : 1)
        put(96); put(0); put(0); put(0)
        let extended = version == nil ? Data([0, 4, 0, 0, 5]) : Data([3, 2, 0, 0, 9, 7, 1, 1])
        var root: [String: Any] = ["uuid": "00000000-0000-0000-0000-00000000000A", "eo": 7, "chunks": chunks, "voxels": [extended, Data([0, 0, 0, 0, 0, 0, 0, 6])]]
        if let version { root["v"] = version }
        return try V1File.lzfse(plist(root))
    }

    static func record(_ tag: UInt8, _ payload: [UInt8], stored: Int? = nil, raw: Int? = nil) -> [UInt8] {
        func varint(_ n: Int) -> [UInt8] {
            var out: [UInt8] = [], v = n
            while v >= 128 { out.append(UInt8(v & 127) | 128); v >>= 7 }
            return out + [UInt8(v)]
        }
        let header = [tag] + (stored.map(varint) ?? []) + (raw.map(varint) ?? [])
        let crc = CRC32C.checksum(header, seed: CRC32C.checksum(payload))
        return header + payload + withUnsafeBytes(of: crc.littleEndian) { Array($0) }
    }

    static func compact(_ records: [(UInt8, [UInt8])], history: Bool = true) -> Data {
        var out = VXCFile.magic
        for (i, r) in records.enumerated() {
            let more = i + 1 < records.count
            let tag = (history ? 0xc0 : 0x80) | r.0 | (more ? 0x20 : 0)
            out += record(tag, r.1, stored: more ? r.1.count : nil)
        }
        return Data(out)
    }

    static func descriptor(session: Int32 = 1, chunk: UInt16 = 0, type: UInt8 = 4, mode: UInt8, first: UInt16, count: UInt16, occupied: UInt16,
                           offset: UInt32, length: UInt32, crc: UInt32) -> [UInt8] {
        var w = ByteWriter()
        w.u32(UInt32(bitPattern: session)); w.u16(chunk); w.u8(type); w.u8(mode); w.u16(first); w.u16(count); w.u16(occupied)
        w.u32(offset); w.u32(length); w.u32(crc)
        return w.bytes
    }

    static let plainStats: [UInt8] = [0, 0, 2, 0, 10, 0, 0, 0, 0]

    static func index(_ descriptors: [[UInt8]], stats: [[UInt8]]? = nil, tail: [UInt8] = []) -> [UInt8] {
        var w = ByteWriter()
        w.u32(UInt32(descriptors.count))
        return w.bytes + descriptors.flatMap { $0 } + (stats ?? Array(repeating: plainStats, count: descriptors.count)).flatMap { $0 } + tail
    }

    static func handBuilt() -> [(String, Data, Bool)] {
        let pair: [UInt8] = [2, 9]
        let crc = CRC32C.checksum(pair)
        let good = descriptor(mode: 4, first: 0, count: 1, occupied: 1, offset: 0, length: 2, crc: crc)
        let sidx = index([good])
        let planes: [UInt8] = [1, 2, 1, 9]
        let planesCRC = CRC32C.checksum([UInt8]([2, 9, 2, 9]))
        let bitmap: [UInt8] = [0b0000_0101, 1, 2, 1, 9]
        let bitmapCRC = CRC32C.checksum([UInt8]([2, 9, 0, 0, 2, 9]))
        let runs: [UInt8] = [0x02, 0x03, 0x04, 0x09]
        let runsCRC = CRC32C.checksum([UInt8]([0, 0, 0, 0, 4, 9, 4, 9]))
        var lz4Valid = VXCFile.magic
        lz4Valid += record(0xc3 | 0x20 | 0x08, [0x20, 2, 9], stored: 3, raw: 2)
        var lz4Bad = VXCFile.magic
        lz4Bad += record(0xc3 | 0x20 | 0x08, [0x10, 2, 0x05, 0x00], stored: 4, raw: 6)
        lz4Bad += record(0xc2, index([descriptor(mode: 4, first: 0, count: 3, occupied: 3, offset: 0, length: 6, crc: 0)]))
        lz4Valid += record(0xc2, sidx)
        return [
            ("history-raw-records.compact.vmaxhvsb", compact([(3, pair), (2, sidx)]), true),
            ("history-index-first.compact.vmaxhvsb", compact([(2, sidx), (3, pair)]), true),
            ("history-lz4-run.compact.vmaxhvsb", Data(lz4Valid), true),
            ("history-dense-planes.compact.vmaxhvsb", compact([(3, planes), (2, index([descriptor(mode: 1, first: 4, count: 2, occupied: 2, offset: 0, length: 4, crc: planesCRC)]))]), true),
            ("history-sparse-planes.compact.vmaxhvsb", compact([(3, bitmap), (2, index([descriptor(mode: 2, first: 0, count: 3, occupied: 2, offset: 0, length: 5, crc: bitmapCRC)]))]), true),
            ("history-pair-runs.compact.vmaxhvsb", compact([(3, runs), (2, index([descriptor(mode: 5, first: 10, count: 4, occupied: 4, offset: 0, length: 4, crc: runsCRC)]))]), true),
            ("history-mask-example.compact.vmaxhvsb", compact([(2, index([descriptor(mode: 0, first: 0, count: 0, occupied: 0, offset: 0, length: 0, crc: 0),
                                                                          descriptor(mode: 0, first: 0, count: 0, occupied: 0, offset: 0, length: 0, crc: 0),
                                                                          descriptor(mode: 0, first: 0, count: 0, occupied: 0, offset: 0, length: 0, crc: 0)])),
                                                              (5, [0x00, 0x07, 0x01, 0x05, 0x80, 0x0e, 0x00])]), true),
            ("bad-lz4-offset.compact.vmaxhvsb", Data(lz4Bad), false),
            ("bad-tag-code6.compact.vmaxhvsb", compact([(6, [1])]), false),
            ("bad-codec3.compact.vmaxhvsb", Data(VXCFile.magic + record(0xc2 | 0x18, sidx, raw: sidx.count)), false),
            ("bad-none-nonempty.compact.vmaxhvsb", compact([(0, []), (3, pair), (2, sidx)]), false),
            ("bad-run-without-index.compact.vmaxhvsb", compact([(3, pair)]), false),
            ("bad-mask-flags.compact.vmaxhvsb", compact([(2, sidx), (3, pair), (5, [0x10])]), false),
            ("bad-mask-trailing.compact.vmaxhvsb", compact([(2, sidx), (3, pair), (5, [0x00, 0x00])]), false),
            ("bad-mask-order.compact.vmaxhvsb", compact([(2, sidx), (3, pair), (5, [0x03, 2, 9, 1, 8, 1])]), false),
            ("bad-mask-count.compact.vmaxhvsb", compact([(2, sidx), (3, pair), (5, [0x03, 128])]), false),
            ("bad-mask-repeat.compact.vmaxhvsb", compact([(2, sidx), (3, pair), (5, [0x02])]), false),
            ("bad-mask-zero-value.compact.vmaxhvsb", compact([(2, sidx), (3, pair), (5, [0x03, 1, 4, 0])]), false),
            ("bad-two-masks.compact.vmaxhvsb", compact([(2, sidx), (3, pair), (5, [0x00]), (5, [0x00])]), false),
            ("bad-descriptor-range.compact.vmaxhvsb", compact([(3, pair), (2, index([descriptor(mode: 4, first: 32768, count: 1, occupied: 1, offset: 0, length: 2, crc: crc)]))]), false),
            ("bad-descriptor-mode6.compact.vmaxhvsb", compact([(3, pair), (2, index([descriptor(mode: 6, first: 0, count: 1, occupied: 1, offset: 0, length: 2, crc: crc)]))]), false),
            ("bad-literal-length.compact.vmaxhvsb", compact([(3, pair + pair), (2, index([descriptor(mode: 4, first: 0, count: 1, occupied: 1, offset: 0, length: 4, crc: crc)]))]), false),
            ("bad-empty-with-first.compact.vmaxhvsb", compact([(2, index([descriptor(mode: 0, first: 5, count: 0, occupied: 0, offset: 0, length: 0, crc: 0)]))]), false),
            ("bad-dense-with-holes.compact.vmaxhvsb", compact([(3, planes), (2, index([descriptor(mode: 2, first: 4, count: 2, occupied: 2, offset: 0, length: 4, crc: planesCRC)]))]), false),
            ("bad-voxel-crc.compact.vmaxhvsb", compact([(3, [2, 8]), (2, sidx)]), false),
            ("bad-stats-flag.compact.vmaxhvsb", compact([(3, pair), (2, index([good], stats: [[0x80, 0, 2, 0, 10, 0, 0, 0, 0]]))]), false),
            ("bad-stats-vector-flag.compact.vmaxhvsb", compact([(3, pair), (2, index([good], stats: [[0, 0x10, 2, 0, 10, 0, 0, 0, 0]]))]), false),
            ("bad-stats-flat-without-region.compact.vmaxhvsb", compact([(3, pair), (2, index([good], stats: [[0x40, 0, 2, 0, 10, 0, 0, 0, 0]]))]), false),
            ("bad-stats-overlong.compact.vmaxhvsb", compact([(3, pair), (2, index([good], stats: [[0, 0, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x02, 0, 10, 0, 0, 0, 0]]))]), false),
            ("bad-stats-truncated.compact.vmaxhvsb", compact([(3, pair), (2, index([good], stats: [[0, 0, 2, 0, 10, 0, 0, 0]]))]), false),
            ("bad-extension-ordinal.compact.vmaxhvsb", compact([(3, pair), (2, index([good], tail: [0xa1, 0x01, 0xa0]))]), false),
            ("bad-extension-trailing.compact.vmaxhvsb", compact([(3, pair), (2, index([good], tail: [0xa1, 0x00, 0xa0, 0x00]))]), false),
            ("bad-plane-index.compact.vmaxhvsb", compact([(3, [1, 2, 0b10, 1, 9]), (2, index([descriptor(mode: 1, first: 0, count: 2, occupied: 2, offset: 0, length: 5, crc: 0)]))]), false),
            ("bad-bitmap-count.compact.vmaxhvsb", compact([(3, [0b0000_0111, 1, 2, 1, 9]), (2, index([descriptor(mode: 2, first: 0, count: 3, occupied: 2, offset: 0, length: 5, crc: bitmapCRC)]))]), false),
            ("bad-bitmap-high-bits.compact.vmaxhvsb", compact([(3, [0b1000_0101, 1, 2, 1, 9]), (2, index([descriptor(mode: 2, first: 0, count: 3, occupied: 2, offset: 0, length: 5, crc: bitmapCRC)]))]), false),
            ("bad-pair-runs-overflow.compact.vmaxhvsb", compact([(3, [0x08]), (2, index([descriptor(mode: 5, first: 0, count: 4, occupied: 4, offset: 0, length: 1, crc: 0)]))]), false),
            ("bad-unreferenced-run.compact.vmaxhvsb", compact([(3, pair + [0]), (2, sidx)]), false),
            ("bad-offset-gap.compact.vmaxhvsb", compact([(3, [0] + pair), (2, index([descriptor(mode: 4, first: 0, count: 1, occupied: 1, offset: 1, length: 2, crc: crc)]))]), false),
            ("bad-length-varint.compact.vmaxhvsb", Data(VXCFile.magic + [0xe3, 0x80, 0x80, 0x80, 0x80, 0x80, 0x01]), false),
            ("bad-length-beyond-file.compact.vmaxhvsb", Data(VXCFile.magic + record(0xe3, pair, stored: 40)), false),
            ("bad-final-meta-in-history.compact.vmaxhvsb", compact([(1, Array("bplist00".utf8))]), false),
        ]
    }

    static func corruptions(_ name: String, _ data: Data) -> [(String, Data)] {
        var flipped = data
        flipped[flipped.startIndex + 12] ^= 0x20
        return [(name + "-truncated-5", data.prefix(5)), (name + "-truncated-8", data.prefix(8)),
                (name + "-truncated-half", data.prefix(data.count / 2)), (name + "-truncated-last", data.prefix(data.count - 1)),
                (name + "-flipped", flipped)]
    }

    static func reframe(_ compact: Data, kind: FourCC, smsk: Bool, unknown: Bool) throws -> Data {
        let decoded = try VXCFile.decode(compact)
        var records = decoded.records.map { r -> VXCRecord in
            VXCRecord(r.type, critical: true, codec: r.type == "META" ? .lzfse : r.type == "SDAT" ? .lzfse : .lz4, payload: r.payload)
        }
        if smsk, let i = records.firstIndex(where: { $0.type == "MASK" }) {
            records[i] = VXCRecord("SMSK", critical: true, codec: .lz4, cbor: try smskTable(compact, kind: kind))
        }
        if unknown { records.insert(VXCRecord("XTRA", critical: false, payload: Data("optional".utf8)), at: 1) }
        return VXCFile(kind: kind, generation: 0, records: records).encoded()
    }

    static func smskTable(_ compact: Data, kind: FourCC) throws -> CBOR {
        let snapshots = kind == "OBJC" ? try ObjectContentsFile.decode(compact).snapshots : try ObjectSnapshotsFile.decode(compact)
        var table: [CBOR: CBOR] = [:]
        for (i, s) in snapshots.enumerated() {
            guard let m = s.masks else { continue }
            table[.unsigned(UInt64(i))] = .array([m.occupied.map { .bytes($0) } ?? .null, m.deselected.map { .bytes($0) } ?? .null])
        }
        return .map(table)
    }

    static func build() throws -> [Vector] {
        var out: [Vector] = []
        func add(_ file: String, _ data: Data, contents: Bool, valid: Bool = true) throws {
            let summary: String?
            if valid {
                summary = try VectorSummary.text(data, contents: contents)
            } else {
                XCTAssertThrowsError(try VectorSummary.text(data, contents: contents), "\(file) should be rejected")
                summary = nil
            }
            out.append(Vector(file: file, contents: contents, data: data, summary: summary))
        }
        func family(_ name: String, compact: Data, contents: Bool, original: Data? = nil, vxc: Bool = false) throws {
            let ext = contents ? "vmaxb" : "vmaxhvsb"
            let kind: FourCC = contents ? "OBJC" : "OSNP"
            try add("\(name).compact.\(ext)", compact, contents: contents)
            let exported = contents ? try ObjectContentsFile.toV1(compact) : try ObjectSnapshotsFile.toV1(compact)
            try add("\(name).original.\(ext)", original ?? exported, contents: contents)
            if !name.hasSuffix("-many") { try add("\(name).plist.\(ext)", try V1File.plist(original ?? exported), contents: contents) }
            if original != nil { try add("\(name).exported.\(ext)", exported, contents: contents) }
            if vxc {
                try add("\(name).vxc.\(ext)", try reframe(compact, kind: kind, smsk: false, unknown: true), contents: contents)
                try add("\(name).vxc-smsk.\(ext)", try reframe(compact, kind: kind, smsk: true, unknown: false), contents: contents)
                let decoded = try VXCFile.decode(compact)
                let smsk = decoded.records.map { r in
                    r.type == "MASK" ? VXCRecord("SMSK", critical: true, cbor: try! smskTable(compact, kind: kind)) : VXCRecord(r.type, critical: true, payload: r.payload)
                }
                try add("\(name).compact-smsk.\(ext)", try CompactFile.encode(kind, records: smsk), contents: contents)
            }
        }
        let small = try plist(["v": 4, "snapshots": [Any]()])
        try family("contents-empty", compact: try ObjectContentsFile.encode(metadata: small, snapshots: []), contents: true)
        try family("contents-metadata", compact: try ObjectContentsFile.encode(metadata: try metadata(padding: 20000), snapshots: []), contents: true)
        try family("contents-legacy-v0", compact: try ObjectContentsFile.fromV1(try legacyV1(version: nil)), contents: true, original: try legacyV1(version: nil))
        try family("contents-legacy-v3", compact: try ObjectContentsFile.fromV1(try legacyV1(version: 3)), contents: true, original: try legacyV1(version: 3))
        let modes = try ObjectContentsFile.encode(metadata: try metadata(), snapshots: try modeSnapshots())
        try family("contents-modes", compact: modes, contents: true, vxc: true)
        let runs = [snapshot(4, 7, 4, 0, pairs(4096) { $0 % 300 < 120 ? (0, 0) : (1, 5) }), snapshot(4, 8, 4, 10, pairs(2000) { $0 < 1000 ? (3, 3) : (0, 0) })]
        try family("contents-pair-runs", compact: try ObjectContentsFile.encode(metadata: small, snapshots: runs), contents: true)
        let many = try ObjectContentsFile.encode(metadata: try metadata(padding: 6000), snapshots: try manySnapshots(types: [4]))
        try family("contents-many", compact: many, contents: true, vxc: true)
        try family("contents-extras", compact: try ObjectContentsFile.fromV1(try extrasV1(history: false)), contents: true, original: try extrasV1(history: false))
        let selection = [snapshot(9, 17, 5, 30, pairs(5) { (8 + UInt8($0 % 2), UInt8($0 + 1)) }, stats: stats(30, 34, count: 5, selected: 5))]
        try family("contents-selection", compact: try ObjectContentsFile.encode(metadata: small, snapshots: selection), contents: true)
        try family("history-empty", compact: try ObjectSnapshotsFile.encode([]), contents: false)
        let few = try Array(modeSnapshots().enumerated().map { i, s -> HistorySnapshot in
            var s = s
            s.type = [0, 1, 2, 3, 5, 4, 4, 0][i]
            s.session = [-7, 0, 1, Int(Int32.max), Int(Int32.min), 3, 3, 3][i]
            return s
        }.prefix(6))
        try family("history-few", compact: try ObjectSnapshotsFile.encode(few), contents: false, vxc: true)
        try family("history-many", compact: try ObjectSnapshotsFile.encode(try manySnapshots(types: [2, 3, 4, 0, 1])), contents: false, vxc: true)
        try family("history-extras", compact: try ObjectSnapshotsFile.fromV1(try extrasV1(history: true)), contents: false, original: try extrasV1(history: true))
        try add("one-voxel.vmaxhvsb", try Data(contentsOf: directory.appendingPathComponent("one-voxel.vmaxhvsb")), contents: false)
        for (file, data, valid) in handBuilt() { try add(file, data, contents: false, valid: valid) }
        var emptyVXC = VXCFile(kind: "OSNP", generation: 0, records: []).encoded()
        try add("history-empty.vxc.vmaxhvsb", emptyVXC, contents: false)
        emptyVXC[28] ^= 1
        try add("bad-vxc-header-crc.vxc.vmaxhvsb", emptyVXC, contents: false, valid: false)
        var newer = VXCFile(kind: "OSNP", generation: 0, records: [])
        newer.major = 3
        try add("bad-vxc-major.vxc.vmaxhvsb", newer.encoded(), contents: false, valid: false)
        let critical = VXCFile(kind: "OSNP", generation: 0, records: [VXCRecord("XTRA", critical: true, payload: Data([1]))]).encoded()
        try add("bad-vxc-critical.vxc.vmaxhvsb", critical, contents: false, valid: false)
        var vxcCRC = try reframe(modes, kind: "OBJC", smsk: false, unknown: false)
        vxcCRC[VXCFile.headerSize + VXCFile.recordHeaderSize + 2] ^= 1
        try add("bad-vxc-record-crc.vxc.vmaxb", vxcCRC, contents: true, valid: false)
        try add("bad-kind-contents-as-history.compact.vmaxb", modes, contents: false, valid: false)
        try add("bad-kind-history-as-contents.compact.vmaxhvsb", try ObjectSnapshotsFile.encode(few), contents: true, valid: false)
        for (name, data) in corruptions("bad-contents-modes", modes) { try add(name + ".compact.vmaxb", data, contents: true, valid: false) }
        for (name, data) in corruptions("bad-contents-modes", try ObjectContentsFile.toV1(modes)) { try add(name + ".original.vmaxb", data, contents: true, valid: false) }
        let decoded = try VXCFile.decode(modes)
        let voxelFlip = decoded.records.map { r -> VXCRecord in
            guard r.type == "SDAT" else { return VXCRecord(r.type, critical: true, payload: r.payload) }
            var p = r.payload
            p[p.startIndex + p.count - 3] ^= 0x01
            return VXCRecord(r.type, critical: true, payload: p)
        }
        try add("bad-voxel-flip.compact.vmaxb", try CompactFile.encode("OBJC", records: voxelFlip), contents: true, valid: false)
        let notPlist = [VXCRecord("META", critical: true, payload: Data("not a plist".utf8))]
        try add("bad-meta-not-plist.compact.vmaxb", try CompactFile.encode("OBJC", records: notPlist), contents: true, valid: false)
        let twoMeta = [VXCRecord("META", critical: true, payload: small), VXCRecord("META", critical: true, payload: small)]
        try add("bad-two-meta.compact.vmaxb", try CompactFile.encode("OBJC", records: twoMeta), contents: true, valid: false)
        var garbled = VXCFile.magic + [0x91] + Array("bvx2".utf8) + Array(repeating: 0x41, count: 30)
        garbled += withUnsafeBytes(of: CRC32C.checksum([0x91], seed: CRC32C.checksum(Array(garbled[5...]))).littleEndian) { Array($0) }
        try add("bad-meta-lzfse.compact.vmaxb", Data(garbled), contents: true, valid: false)
        let badDS: [[String: Any]] = [["s": ["id": ["c": 1, "s": 1, "t": 4], "st": stats(0, 2, count: 2).plist, "ds": Data([0, 1, 0, 2])]]]
        try add("bad-v1-ds-length.original.vmaxhvsb", try V1File.lzfse(plist(badDS)), contents: false, valid: false)
        let noStats: [[String: Any]] = [["s": ["id": ["c": 1, "s": 1, "t": 4], "ds": Data([0, 1])]]]
        try add("bad-v1-missing-stats.original.vmaxhvsb", try V1File.lzfse(plist(noStats)), contents: false, valid: false)
        try add("bad-legacy-arrays.original.vmaxb", try V1File.lzfse(plist(["v": 2, "chunks": Data(count: 16)])), contents: true, valid: false)
        let damaged = directory.appendingPathComponent("reject/bad-lzfse-damaged-block.compact.vmaxhvsb")
        try add("bad-lzfse-damaged-block.compact.vmaxhvsb", try Data(contentsOf: damaged), contents: false, valid: false)
        return out
    }
}
