import Foundation

public enum SceneFileEncoding {
    public static func isNewFormat(_ data: Data) -> Bool { data.starts(with: VXCFile.magic) }

    static func file(_ kind: FourCC, records: [VXCRecord]) throws -> Data {
        try CompactFile.encode(kind, records: records)
    }

    static func matches(_ data: Data, kind: FourCC) -> Bool {
        guard data.count >= 5, isNewFormat(data) else { return false }
        if let compact = CompactFile.kind(data[data.startIndex + 4]) { return compact == kind }
        guard data.count >= 12 else { return false }
        return data.withUnsafeBytes { $0.loadUnaligned(fromByteOffset: 8, as: UInt32.self).littleEndian == kind.rawValue }
    }

}
