import Foundation

public struct StoredPayload: Equatable, Sendable {
    public var bytes: Data
    public var rawLength: Int
    public var crc: UInt32
}

public struct VXCRecord: Equatable, Sendable {
    public var type: FourCC
    public var critical: Bool
    public var codec: CodecID
    public var payload: Data
    public var storedLength: Int = 0
    public var stored: StoredPayload?

    public init(_ type: FourCC, critical: Bool, codec: CodecID = .none, payload: Data) {
        self.type = type
        self.critical = critical
        self.codec = codec
        self.payload = payload
    }

    public init(_ type: FourCC, critical: Bool, codec: CodecID = .none, cbor: CBOR) {
        self.init(type, critical: critical, codec: codec, payload: cbor.encoded)
    }

    public init(_ type: FourCC, critical: Bool, codec: CodecID, stored: StoredPayload) {
        self.init(type, critical: critical, codec: codec, payload: Data())
        self.stored = stored
        storedLength = stored.bytes.count
    }

    public func cbor() throws -> CBOR { try CBORDecoder.decode(payload) }

    public func sealed() -> VXCRecord {
        guard stored == nil, codec != .none else { return self }
        guard let c = Codec.compress(payload, codec: codec), c.count < payload.count else { return VXCRecord(type, critical: critical, payload: payload) }
        return VXCRecord(type, critical: critical, codec: codec, stored: StoredPayload(bytes: c, rawLength: payload.count, crc: CRC32C.checksum(c)))
    }

    public static func == (a: VXCRecord, b: VXCRecord) -> Bool {
        a.type == b.type && a.critical == b.critical && a.payload == b.payload && a.stored == b.stored
    }
}

public struct VXCFile: Sendable {
    public static let magic: [UInt8] = [0x56, 0x58, 0x43, 0x1A]
    public static let majorVersion: UInt16 = 2
    public static let minorVersion: UInt16 = 0
    public static let headerSize = 32
    public static let recordHeaderSize = 32

    public var kind: FourCC
    public var major: UInt16 = VXCFile.majorVersion
    public var minor: UInt16 = VXCFile.minorVersion
    public var flags: UInt32 = 0
    public var generation: UInt64
    public var records: [VXCRecord]

    public init(kind: FourCC, generation: UInt64, records: [VXCRecord]) {
        self.kind = kind
        self.generation = generation
        self.records = records
    }

    public func record(_ type: FourCC) -> VXCRecord? { records.first { $0.type == type } }

    public func require(_ type: FourCC) throws -> VXCRecord {
        guard let r = record(type) else { throw VXFormatError.missingRecord(type.description) }
        return r
    }

    public func encoded() -> Data {
        var w = ByteWriter(capacity: Self.headerSize + records.reduce(0) { $0 + Self.recordHeaderSize + $1.payload.count + ($1.stored?.bytes.count ?? 0) + 8 })
        w.append(Self.magic)
        w.u16(major)
        w.u16(minor)
        w.u32(kind.rawValue)
        w.u32(flags)
        w.u64(generation)
        w.u32(UInt32(records.count))
        let headerCRC = w.bytes.withUnsafeBytes { CRC32C.checksum(UnsafeRawBufferPointer(rebasing: $0[0..<28])) }
        w.u32(headerCRC)
        for r in records {
            var stored = r.payload
            var codec = CodecID.none
            if let s = r.stored {
                stored = s.bytes
                codec = r.codec
            } else if r.codec != .none, let c = Codec.compress(r.payload, codec: r.codec), c.count < r.payload.count {
                stored = c
                codec = r.codec
            }
            var flags: UInt32 = r.critical ? 1 : 0
            if codec != .none { flags |= 2 | UInt32(codec.rawValue) << 8 }
            w.u32(r.type.rawValue)
            w.u32(flags)
            w.u64(UInt64(stored.count))
            w.u64(UInt64(r.stored?.rawLength ?? r.payload.count))
            w.u32(r.stored?.crc ?? CRC32C.checksum(stored))
            w.u32(0)
            w.append(stored)
            w.pad(to: 8)
        }
        return w.data
    }

    public struct Header: Sendable {
        public var kind: FourCC
        public var major: UInt16
        public var minor: UInt16
        public var flags: UInt32
        public var generation: UInt64
        public var recordCount: Int
    }

    public static func readHeader(_ buf: UnsafeRawBufferPointer) throws -> Header {
        if CompactFile.matches(buf) { return try CompactFile.readHeader(buf) }
        guard buf.count >= headerSize else { throw VXFormatError.truncated("container header") }
        guard buf.loadUnaligned(as: UInt32.self).littleEndian == 0x1A43_5856 else { throw VXFormatError.badMagic }
        var r = ByteReader(buf, offset: 4)
        let major = try r.u16()
        let minor = try r.u16()
        let kind = FourCC(rawValue: try r.u32())
        let flags = try r.u32()
        let generation = try r.u64()
        let count = try r.u32()
        let crc = try r.u32()
        if major > majorVersion { throw VXFormatError.newerMajorVersion(Int(major)) }
        if CRC32C.checksum(UnsafeRawBufferPointer(rebasing: buf[0..<28])) != crc { throw VXFormatError.headerChecksum }
        return Header(kind: kind, major: major, minor: minor, flags: flags, generation: generation, recordCount: Int(count))
    }

    public static func decode(_ data: Data, expectedKind: FourCC? = nil, known: Set<FourCC>? = nil, verify: Bool = true, lazy: Set<FourCC> = []) throws -> VXCFile {
        try data.withUnsafeBytes { try decode($0, owner: data, expectedKind: expectedKind, known: known, verify: verify, lazy: lazy) }
    }

    public static func decode(_ buf: UnsafeRawBufferPointer, expectedKind: FourCC? = nil, known: Set<FourCC>? = nil, verify: Bool = true, lazy: Set<FourCC> = []) throws -> VXCFile {
        try decode(buf, owner: nil, expectedKind: expectedKind, known: known, verify: verify, lazy: lazy)
    }

    static func view(_ payload: UnsafeRawBufferPointer, in buf: UnsafeRawBufferPointer, owner: Data?) -> Data {
        guard let owner, let start = buf.baseAddress, let p = payload.baseAddress else { return Data(payload) }
        let index = owner.startIndex + start.distance(to: p)
        return owner[index..<(index + payload.count)]
    }

    private static func decode(_ buf: UnsafeRawBufferPointer, owner: Data?, expectedKind: FourCC?, known: Set<FourCC>?, verify: Bool, lazy: Set<FourCC>) throws -> VXCFile {
        if CompactFile.matches(buf) {
            return try CompactFile.decode(buf, owner: owner, expected: expectedKind, known: known, verify: verify, lazy: lazy)
        }
        let h = try readHeader(buf)
        if let e = expectedKind, e != h.kind { throw VXFormatError.wrongKind(expected: e.description, found: h.kind.description) }
        var r = ByteReader(buf, offset: headerSize)
        guard h.recordCount <= r.remaining / 32 else { throw VXFormatError.truncated("record count \(h.recordCount) exceeds data") }
        var records: [VXCRecord] = []
        records.reserveCapacity(h.recordCount)
        for _ in 0..<h.recordCount {
            let type = FourCC(rawValue: try r.u32("record type"))
            let flags = try r.u32("record flags")
            let storedLength = try r.u64("record length")
            let rawLength = try r.u64("record raw length")
            let crc = try r.u32("record crc")
            _ = try r.u32("record reserved")
            guard storedLength <= UInt64(r.remaining), rawLength < (1 << 40) else { throw VXFormatError.truncated("record \(type) payload") }
            let stored = try r.slice(Int(storedLength), "record \(type) payload")
            let pad = (8 - Int(storedLength) % 8) % 8
            if pad > 0 { _ = try r.slice(min(pad, r.remaining), "record padding") }
            let critical = flags & 1 != 0
            if let known, !known.contains(type), critical { throw VXFormatError.unknownCriticalRecord(type.description) }
            if verify, CRC32C.checksum(stored) != crc { throw VXFormatError.recordChecksum(type.description) }
            let compressed = flags & 2 != 0
            let codecRaw = UInt8((flags >> 8) & 0xFF)
            guard let codec = CodecID(rawValue: codecRaw) else { throw VXFormatError.unsupported("codec id \(codecRaw) in record \(type)") }
            if compressed, lazy.contains(type) {
                records.append(VXCRecord(type, critical: critical, codec: codec, stored: StoredPayload(bytes: view(stored, in: buf, owner: owner), rawLength: Int(rawLength), crc: crc)))
                continue
            }
            let payload: Data
            if compressed {
                payload = try Codec.decompress(stored, rawCount: Int(rawLength), codec: codec)
            } else {
                guard rawLength == storedLength else { throw VXFormatError.malformed("record \(type) raw length differs from stored length") }
                payload = lazy.contains(type) ? view(stored, in: buf, owner: owner) : Data(stored)
            }
            var rec = VXCRecord(type, critical: critical, codec: compressed ? codec : .none, payload: payload)
            rec.storedLength = Int(storedLength)
            records.append(rec)
        }
        var f = VXCFile(kind: h.kind, generation: h.generation, records: records)
        f.major = h.major
        f.minor = h.minor
        f.flags = h.flags
        return f
    }
}
