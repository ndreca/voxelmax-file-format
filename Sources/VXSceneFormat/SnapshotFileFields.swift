import Foundation

enum SnapshotFileFields {
    static func read(_ entry: [String: Any]) throws -> HistorySnapshot {
        let (decoded, valid) = try HistoryCoder.snapshot(entry)
        var snapshot = decoded
        guard valid else { throw VXFormatError.malformed("invalid file snapshot") }
        let canonical = CBOR.from(plist: generated(snapshot).foundationValue)
        snapshot.v1Extras = changes(from: canonical, to: .from(plist: entry))?.encoded
        return snapshot
    }

    static func generated(_ snapshot: HistorySnapshot) -> PlistValue {
        let id: [String: Any] = ["s": snapshot.session, "c": snapshot.chunk, "t": snapshot.type]
        var storage: [String: Any] = ["id": id, "st": snapshot.stats.plist]
        storage["ds"] = snapshot.voxels?.data
        storage["lc"] = snapshot.masks?.occupied
        storage["dlc"] = snapshot.masks?.deselected
        return V1Values.plist(.from(plist: ["s": storage]))
    }

    static func olderEntry(_ snapshot: HistorySnapshot) throws -> PlistValue {
        guard let fields = snapshot.v1Extras else {
            guard (0..<4096).contains(snapshot.chunk) else { throw VXFormatError.malformed("snapshot chunk ID") }
            guard writable(snapshot) else {
                throw VXFormatError.malformed("snapshot \(snapshot.chunk) cannot be written in the original encoding")
            }
            return generated(snapshot)
        }
        let entry = V1Values.plist(restore(CBOR.from(plist: generated(snapshot).foundationValue), try CBORDecoder.decode(fields)))
        guard let written = try PropertyListSerialization.propertyList(from: PlistValue.binary(entry), format: nil) as? [String: Any] else {
            throw VXFormatError.malformed("snapshot \(snapshot.chunk) cannot be written in the original encoding")
        }
        let (read, valid) = try HistoryCoder.snapshot(written)
        guard valid, read.voxels == snapshot.voxels || occupied(read.voxels) >= occupied(snapshot.voxels) else {
            throw VXFormatError.malformed("snapshot \(snapshot.chunk) cannot be written in the original encoding")
        }
        return entry
    }

    private static func writable(_ snapshot: HistorySnapshot) -> Bool {
        let stats = snapshot.stats, upper = ChunkVoxels.voxelsPerChunk - 1
        guard stats.count >= 0, stats.selectedCount >= 0 else { return false }
        guard stats.count > 0 else { return occupied(snapshot.voxels) == 0 }
        let first = stats.min[3], last = stats.max[3]
        guard first >= 0, last >= first, last <= upper else { return false }
        if stats.extentMax[3] >= stats.extentMin[3], stats.extentMin[3] < 0 || stats.extentMax[3] > upper { return false }
        var span = last - first + 1
        if stats.selectedCount > 0 {
            let a = stats.selectedMin[3], b = stats.selectedMax[3]
            guard a >= 0, b >= a, b <= upper else { return false }
            if snapshot.type == V1Snapshot.selectionType { span = b - a + 1 }
        } else if snapshot.type == V1Snapshot.selectionType {
            span = 0
        }
        return (snapshot.voxels?.count ?? 0) == span
    }

    private static func occupied(_ voxels: ChunkVoxels?) -> Int {
        guard let voxels else { return 0 }
        return voxels.data.withUnsafeBytes { raw in
            var count = 0, i = 0
            while i + 8 <= raw.count {
                let w = raw.loadUnaligned(fromByteOffset: i, as: UInt64.self)
                count += ((((w | w >> 8) & 0x00FF_00FF_00FF_00FF) &+ 0x00FF_00FF_00FF_00FF) & 0x0100_0100_0100_0100).nonzeroBitCount
                i += 8
            }
            for j in stride(from: i, to: raw.count, by: 2) where raw[j] | raw[j + 1] != 0 { count += 1 }
            return count
        }
    }

    private static func changes(from base: CBOR, to value: CBOR) -> CBOR? {
        guard base != value else { return nil }
        guard let old = base.mapValue, let new = value.mapValue else { return value }
        var fields: [CBOR: CBOR] = [:]
        for (key, v) in new {
            if let before = old[key] { fields[key] = changes(from: before, to: v) }
            else { fields[key] = v }
        }
        for key in old.keys where new[key] == nil { fields[key] = .null }
        return .map(fields)
    }

    private static func restore(_ value: CBOR, _ fields: CBOR) -> CBOR {
        guard var result = value.mapValue, let updates = fields.mapValue else { return fields }
        for (key, v) in updates {
            if v.isNull { result.removeValue(forKey: key) }
            else { result[key] = result[key].map { restore($0, v) } ?? v }
        }
        return .map(result)
    }
}
