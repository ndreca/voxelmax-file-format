import Foundation
import XCTest

@testable import VXSceneFormat

final class StandaloneFileTests: XCTestCase {
    private var stats: SnapshotStats {
        SnapshotStats(count: 67, selectedCount: 3, min: [0, 2, 0, 2], max: [1, 2, 4, 7],
                      extentMin: [-8, 3, 5, 102], extentMax: [64, 96, 28, 3], selectedMin: [1, 2, 3, 3],
                      selectedMax: [4, 5, 6, 6], extentOrder: 5,
                      extentRegion: SnapshotRegion(min: [-3, 4, 8], max: [16, 21, 47], flat: true),
                      positionSum: [Int64.min, 0, Int64.max], extentCount: 12, selectedPositionSum: [-4, 5, 6])
    }

    private func plist(_ v: Any) throws -> Data { try PropertyListSerialization.data(fromPropertyList: v, format: .binary, options: 0) }

    func testStreamingDeliversMetadataFirstAndStopsAtAThrowingConsumer() throws {
        let meta = try plist(["v": 4, "snapshots": []])
        let objects = (0..<12).map { i in
            HistorySnapshot(session: 42, chunk: i, type: 4, stats: stats, voxels: ChunkVoxels(first: i, data: Data([3, UInt8(i)])))
        }
        var padded = Data(repeating: 0, count: 27)
        padded.append(try ObjectContentsFile.encode(metadata: meta, snapshots: objects))
        let contents = padded.dropFirst(27)
        let history = try ObjectSnapshotsFile.encode(objects)
        var received: [HistorySnapshot] = []
        var sawMetadata = false
        try ObjectContentsFile.decode(contents, metadata: {
            XCTAssertEqual($0, meta)
            XCTAssertTrue(received.isEmpty)
            sawMetadata = true
        }, each: { XCTAssertTrue(sawMetadata); received.append($0) })
        XCTAssertEqual(received, objects)
        received.removeAll()
        struct Stop: Error {}
        XCTAssertThrowsError(try ObjectSnapshotsFile.decode(history) { snapshot in
            received.append(snapshot)
            if snapshot.chunk == 3 { throw Stop() }
        }) { XCTAssertTrue($0 is Stop) }
        XCTAssertEqual(received, Array(objects.prefix(4)))
        XCTAssertThrowsError(try ObjectContentsFile.decode(contents, metadata: { _ in throw Stop() }, each: { _ in XCTFail("unexpected snapshot") }))
    }

    func testEncodeBorrowsImmutableVoxelStorageOnlyDuringTheCall() throws {
        let size = 32768
        let original = Data((0..<size).map { UInt8(truncatingIfNeeded: $0 &* 31) })
        let pointer = UnsafeMutableRawPointer.allocate(byteCount: size, alignment: 16)
        defer { pointer.deallocate() }
        original.copyBytes(to: pointer.assumingMemoryBound(to: UInt8.self), count: size)
        let meta = try plist(["v": 4, "snapshots": []])
        let (contents, history) = try autoreleasepool {
            let borrowed = Data(bytesNoCopy: pointer, count: size, deallocator: .none)
            XCTAssertTrue(borrowed.withUnsafeBytes { $0.baseAddress == UnsafeRawPointer(pointer) })
            let snap = HistorySnapshot(session: 8, chunk: 1, type: 4, stats: stats, voxels: ChunkVoxels(first: 0, data: borrowed))
            return try (ObjectContentsFile.encode(metadata: meta, snapshots: [snap]), ObjectSnapshotsFile.encode([snap]))
        }
        XCTAssertEqual(Data(bytes: pointer, count: size), original)
        pointer.initializeMemory(as: UInt8.self, repeating: 0, count: size)
        try ObjectContentsFile.decode(contents, metadata: { XCTAssertEqual($0, meta) }, each: { XCTAssertEqual($0.voxels?.data, original) })
        try ObjectSnapshotsFile.decode(history) { XCTAssertEqual($0.voxels?.data, original) }
    }

    func testCrossRunReferencesInflateEachBlockOnceAndKeepFileOrder() throws {
        let pairs = [Data(repeating: 7, count: 2048), Data(repeating: 17, count: 2048)]
        let order = [0, 0, 1, 0, 1, 1, 0]
        var table = ByteWriter()
        table.u32(UInt32(order.count))
        for (ordinal, id) in order.enumerated() {
            table.u32(UInt32(ordinal))
            table.u16(UInt16(id))
            table.u8(4)
            table.u8(4)
            table.u16(0)
            table.u16(1024)
            table.u16(1024)
            table.u32(UInt32(id * 2048))
            table.u32(2048)
            table.u32(CRC32C.checksum(pairs[id]))
        }
        for _ in order { stats.append(to: &table) }
        for codec in [CodecID.none, .lz4] {
            let file = VXCFile(kind: "OSNP", generation: 0, records: [
                VXCRecord("SIDX", critical: true, payload: table.data),
            ] + pairs.map { VXCRecord("SDAT", critical: true, codec: codec, payload: $0) })
            var padded = Data(repeating: 0, count: 19)
            padded.append(file.encoded())
            let parsed = try VXCFile.decode(padded.dropFirst(19), lazy: ["SDAT"])
            var inflated: [UInt8] = []
            var ordinal = 0
            try FileSnapshotRuns.decode(parsed, readRun: { record in
                let bytes = try FileSnapshotRuns.readRun(record)
                inflated.append(try XCTUnwrap(bytes.first))
                return bytes
            }, each: { snapshot in
                XCTAssertEqual(snapshot.session, ordinal)
                XCTAssertEqual(snapshot.voxels?.data, pairs[order[ordinal]])
                ordinal += 1
            })
            XCTAssertEqual(inflated, [7, 17])
            XCTAssertEqual(ordinal, order.count)
            struct Stop: Error {}
            var count = 0
            XCTAssertThrowsError(try FileSnapshotRuns.decode(parsed, readRun: { record in
                count += 1
                return try FileSnapshotRuns.readRun(record)
            }, each: { _ in throw Stop() }))
            XCTAssertEqual(count, 1)
        }
    }

    func testEncodedFileDoesNotKeepItsSourceOwnerAlive() throws {
        final class Owner {
            let pointer = UnsafeMutableRawPointer.allocate(byteCount: 64 * 1024, alignment: 16)
            deinit { pointer.deallocate() }
        }
        weak var ref: Owner?
        let bytes = try autoreleasepool {
            let owner = Owner()
            ref = owner
            owner.pointer.initializeMemory(as: UInt8.self, repeating: 71, count: 64 * 1024)
            let view = Data(bytesNoCopy: owner.pointer, count: 64 * 1024, deallocator: .custom { [owner] _, _ in withExtendedLifetime(owner) {} })
            let snapshot = HistorySnapshot(session: 1, chunk: 2, type: 4, stats: stats, voxels: ChunkVoxels(first: 0, data: view))
            return try ObjectSnapshotsFile.encode(Array(repeating: snapshot, count: 12))
        }
        XCTAssertNil(ref)
        try ObjectSnapshotsFile.decode(bytes) { XCTAssertEqual($0.voxels?.data.first, 71) }
    }

    func testOpaqueConversionFieldsFollowTheSnapshotWhenReordered() throws {
        let source: [[String: Any]] = try (0..<3).map { id in
            let snap = HistorySnapshot(session: 71, chunk: id, type: 4, stats: stats, voxels: ChunkVoxels(first: 2, data: Data(repeating: UInt8(id), count: 12)))
            var entry = try XCTUnwrap(SnapshotFileFields.generated(snap).foundationValue as? [String: Any])
            entry["unknown"] = ["id": id, "nested": [Data([UInt8(id)]), Data()]]
            return entry
        }
        let imported = try ObjectSnapshotsFile.fromV1(plist(source))
        var reordered: [HistorySnapshot] = []
        try ObjectSnapshotsFile.decode(imported) { if $0.chunk != 1 { reordered.insert($0, at: 0) } }
        let exported = try ObjectSnapshotsFile.toV1(ObjectSnapshotsFile.encode(reordered))
        XCTAssertEqual(try HistoryCoder.plistRoot(exported) as? NSArray, [source[2], source[0]] as NSArray)
    }

    func testCanonicalContentsMetadataPreservesPropertyListTypes() throws {
        let snap = HistorySnapshot(session: 2, chunk: 3, type: 4, stats: stats, voxels: ChunkVoxels(first: 2, data: Data(repeating: 8, count: 12)))
        let entry = SnapshotFileFields.generated(snap).foundationValue
        let date = Date(timeIntervalSinceReferenceDate: 12345.25)
        let fields: [String: Any] = ["v": 4, "snapshots": [entry], "values": [
            "float": Float(1.25), "double": Double(1.25), "unsigned": NSNumber(value: UInt64.max),
            "negative": Int64.min, "bool": true, "date": date, "bytes": Data([1, 3]), "array": ["z", "a"],
        ] as [String: Any]]
        let new = try ObjectContentsFile.fromV1(plist(fields))
        let older = try ObjectContentsFile.toV1(new)
        let decoded = try XCTUnwrap(HistoryCoder.plistRoot(older) as? [String: Any])
        XCTAssertEqual(decoded as NSDictionary, fields as NSDictionary)
        XCTAssertEqual(try ObjectContentsFile.fromV1(older), new)
        let v = try XCTUnwrap(decoded["values"] as? [String: Any])
        XCTAssertEqual((v["unsigned"] as? NSNumber)?.uint64Value, UInt64.max)
        XCTAssertEqual(v["date"] as? Date, date)
        XCTAssertEqual(v["array"] as? [String], ["z", "a"])
    }

    func testStatsAreStoredVerbatimForContentsAndUndo() throws {
        let metadata = try plist(["v": 4, "snapshots": [], "custom": Data([7])])
        let mask = try SnapshotLayerMasks(occupied: Data(repeating: 7, count: 256), deselected: Data())
        var snapshots: [HistorySnapshot] = []
        for i in 0..<32 {
            var s = stats
            if i & 1 == 0 { s.extentMin = s.min; s.extentMax = s.max }
            if i & 2 == 0 { s.extentRegion = nil }
            if i & 4 == 0 { s.positionSum = nil }
            if i & 8 == 0 { s.extentCount = nil }
            if i & 16 == 0 { s.selectedPositionSum = nil }
            let voxels = i.isMultiple(of: 2) ? nil : ChunkVoxels(first: 2, data: Data([8, 3]))
            snapshots.append(HistorySnapshot(session: i, chunk: i, type: 4, stats: s, voxels: voxels, masks: mask))
        }
        let contents = try ObjectContentsFile.encode(metadata: metadata, snapshots: snapshots)
        let undo = try ObjectSnapshotsFile.encode(snapshots)
        let read = try ObjectContentsFile.decode(contents)
        XCTAssertEqual(read.metadata, metadata)
        XCTAssertEqual(read.snapshots, snapshots)
        XCTAssertEqual(try ObjectContentsFile.decodeVolume(contents).chunks.map(\.stats), snapshots.map(\.stats))
        XCTAssertEqual(try ObjectSnapshotsFile.decode(undo), snapshots)
        XCTAssertFalse(ObjectContentsFile.isNewFormat(undo))
        XCTAssertFalse(ObjectSnapshotsFile.isNewFormat(contents))
        XCTAssertTrue(ObjectContentsFile.isNewFormat(contents))
        XCTAssertTrue(ObjectSnapshotsFile.isNewFormat(undo))
        XCTAssertThrowsError(try ObjectSnapshotsFile.decode(contents))
    }

    func testMetadataUsesV1LZFSEAndNineBytesOfFraming() throws {
        let metadata = try plist(["uninterpreted": Data(repeating: 47, count: 8200), "palette": try plist(["colors": [1, 2, 3]])])
        let file = try ObjectContentsFile.encode(metadata: metadata, snapshots: [])
        let records = try VXCFile.decode(file).records
        XCTAssertEqual(records.map(\.type), ["META"])
        let header = try file.withUnsafeBytes(VXCFile.readHeader)
        XCTAssertEqual(header.kind, "OBJC")
        XCTAssertEqual(header.recordCount, 1)
        XCTAssertEqual(records.first?.payload, metadata)
        let compressed = try V1File.lzfse(metadata)
        XCTAssertEqual(records.first?.codec, .lzfse)
        XCTAssertEqual(records.first?.storedLength, compressed.count)
        XCTAssertEqual(file.count, compressed.count + 9)
        XCTAssertTrue(file.dropLast(4).suffix(compressed.count).elementsEqual(compressed))
    }

    func testCompactFramingDetectsCorruptionAndRemovalOfTheLastRecord() throws {
        let metadata = try plist(["camera": 7])
        let snap = HistorySnapshot(session: 1, chunk: 0, type: 4, stats: stats, voxels: ChunkVoxels(first: 2, data: Data([1, 2])))
        let bytes = try ObjectContentsFile.encode(metadata: metadata, snapshots: [snap])
        for index in bytes.indices {
            var corrupt = bytes
            corrupt[index] ^= 1
            XCTAssertThrowsError(try ObjectContentsFile.decode(corrupt))
        }
        for length in 0..<bytes.count { XCTAssertThrowsError(try ObjectContentsFile.decode(Data(bytes.prefix(length)))) }
        let old = VXCFile(kind: "OBJC", generation: 0, records: [VXCRecord("META", critical: true, payload: metadata)]).encoded()
        XCTAssertEqual(try ObjectContentsFile.decode(old).metadata, metadata)
    }

    func testCompactMasksPreserveBothBuffersAndRepeatedDenseAndSparseValues() throws {
        var sparse = Data(count: 256)
        sparse[0] = 64
        sparse[255] = 3
        let dense = Data((0...255).map(UInt8.init))
        let masks: [SnapshotLayerMasks?] = try [
            SnapshotLayerMasks(occupied: nil, deselected: Data()),
            SnapshotLayerMasks(occupied: sparse, deselected: dense),
            SnapshotLayerMasks(occupied: sparse, deselected: dense),
            nil, SnapshotLayerMasks(occupied: Data(count: 256), deselected: sparse)
        ]
        let snapshots = masks.enumerated().map { HistorySnapshot(session: $0, chunk: $0, type: 4, stats: stats, voxels: nil, masks: $1) }
        let file = try ObjectSnapshotsFile.encode(snapshots)
        XCTAssertEqual(try ObjectSnapshotsFile.decode(file), snapshots)
        let previous = VXCRecord("SMSK", critical: true, cbor: .map([.int(0): .array([.bytes(sparse), .null])]))
        var legacy = try VXCFile.decode(file)
        legacy.records.removeAll { $0.type == SnapshotLayerMasks.compactType }
        legacy.records.append(previous)
        XCTAssertEqual(try ObjectSnapshotsFile.decode(legacy.encoded()).first?.masks?.occupied, sparse)
    }

    func testUncompressedAndMultiBlockMetadataMatchTheV1Stream() throws {
        let tie = try plist(["value": Data(repeating: 7, count: 14)])
        let tiedBytes = try V1File.lzfse(tie)
        XCTAssertEqual(tiedBytes.count, tie.count)
        let tiedFile = try ObjectContentsFile.encode(metadata: tie, snapshots: [])
        XCTAssertEqual(try VXCFile.decode(tiedFile).records.first?.codec, .lzfse)
        XCTAssertEqual(Data(tiedFile.dropFirst(5).dropLast(4)), tiedBytes)
        let small = Data("bplist00".utf8)
        let direct = try ObjectContentsFile.encode(metadata: small, snapshots: [])
        XCTAssertEqual(direct.count, small.count + 9)
        XCTAssertEqual(try ObjectContentsFile.decode(direct).metadata, small)
        var large = Data(count: 1_900_000)
        for i in large.indices { large[i] = UInt8(truncatingIfNeeded: i ^ (i >> 10)) }
        let many = try plist(["palette": large])
        let compressed = try V1File.lzfse(many)
        let file = try ObjectContentsFile.encode(metadata: many, snapshots: [])
        XCTAssertEqual(Data(file.dropFirst(5).dropLast(4)), compressed)
        XCTAssertEqual(try ObjectContentsFile.decode(file).metadata, many)
    }

    func testStoredCountAndAllV1StatsKeysSurviveOlderCopy() throws {
        let v = ChunkVoxels(first: 2, data: Data(repeating: 7, count: 12))
        let snap = HistorySnapshot(session: 12, chunk: 2, type: 4, stats: stats, voxels: v)
        var entry = try XCTUnwrap(SnapshotFileFields.generated(snap).foundationValue as? [String: Any])
        var storage = try XCTUnwrap(entry["s"] as? [String: Any])
        storage["other"] = Data([9])
        entry["s"] = storage
        let plistSource = try plist([entry])
        let undo = try ObjectSnapshotsFile.fromV1(plistSource)
        let native = try XCTUnwrap(ObjectSnapshotsFile.decode(undo).first)
        XCTAssertEqual(native.stats, stats)
        XCTAssertEqual(native.voxels, v)
        XCTAssertEqual(try HistoryCoder.plistRoot(ObjectSnapshotsFile.toV1(undo)) as? NSArray, [entry] as NSArray)
        let object = try plist(["v": 4, "snapshots": [entry]])
        let encoded = try ObjectContentsFile.fromV1(object)
        XCTAssertEqual(try ObjectContentsFile.decode(encoded).snapshots.first?.stats, stats)
        XCTAssertEqual(try HistoryCoder.plistRoot(ObjectContentsFile.toV1(encoded)) as? NSDictionary, try HistoryCoder.plistRoot(object) as? NSDictionary)
    }

    func testAbsentV1OptionalsAndExplicitEqualExtentArePreserved() throws {
        var s = stats
        s.extentMin = s.min
        s.extentMax = s.max
        s.extentRegion?.flat = false
        s.positionSum = nil
        s.extentCount = nil
        s.selectedPositionSum = nil
        var fields = s.plist
        fields["emin"] = fields["min"]
        fields["emax"] = fields["max"]
        var region = try XCTUnwrap((fields["extent"] as? [String: Any])?["r"] as? [String: Any])
        region["f"] = false
        fields["extent"] = ["o": 5, "r": region]
        let entries = [["s": ["id": ["s": 67, "c": 3, "t": 4], "st": fields, "ds": Data(repeating: 1, count: 12)]]]
        let bytes = try ObjectSnapshotsFile.fromV1(plist(entries))
        XCTAssertEqual(try ObjectSnapshotsFile.decode(bytes).first?.stats, s)
        XCTAssertEqual(try HistoryCoder.plistRoot(ObjectSnapshotsFile.toV1(bytes)) as? NSArray, entries as NSArray)
    }

    func testLegacyObjectsWithoutSnapshotsKeepTheirWholeV1Plist() throws {
        for version in [nil, 0, 3] as [Int?] {
            var root: [String: Any] = ["chunks": Data(repeating: 0, count: 16), "voxels": [Data(repeating: 13, count: 32768)]]
            root["v"] = version
            let original = try plist(root)
            let file = try ObjectContentsFile.fromV1(original)
            let read = try ObjectContentsFile.decode(file)
            XCTAssertTrue(read.snapshots.isEmpty)
            XCTAssertEqual(read.metadata, original)
            XCTAssertEqual(try V1File.plist(ObjectContentsFile.toV1(file)), original)
        }
    }

    func testFileAndIndividualChunkCRCs() throws {
        let s = HistorySnapshot(session: 3, chunk: 9, type: 4, stats: stats, voxels: ChunkVoxels(first: 0, data: Data([1, 42])))
        let bytes = try ObjectSnapshotsFile.encode([s])
        var corrupt = bytes
        corrupt[corrupt.endIndex - 1] ^= 1
        XCTAssertThrowsError(try ObjectSnapshotsFile.decode(corrupt))
        var file = try VXCFile.decode(bytes)
        let run = try XCTUnwrap(file.records.firstIndex { $0.type == FileSnapshotRuns.run })
        file.records[run].payload[file.records[run].payload.endIndex - 1] ^= 1
        XCTAssertThrowsError(try ObjectSnapshotsFile.decode(file.encoded())) {
            XCTAssertEqual($0 as? VXFormatError, .chunkChecksum(9))
        }
    }

    func testPackedPlanesAndEmptyBuffersRoundTrip() throws {
        for width in [1, 2, 3, 4, 5, 16, 17, 255] {
            for step in [1, 9] {
                var data = Data(count: 2042)
                for i in stride(from: 0, to: 1021, by: step) {
                    data[2*i] = UInt8(1 + i % width)
                    data[2*i+1] = i.isMultiple(of: 7) ? 0 : UInt8(1 + (i/3) % width)
                }
                let snap = HistorySnapshot(session: -1, chunk: 3, type: 4, stats: stats, voxels: ChunkVoxels(first: 3, data: data))
                let empty = HistorySnapshot(session: 0, chunk: 0, type: 4, stats: stats, voxels: ChunkVoxels(first: 32, data: Data()))
                XCTAssertEqual(try ObjectSnapshotsFile.decode(ObjectSnapshotsFile.encode([snap, snap, empty])), [snap, snap, empty])
            }
        }
    }

    func testInvalidChunkAndOverflowingRunAreFileErrors() throws {
        let invalid = HistorySnapshot(session: 0, chunk: 4096, type: 4, stats: stats, voxels: nil)
        XCTAssertThrowsError(try ObjectSnapshotsFile.encode([invalid]))
        XCTAssertThrowsError(try HistoryCoder.run(containing: Int.max, length: 2, in: [0..<32]))
    }

    func testStatsWithAnUnknownFlagAreRefusedEvenWithAValidRecordCRC() throws {
        let snap = HistorySnapshot(session: 8, chunk: 0, type: 5, stats: stats, voxels: nil)
        var file = try VXCFile.decode(ObjectSnapshotsFile.encode([snap]))
        let i = try XCTUnwrap(file.records.firstIndex { $0.type == FileSnapshotRuns.index })
        let descriptorBytes = 26
        file.records[i].payload[4 + descriptorBytes + 1] |= 0x80
        XCTAssertThrowsError(try ObjectSnapshotsFile.decode(file.encoded())) {
            XCTAssertEqual($0 as? VXFormatError, .malformed("snapshot statistics flags"))
        }
    }
}
