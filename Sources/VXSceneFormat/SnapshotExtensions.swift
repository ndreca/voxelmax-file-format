import Foundation

enum SnapshotExtensions {
    static func encoded(_ snapshots: [HistorySnapshot]) -> Data {
        let count = snapshots.reduce(0) { $0 + ($1.v1Extras == nil ? 0 : 1) }
        guard count > 0 else { return Data() }
        var bytes: [UInt8] = []
        CBOREncoder.head(5, UInt64(count), &bytes)
        for (ordinal, snapshot) in snapshots.enumerated() {
            guard let value = snapshot.v1Extras else { continue }
            CBOREncoder.head(0, UInt64(ordinal), &bytes)
            bytes.append(contentsOf: value)
        }
        return Data(bytes)
    }

    static func read(_ data: Data, count: Int) throws -> [Int: Data] {
        guard !data.isEmpty else { return [:] }
        return try data.withUnsafeBytes { bytes in
            var reader = ByteReader(bytes)
            let tag = try reader.u8()
            guard tag >> 5 == 5 else { throw VXFormatError.malformed("snapshot extensions") }
            var fields: [Int: Data] = [:]
            try items(tag, reader: &reader) { input in
                guard let key = try CBORDecoder.item(&input, depth: 1).intValue, key >= 0, key < count,
                      fields[key] == nil, input.remaining > 0, input.base[input.offset] >> 5 == 5 else {
                    throw VXFormatError.malformed("snapshot extension index")
                }
                let start = data.startIndex + input.offset
                try skip(&input, depth: 1)
                fields[key] = data[start..<(data.startIndex + input.offset)]
            }
            guard reader.remaining == 0 else { throw VXFormatError.malformed("trailing snapshot extensions") }
            return fields
        }
    }

    private static func items(_ tag: UInt8, reader: inout ByteReader, body: (inout ByteReader) throws -> Void) throws {
        if let length = try CBORDecoder.argument(&reader, tag & 31) {
            let count = try CBORDecoder.length(length, reader)
            for _ in 0..<count { try body(&reader) }
        } else {
            while !CBORDecoder.isBreak(reader) { try body(&reader) }
            _ = try reader.u8()
        }
    }

    private static func skip(_ reader: inout ByteReader, depth: Int) throws {
        guard depth <= CBORDecoder.maxDepth else { throw VXFormatError.cbor("nesting too deep") }
        let tag = try reader.u8()
        switch tag >> 5 {
        case 4:
            try items(tag, reader: &reader) { try skip(&$0, depth: depth + 1) }
        case 5:
            var keys = Set<CBOR>()
            try items(tag, reader: &reader) { input in
                let key = try CBORDecoder.item(&input, depth: depth + 1)
                guard keys.insert(key).inserted else { throw VXFormatError.cbor("duplicate map key") }
                try skip(&input, depth: depth + 1)
            }
        case 6:
            guard try CBORDecoder.argument(&reader, tag & 31) != nil else { throw VXFormatError.cbor("indefinite tag") }
            try skip(&reader, depth: depth + 1)
        case 2 where tag & 31 != 31:
            let length = try CBORDecoder.argument(&reader, tag & 31)!
            _ = try reader.slice(CBORDecoder.length(length, reader), "extension bytes")
        default:
            reader.offset -= 1
            _ = try CBORDecoder.item(&reader, depth: depth)
        }
    }
}
