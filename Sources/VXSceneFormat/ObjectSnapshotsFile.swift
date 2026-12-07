import Foundation

public enum ObjectSnapshotsFile {
    public static func v1Snapshots(_ data: Data) throws -> [HistorySnapshot] {
        guard let values = try HistoryCoder.plistRoot(data) as? [[String: Any]] else { throw VXFormatError.malformed("snapshot list") }
        return try values.map(SnapshotFileFields.read)
    }

    public static func isNewFormat(_ data: Data) -> Bool { SceneFileEncoding.matches(data, kind: "OSNP") }
    public static func encode(_ snapshots: [HistorySnapshot]) throws -> Data {
        if snapshots.count > 8 { return try FileSnapshotRuns.encodeFile("OSNP", snapshots: snapshots) }
        return try SceneFileEncoding.file("OSNP", records: FileSnapshotRuns.encode(snapshots))
    }

    public static func decode(_ data: Data, each: (HistorySnapshot) throws -> Void) throws {
        let file = try VXCFile.decode(data, expectedKind: "OSNP", known: FileSnapshotRuns.known, lazy: [FileSnapshotRuns.run])
        try FileSnapshotRuns.decode(file, each: each)
    }

    public static func decode(_ data: Data) throws -> [HistorySnapshot] {
        var snapshots: [HistorySnapshot] = []
        try decode(data) { snapshots.append($0) }
        return snapshots
    }

    public static func fromV1(_ data: Data) throws -> Data { try encode(v1Snapshots(data)) }
    public static func toV1(_ data: Data) throws -> Data { try V1File.lzfse(PlistValue.binary(.array(decode(data).map(SnapshotFileFields.olderEntry)))) }
}
