import Foundation

public struct HistorySnapshot: Equatable, Sendable {
    public var session: Int
    public var chunk: Int
    public var type: Int
    public var voxels: ChunkVoxels?
    public var masks: SnapshotLayerMasks?
    public var stats: SnapshotStats
    var v1Extras: Data?

    public init(session: Int, chunk: Int, type: Int, stats: SnapshotStats, voxels: ChunkVoxels?, masks: SnapshotLayerMasks? = nil) {
        self.session = session
        self.stats = stats
        self.chunk = chunk
        self.type = type
        self.voxels = voxels
        self.masks = masks
    }

}

enum HistoryCoder {
    static func spans(_ rawLengths: [Int]) -> [Range<Int>] {
        var start = 0
        return rawLengths.map { n in
            defer { start += n }
            return start..<(start + n)
        }
    }

    static func run(containing offset: Int, length: Int, in spans: [Range<Int>], index: FourCC = FileSnapshotRuns.index, data: FourCC = FileSnapshotRuns.run) throws -> Int {
        guard offset >= 0, length >= 0, length <= Int.max - offset else { throw VXFormatError.malformed("snapshot span overflow") }
        var lo = 0, hi = spans.count - 1
        while lo < hi {
            let mid = (lo + hi + 1) / 2
            if spans[mid].lowerBound <= offset { lo = mid } else { hi = mid - 1 }
        }
        guard lo < spans.count, offset >= spans[lo].lowerBound, offset + length <= spans[lo].upperBound else {
            if let last = spans.last, offset + length <= last.upperBound { throw VXFormatError.malformed("\(index) entry runs from one \(data) record into the next") }
            throw VXFormatError.malformed("\(index) entry beyond \(data)")
        }
        return lo
    }
    static func plistRoot(_ raw: Data) throws -> Any {
        let d: Data
        if raw.starts(with: [0x62, 0x70, 0x6C, 0x69]) {
            d = raw
        } else if let x = Codec.streamDecode(raw), !x.isEmpty {
            d = x
        } else {
            d = raw
        }
        return try PropertyListSerialization.propertyList(from: d, format: nil)
    }

    static func snapshot(_ entry: [String: Any]) throws -> (HistorySnapshot, valid: Bool) {
        guard let s = entry["s"] as? [String: Any] else { throw VXFormatError.malformed("history snapshot") }
        let d = try V1Snapshot.decode(s)
        let masks = try SnapshotLayerMasks.readV1(s)
        guard let st = s["st"] as? [String: Any] else { throw VXFormatError.malformed("snapshot statistics") }
        return try (HistorySnapshot(session: d.session, chunk: d.chunk, type: d.type, stats: SnapshotStats(plist: st), voxels: d.voxels, masks: masks), d.valid)
    }

}
