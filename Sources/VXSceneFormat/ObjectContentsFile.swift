import Foundation

public enum ObjectContentsFile {
    static let kind: FourCC = "OBJC"
    static let metadataRecord: FourCC = "META"

    public static func isNewFormat(_ data: Data) -> Bool { SceneFileEncoding.matches(data, kind: kind) }

    public static func encode(metadata: Data, snapshots: [HistorySnapshot]) throws -> Data {
        guard metadata.starts(with: V1File.plistMagic) else { throw VXFormatError.malformed("expected binary object metadata") }
        guard metadata.count <= Codec.maxDecodedRecordBytes else { throw VXFormatError.unsupported("metadata size") }
        if snapshots.isEmpty { return try CompactFile.metadata(metadata) }
        if snapshots.count > 8 { return try FileSnapshotRuns.encodeFile(kind, metadata: CompactFile.metadataRecord(metadata), snapshots: snapshots) }
        if metadata.count >= 16 * 1024 && snapshots.contains(where: { !($0.voxels?.data.isEmpty ?? true) }) {
            let parts = try Parallel.map(2, threads: 2) { i in
                if i == 0 { return try [CompactFile.metadataRecord(metadata)] }
                return try FileSnapshotRuns.encode(snapshots).map { $0.sealed() }
            }
            return try SceneFileEncoding.file(kind, records: parts[0] + parts[1])
        }
        return try SceneFileEncoding.file(kind, records: [CompactFile.metadataRecord(metadata)] + FileSnapshotRuns.encode(snapshots))
    }

    public static func decode(_ data: Data) throws -> (metadata: Data, snapshots: [HistorySnapshot]) {
        var plist = Data()
        var snapshots: [HistorySnapshot] = []
        try decode(data, metadata: { plist = $0 }, each: { snapshots.append($0) })
        return (plist, snapshots)
    }

    public static func decode(_ data: Data, metadata acceptMetadata: (Data) throws -> Void, each: (HistorySnapshot) throws -> Void) throws {
        let file = try VXCFile.decode(data, expectedKind: kind, known: FileSnapshotRuns.known.union([metadataRecord]), lazy: [FileSnapshotRuns.run])
        let metadata = file.records.filter { $0.type == metadataRecord }
        guard metadata.count == 1, metadata[0].payload.starts(with: V1File.plistMagic) else { throw VXFormatError.malformed("object metadata") }
        try acceptMetadata(metadata[0].payload)
        try FileSnapshotRuns.decode(file, each: each)
    }

    public static func decodeVolume(_ data: Data, palette: PlistValue? = nil) throws -> ObjectVolume {
        var metadata: PlistValue = .dict([])
        var chunks: [ObjectVolumeChunk] = []
        try decode(data, metadata: { bytes in
            metadata = try V1Values.plist(.from(plist: HistoryCoder.plistRoot(bytes)))
        }, each: { snap in
            chunks.append(ObjectVolumeChunk(id: snap.chunk, session: snap.session, type: snap.type, stats: snap.stats,
                                        voxels: snap.voxels ?? ChunkVoxels(first: 0, data: Data()), masks: snap.masks))
        })
        let embedded: PlistValue?
        if case .dict? = metadata["pal"] { embedded = metadata["pal"] } else { embedded = nil }
        return ObjectVolume(metadata: metadata, palette: palette ?? embedded, chunks: chunks)
    }

    public static func v1Contents(_ data: Data) throws -> (metadata: Data, snapshots: [HistorySnapshot]) {
        let plist = try V1File.plist(data)
        guard let root = try HistoryCoder.plistRoot(plist) as? [String: Any] else { throw VXFormatError.malformed("object contents") }
        if (root["v"] as? NSNumber)?.intValue ?? 0 < 4 {
            guard root["chunks"] is Data, root["voxels"] is [Data] else { throw VXFormatError.malformed("legacy voxel arrays") }
            return (plist, [])
        }
        guard let entries = root["snapshots"] as? [[String: Any]] else { throw VXFormatError.malformed("object snapshots") }
        if entries.isEmpty { return (plist, []) }
        return try (PlistValue.objectBytes(root, snapshots: []), entries.map(SnapshotFileFields.read))
    }

    public static func fromV1(_ data: Data) throws -> Data {
        let read = try v1Contents(data)
        return try encode(metadata: read.metadata, snapshots: read.snapshots)
    }

    public static func toV1(_ data: Data) throws -> Data {
        let read = try decode(data)
        guard let root = try HistoryCoder.plistRoot(read.metadata) as? [String: Any] else { throw VXFormatError.malformed("object metadata") }
        if (root["v"] as? NSNumber)?.intValue ?? 0 < 4 {
            guard read.snapshots.isEmpty, root["chunks"] is Data, root["voxels"] is [Data] else { throw VXFormatError.malformed("legacy object") }
            return try V1File.lzfse(read.metadata)
        }
        if read.snapshots.isEmpty, let original = root["snapshots"] as? [Any], original.isEmpty {
            return try V1File.lzfse(read.metadata)
        }
        return try V1File.lzfse(PlistValue.objectBytes(root, snapshots: read.snapshots.map(SnapshotFileFields.olderEntry)))
    }
}
