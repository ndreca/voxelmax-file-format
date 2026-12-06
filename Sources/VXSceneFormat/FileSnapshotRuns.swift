import Foundation
import VXSceneBytes

enum FileSnapshotRuns {
    static let index: FourCC = "SIDX"
    static let run: FourCC = "SDAT"
    static let known: Set<FourCC> = [index, run, SnapshotLayerMasks.recordType, SnapshotLayerMasks.compactType]
    private static let stride = 26
    private static let runLimit = 1 << 20

    private struct Slice {
        let ordinal: Int
        let offset: UInt32
        let occupied: Int
        let length: Int
        let mode: UInt8
        let crc: UInt32
    }

    static func encode(_ snapshots: [HistorySnapshot]) throws -> [VXCRecord] {
        var runs: [VXCRecord] = []
        let (index, masks) = try encodeRuns(snapshots, limit: runLimit) { runs.append($0.sealed()) }
        return index.map { [$0] + runs + masks } ?? []
    }

    static func encodeFile(_ kind: FourCC, metadata: VXCRecord? = nil, snapshots: [HistorySnapshot]) throws -> Data {
        var file = Data(VXCFile.magic)
        let voxelBytes = snapshots.reduce(0) { $0 + ($1.voxels?.data.count ?? 0) }
        file.reserveCapacity(min(voxelBytes / 4, 64 << 20))
        if let metadata { try CompactFile.append(metadata, kind: kind, more: true, to: &file) }
        let limit = kind == "OSNP" || voxelBytes >= 128 << 20 ? runLimit : 64 << 10
        let metadataSize = metadata?.stored?.rawLength ?? metadata?.payload.count ?? 0
        let compressor = RecordCompressor(maxInput: limit, streamLZFSE: metadataSize >= 4096)
        let (index, masks) = try encodeRuns(snapshots, limit: limit) { run in
            try compressor.withSealed(run) { try CompactFile.append($0, kind: kind, more: true, to: &file) }
        }
        guard let index else { return try CompactFile.encode(kind, records: metadata.map { [$0] } ?? []) }
        for mask in masks {
            try compressor.withSealed(mask) { try CompactFile.append($0, kind: kind, more: true, to: &file) }
        }
        try compressor.withSealed(index) { try CompactFile.append($0, kind: kind, more: false, to: &file) }
        return file
    }

    private static func encodeRuns(_ snapshots: [HistorySnapshot], limit: Int, emit: (VXCRecord) throws -> Void) throws -> (VXCRecord?, [VXCRecord]) {
        guard !snapshots.isEmpty else { return (nil, []) }
        var offsets: [UInt32: [Slice]] = [:]
        guard let count = UInt32(exactly: snapshots.count) else { throw VXFormatError.unsupported("snapshot count") }
        var table = ByteWriter(capacity: 4 + snapshots.count * stride)
        table.u32(count)
        var bytes = Data()
        let voxelSize = snapshots.count <= 8 ? snapshots.reduce(0) { $0 + ($1.voxels?.data.count ?? 0) } : 0
        let smallBatch = (4096...65536).contains(voxelSize)
        var singleRun: VXCRecord?
        var previous: Slice?
        var total = 0
        let buffers = VoxelPlanes(capacity: snapshots.reduce(0) { max($0, $1.voxels?.data.count ?? 0) })
        defer { withExtendedLifetime(buffers) {} }
        for (ordinal, s) in snapshots.enumerated() {
            guard let session = Int32(exactly: s.session), (0..<4096).contains(s.chunk), let type = UInt8(exactly: s.type) else {
                throw VXFormatError.malformed("snapshot identifier")
            }
            table.u32(UInt32(bitPattern: session))
            table.u16(UInt16(s.chunk))
            table.u8(type)
            guard let voxels = s.voxels, !voxels.data.isEmpty else {
                let first = s.voxels?.first ?? 0
                guard (0...ChunkVoxels.voxelsPerChunk).contains(first) else { throw VXFormatError.malformed("empty snapshot offset") }
                table.u8(s.voxels == nil ? 0 : 3)
                table.u16(UInt16(first))
                table.u16(0)
                table.u16(0)
                table.u32(0)
                table.u32(0)
                table.u32(0)
                continue
            }
            guard voxels.data.count.isMultiple(of: 2), voxels.first >= 0, voxels.first < ChunkVoxels.voxelsPerChunk, voxels.count <= ChunkVoxels.voxelsPerChunk - voxels.first else {
                throw VXFormatError.malformed("snapshot voxel bounds")
            }
            let data = voxels.data
            let slice: Slice
            if let previous, snapshots[previous.ordinal].voxels?.data == data {
                slice = previous
            } else {
                let crc = CRC32C.checksum(data)
                if let prior = offsets[crc]?.first(where: { snapshots[$0.ordinal].voxels?.data == data }) {
                    slice = prior
                } else {
                    let packed = representation(data, buffers: buffers, smallBatch: smallBatch, single: snapshots.count == 1, sealed: &singleRun)
                    if !bytes.isEmpty && bytes.count + packed.bytes.count > limit {
                        try emit(runRecord(bytes))
                        bytes.removeAll(keepingCapacity: true)
                    }
                    guard let position = UInt32(exactly: total), total + packed.bytes.count <= Int(UInt32.max) else { throw VXFormatError.unsupported("snapshot data exceeds 4 GiB") }
                    slice = Slice(ordinal: ordinal, offset: position, occupied: packed.occupied, length: packed.bytes.count, mode: packed.mode, crc: crc)
                    offsets[crc, default: []].append(slice)
                    packed.bytes.withUnsafeBytes { bytes.append($0.bindMemory(to: UInt8.self)) }
                    total += packed.bytes.count
                }
            }
            previous = slice
            table.u8(slice.mode)
            table.u16(UInt16(voxels.first))
            table.u16(UInt16(voxels.count))
            table.u16(UInt16(slice.occupied))
            table.u32(slice.offset)
            table.u32(UInt32(slice.length))
            table.u32(slice.crc)
        }
        if !bytes.isEmpty { try emit(singleRun ?? runRecord(bytes)) }
        let fields = SnapshotExtensions.encoded(snapshots)
        for snapshot in snapshots { snapshot.stats.append(to: &table) }
        table.append(fields)
        let indexRecord = VXCRecord(index, critical: true, codec: fields.isEmpty ? .lz4 : .lzfse, payload: table.data)
        let masks = SnapshotLayerMasks.records(for: snapshots.lazy.map { $0.masks })
        return (indexRecord, masks)
    }

    private static func runRecord(_ bytes: Data) -> VXCRecord {
        VXCRecord(run, critical: true, codec: bytes.count < 256 ? .lz4 : .lzfse, payload: bytes)
    }

    private static func representation(_ data: Data, buffers: VoxelPlanes, smallBatch: Bool, single: Bool, sealed: inout VXCRecord?) -> (bytes: Data, occupied: Int, mode: UInt8) {
        let count = data.count / 2
        let packed = buffers.pack(data)
        let standard: (bytes: Data, occupied: Int, mode: UInt8) = packed.bytes.count >= data.count
            ? (data, count, 4) : (packed.bytes, packed.occupied, packed.occupied == count ? 1 : 2)
        if smallBatch && packed.bytes.count >= 64 && (!single || packed.bytes.count <= 8192) {
            let budget = min(8192, packed.bytes.count + packed.bytes.count / 4)
            var runs = Data(count: budget)
            let used = runs.withUnsafeMutableBytes { out in
                data.withUnsafeBytes { raw in
                    vx_encode_pair_runs(raw.bindMemory(to: UInt8.self).baseAddress, count, out.bindMemory(to: UInt8.self).baseAddress, budget)
                }
            }
            if used > 0 {
                runs.count = used
                if single {
                    let primary = runRecord(standard.bytes).sealed()
                    let alternate = runRecord(runs).sealed()
                    if (primary.stored?.bytes.count ?? primary.payload.count) <= (alternate.stored?.bytes.count ?? alternate.payload.count) {
                        if primary.stored != nil { sealed = primary }
                        return standard
                    }
                    if alternate.stored != nil { sealed = alternate }
                }
                return (runs, count, 5)
            }
        }
        return standard
    }

    private static func unpack(_ data: Data, count: Int, occupied: Int, sparse: Bool) throws -> Data {
        let mask = sparse ? (count + 7) / 8 : 0
        guard data.count >= mask + 2, data.count <= mask + 2 * occupied + 2 else {
            throw VXFormatError.malformed("packed snapshot length")
        }
        var planes = Data(count: max(2, mask + 2 * occupied))
        var pairs = Data(count: 2 * count)
        let valid = data.withUnsafeBytes { raw in
            planes.withUnsafeMutableBytes { decoded in
                let input = raw.bindMemory(to: UInt8.self).baseAddress!
                let values = decoded.bindMemory(to: UInt8.self).baseAddress!
                guard vx_unpack_planes(input + mask, raw.count - mask, occupied, values + mask) != 0 else { return false }
                return pairs.withUnsafeMutableBytes { out in
                    let target = out.bindMemory(to: UInt8.self).baseAddress!
                    if sparse {
                        values.update(from: input, count: mask)
                        return vx_restore_sparse_planes(values, count, occupied, target) != 0
                    }
                    vx_voxel_pairs(values, count, target)
                    return true
                }
            }
        }
        guard valid else { throw VXFormatError.malformed("snapshot occupancy bitmap") }
        return pairs
    }

    private struct Blob {
        let block: Int
        let start: Int
        let length: Int
        let count: Int
        let occupied: Int
        let crc: UInt32
        let chunk: Int
        let mode: UInt8
        var lastUse: Int
        var crossesRun = false
    }

    private struct Entry {
        let session: Int
        let chunk: Int
        let type: Int
        let first: Int
        let blob: Int?
        let emptyBuffer: Bool
    }

    static func readRun(_ record: VXCRecord) throws -> Data {
        if let storage = record.stored { return try Codec.decompress(storage.bytes, rawCount: storage.rawLength, codec: record.codec) }
        return record.payload
    }

    static func decode(_ file: VXCFile, readRun: (VXCRecord) throws -> Data = readRun, each: (HistorySnapshot) throws -> Void) throws {
        let indices = file.records.filter { $0.type == index }
        let runs = file.records.filter { $0.type == run }
        if indices.isEmpty, runs.isEmpty, file.record(SnapshotLayerMasks.recordType) == nil, file.record(SnapshotLayerMasks.compactType) == nil { return }
        guard indices.count == 1, indices[0].payload.count >= 4 else { throw VXFormatError.malformed("snapshot index") }
        let indexBytes = indices[0].payload
        let count = indexBytes.withUnsafeBytes { Int($0.loadUnaligned(as: UInt32.self).littleEndian) }
        guard count <= (indexBytes.count - 4) / stride else { throw VXFormatError.malformed("snapshot descriptor count") }
        let start = indexBytes.startIndex + 4
        let end = start + count * stride
        let table = indexBytes[start..<end]
        let (stats, fields) = try indexBytes.suffix(from: end).withUnsafeBytes { buffer in
            var reader = ByteReader(buffer)
            let stats = try (0..<count).map { _ in try SnapshotStats(reading: &reader) }
            let extra = indexBytes.suffix(from: end + reader.offset)
            return try (stats, SnapshotExtensions.read(extra, count: count))
        }
        let mask = try SnapshotLayerMasks.read(from: file, count: count)
        let spans = try HistoryCoder.spans(runs.map { record in
            let size = record.stored?.rawLength ?? record.payload.count
            guard size > 0, size <= runLimit else { throw VXFormatError.malformed("snapshot run length") }
            return size
        })
        var entries: [Entry] = []
        entries.reserveCapacity(table.count / stride)
        var blobs: [Blob] = []
        var references: [Int: Int] = [:]
        var nextOffset = 0
        var newestBlock = -1
        try table.withUnsafeBytes { buf in
            var reader = ByteReader(buf)
            while reader.remaining > 0 {
                let session = Int(Int32(bitPattern: try reader.u32()))
                let chunk = Int(try reader.u16())
                let type = Int(try reader.u8())
                let present = try reader.u8()
                let first = Int(try reader.u16())
                let count = Int(try reader.u16())
                let occupied = Int(try reader.u16())
                let offset = Int(try reader.u32())
                let length = Int(try reader.u32())
                let crc = try reader.u32()
                guard chunk < 4096, present <= 5, occupied <= count, first + count <= ChunkVoxels.voxelsPerChunk,
                      (present == 0 || present == 3) ? (count == 0 && (present == 3 || first == 0) && offset == 0 && length == 0 && crc == 0) : count > 0 else {
                    throw VXFormatError.malformed("snapshot descriptor")
                }
                var blob: Int?
                if present != 0 && present != 3 {
                    guard (present != 2) == (occupied == count), length > 0, present != 4 || length == 2 * count else { throw VXFormatError.malformed("snapshot occupancy count") }
                    if let existing = references[offset] {
                        let cached = blobs[existing]
                        guard cached.count == count, cached.occupied == occupied, cached.length == length, cached.crc == crc, cached.mode == present else {
                            throw VXFormatError.malformed("inconsistent snapshot reference")
                        }
                        blobs[existing].lastUse = entries.count
                        if cached.block < newestBlock { blobs[existing].crossesRun = true }
                        blob = existing
                    } else {
                        guard offset == nextOffset else { throw VXFormatError.malformed("overlapping or missing snapshot payload") }
                        let k = try HistoryCoder.run(containing: offset, length: length, in: spans, index: index, data: run)
                        let start = offset - spans[k].lowerBound
                        newestBlock = k
                        nextOffset += length
                        blob = blobs.count
                        references[offset] = blobs.count
                        blobs.append(Blob(block: k, start: start, length: length, count: count, occupied: occupied, crc: crc, chunk: chunk, mode: present, lastUse: entries.count))
                    }
                }
                entries.append(Entry(session: session, chunk: chunk, type: type, first: first, blob: blob, emptyBuffer: present == 3))
            }
        }
        guard nextOffset == (spans.last?.upperBound ?? 0) else { throw VXFormatError.malformed("unreferenced snapshot payload") }
        var activeBlock = -1
        var active = Data()
        var past: [Int: Data] = [:]
        var lastBlob: Int?
        var lastValue: Data?
        for (ordinal, entry) in entries.enumerated() {
            if entry.blob != lastBlob {
                lastValue = nil
                if let id = entry.blob {
                    let blob = blobs[id]
                    let record = runs[blob.block]
                    let packed: Data
                    if blob.block < activeBlock, record.stored != nil {
                        guard let saved = past[id] else { throw VXFormatError.malformed("missing backward snapshot reference") }
                        packed = try Codec.decompress(saved, rawCount: blob.length, codec: .lz4)
                    } else {
                        if blob.block > activeBlock {
                            active = Data()
                            active = try readRun(record)
                            activeBlock = blob.block
                        }
                        let source = blob.block == activeBlock ? active : record.payload
                        let start = source.startIndex + blob.start
                        let slice = source[start..<(start + blob.length)]
                        packed = blob.mode == 4 ? slice.withUnsafeBytes { Data($0) } : slice
                        if blob.crossesRun, record.stored != nil, past[id] == nil {
                            guard let saved = Codec.compress(packed, codec: .lz4) else { throw VXFormatError.codec("packing a backward snapshot reference") }
                            past[id] = saved
                        }
                    }
                    lastValue = try expand(packed, blob: blob)
                }
                lastBlob = entry.blob
            }
            if let id = entry.blob, blobs[id].lastUse == ordinal { past.removeValue(forKey: id) }
            let voxels = lastValue.map { ChunkVoxels(first: entry.first, data: $0) } ?? (entry.emptyBuffer ? ChunkVoxels(first: entry.first, data: Data()) : nil)
            var snapshot = HistorySnapshot(session: entry.session, chunk: entry.chunk, type: entry.type, stats: stats[ordinal], voxels: voxels, masks: mask[ordinal])
            snapshot.v1Extras = fields[ordinal]
            try each(snapshot)
        }
    }

    private static func expand(_ bytes: Data, blob b: Blob) throws -> Data {
        let value: Data
        switch b.mode {
        case 4: value = bytes
        case 5:
            var output = Data(count: 2 * b.count)
            let valid = output.withUnsafeMutableBytes { out in
                bytes.withUnsafeBytes { raw in
                    vx_decode_pair_runs(raw.bindMemory(to: UInt8.self).baseAddress, raw.count, out.bindMemory(to: UInt8.self).baseAddress, b.count)
                }
            }
            guard valid != 0 else { throw VXFormatError.malformed("invalid voxel pair runs") }
            value = output
        default: value = try unpack(bytes, count: b.count, occupied: b.occupied, sparse: b.occupied != b.count)
        }
        guard CRC32C.checksum(value) == b.crc else { throw VXFormatError.chunkChecksum(b.chunk) }
        return value
    }
}
