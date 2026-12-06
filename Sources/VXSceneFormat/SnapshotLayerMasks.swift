import Foundation

public struct SnapshotLayerMasks: Equatable, Sendable {
    public static let recordType: FourCC = "SMSK"
    public let occupied: Data?
    public let deselected: Data?

    public init?(occupied: Data?, deselected: Data?) throws {
        guard occupied != nil || deselected != nil else { return nil }
        for case let mask? in [occupied, deselected] where !mask.isEmpty && mask.count != 256 {
            throw VXFormatError.malformed("snapshot layer mask length")
        }
        self.occupied = occupied
        self.deselected = deselected
    }

    static let compactType: FourCC = "MASK"

    static func records(for masks: some Collection<SnapshotLayerMasks?>) -> [VXCRecord] {
        guard masks.contains(where: { $0 != nil }) else { return [] }
        var bytes = ByteWriter()
        var previous: SnapshotLayerMasks?
        for mask in masks {
            func mode(_ value: Data?, previous: Data?) -> UInt8 {
                guard let value else { return 0 }
                if value.isEmpty { return 1 }
                return previous == value ? 2 : 3
            }
            let a = mode(mask?.occupied, previous: previous?.occupied)
            let b = mode(mask?.deselected, previous: previous?.deselected)
            bytes.u8(a | b << 2)
            if a == 3, let data = mask?.occupied { writeMask(data, to: &bytes) }
            if b == 3, let data = mask?.deselected { writeMask(data, to: &bytes) }
            previous = mask
        }
        return [VXCRecord(compactType, critical: true, codec: .lz4, payload: bytes.data)]
    }

    private static func writeMask(_ data: Data, to writer: inout ByteWriter) {
        data.withUnsafeBytes { (bytes: UnsafeRawBufferPointer) in
            var sparse: [UInt8] = []
            for (index, byte) in bytes.enumerated() where byte != 0 {
                sparse.append(UInt8(index))
                sparse.append(byte)
                if sparse.count == 256 {
                    writer.u8(255)
                    writer.append(bytes)
                    return
                }
            }
            writer.u8(UInt8(sparse.count / 2))
            writer.append(sparse)
        }
    }

    private static func mask(_ mode: UInt8, previous: Data?, reader: inout ByteReader) throws -> Data? {
        switch mode {
        case 0: return nil
        case 1: return Data()
        case 2:
            guard let previous, !previous.isEmpty else { throw VXFormatError.malformed("invalid repeated mask") }
            return previous
        default:
            let count = Int(try reader.u8())
            if count == 255 { return Data(try reader.slice(256, "layer mask")) }
            guard count < 128 else { throw VXFormatError.malformed("layer mask length") }
            var data = Data(count: 256)
            var last = -1
            for _ in 0..<count {
                let index = Int(try reader.u8())
                let value = try reader.u8()
                guard index > last, value != 0 else { throw VXFormatError.malformed("sparse layer mask") }
                data[index] = value
                last = index
            }
            return data
        }
    }

    static func read(from file: VXCFile, count: Int) throws -> [Int: SnapshotLayerMasks] {
        let records = file.records.filter { $0.type == recordType || $0.type == compactType }
        guard records.count <= 1 else { throw VXFormatError.malformed("duplicate layer mask record") }
        guard let record = records.first else { return [:] }
        if record.type == recordType { return try decode(record.payload, count: count) }
        return try record.payload.withUnsafeBytes { buf in
            var reader = ByteReader(buf)
            var values: [Int: SnapshotLayerMasks] = [:]
            var previous: SnapshotLayerMasks?
            for i in 0..<count {
                let flags = try reader.u8()
                guard flags < 16 else { throw VXFormatError.malformed("layer mask flags") }
                previous = try Self(occupied: mask(flags & 3, previous: previous?.occupied, reader: &reader),
                                    deselected: mask(flags >> 2, previous: previous?.deselected, reader: &reader))
                values[i] = previous
            }
            guard reader.remaining == 0 else { throw VXFormatError.malformed("trailing layer mask bytes") }
            return values
        }
    }

    init(cbor: CBOR) throws {
        guard let pair = cbor.arrayValue, pair.count == 2,
              pair.allSatisfy({ $0.isNull || $0.bytesValue != nil }),
              let masks = try Self(occupied: pair[0].bytesValue, deselected: pair[1].bytesValue) else {
            throw VXFormatError.malformed("snapshot layer masks")
        }
        self = masks
    }

    static func readV1(_ storage: [String: Any]) throws -> Self? {
        func bytes(_ key: String) throws -> Data? {
            guard let value = storage[key] else { return nil }
            guard let mask = value as? Data else { throw VXFormatError.malformed("snapshot \(key) is not data") }
            return mask
        }
        return try Self(occupied: bytes("lc"), deselected: bytes("dlc"))
    }

    static func decode(_ payload: Data?, count: Int) throws -> [Int: SnapshotLayerMasks] {
        guard let payload else { return [:] }
        guard let entries = try CBORDecoder.decode(payload).mapValue else { throw VXFormatError.malformed("SMSK table") }
        var masks: [Int: SnapshotLayerMasks] = [:]
        for (key, pair) in entries {
            guard let ordinal = key.uint64Value, ordinal < UInt64(count) else { throw VXFormatError.malformed("SMSK snapshot index") }
            masks[Int(ordinal)] = try SnapshotLayerMasks(cbor: pair)
        }
        return masks
    }
}
