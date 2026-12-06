import Foundation

enum CompactFile {
    private static let types: [FourCC] = ["NONE", "META", "SIDX", "SDAT", "SMSK", "MASK"]
    private static let contents: UInt8 = 0x80
    private static let history: UInt8 = 0xc0

    static func kind(_ tag: UInt8) -> FourCC? {
        switch tag & 0xc0 {
        case contents: return "OBJC"
        case history: return "OSNP"
        default: return nil
        }
    }

    static func metadata(_ metadata: Data) throws -> Data { try encodeMetadata(metadata).file }

    static func metadataRecord(_ metadata: Data) throws -> VXCRecord {
        let stored = try encodeMetadata(metadata)
        guard stored.compressed else { return VXCRecord("META", critical: true, payload: metadata) }
        let bytes = stored.file.dropFirst(5).dropLast(4)
        return VXCRecord("META", critical: true, codec: .lzfse, stored: StoredPayload(bytes: bytes, rawLength: metadata.count, crc: stored.crc))
    }

    private static func encodeMetadata(_ metadata: Data) throws -> (file: Data, compressed: Bool, crc: UInt32) {
        var capacity = min(64 << 10, metadata.count + 1024)
        guard var allocation = malloc(capacity + 9) else { throw VXFormatError.codec("metadata allocation") }
        let length: Int
        do { length = try Codec.compressMetadata(metadata, allocation: &allocation, capacity: &capacity) }
        catch { free(allocation); throw error }
        let buffer = allocation.assumingMemoryBound(to: UInt8.self)
        let start = buffer + 5
        let compressed = length > 0 && length <= metadata.count
        let size = compressed ? length : metadata.count
        if !compressed { metadata.copyBytes(to: start, count: size) }
        for (i, byte) in VXCFile.magic.enumerated() { buffer[i] = byte }
        buffer[4] = contents | 1 | (compressed ? CodecID.lzfse.rawValue << 3 : 0)
        let bodyCRC = CRC32C.checksum(UnsafeRawBufferPointer(start: start, count: size))
        var crc = CRC32C.checksum(UnsafeRawBufferPointer(start: buffer + 4, count: 1), seed: bodyCRC).littleEndian
        withUnsafeBytes(of: &crc) { bytes in
            UnsafeMutableRawPointer(start + size).copyMemory(from: bytes.baseAddress!, byteCount: 4)
        }
        let end = size + 9
        if capacity + 9 - end > 4096, let smaller = realloc(allocation, end) { allocation = smaller }
        return (Data(bytesNoCopy: allocation, count: end, deallocator: .free), compressed, bodyCRC)
    }

    static func encode(_ kind: FourCC, records: [VXCRecord]) throws -> Data {
        let all = records.isEmpty ? [VXCRecord(types[0], critical: true, payload: Data())] : records
        var out = Data(VXCFile.magic)
        for (i, record) in all.enumerated() { try append(record, kind: kind, more: i + 1 < all.count, to: &out) }
        return out
    }

    static func append(_ source: VXCRecord, kind: FourCC, more: Bool, to out: inout Data) throws {
        let record = source.sealed()
        let prefix = kind == "OBJC" ? contents : history
        guard let code = types.firstIndex(of: record.type) else { throw VXFormatError.unsupported("compact record \(record.type)") }
        let payload = record.stored?.bytes ?? record.payload
        let codec = record.stored == nil ? CodecID.none : record.codec
        var header = ByteWriter()
        header.u8(prefix | UInt8(code) | codec.rawValue << 3 | (more ? 0x20 : 0))
        if more { header.length(payload.count) }
        if codec != .none && !(code == 1 && !more) { header.length(record.stored!.rawLength) }
        out.append(contentsOf: header.bytes)
        out.append(payload)
        var crc = CRC32C.checksum(header.bytes, seed: record.stored?.crc ?? CRC32C.checksum(payload)).littleEndian
        withUnsafeBytes(of: &crc) { out.append(contentsOf: $0) }
    }

    static func matches(_ buf: UnsafeRawBufferPointer) -> Bool {
        buf.count >= 5 && buf.loadUnaligned(as: UInt32.self).littleEndian == 0x1A43_5856 && kind(buf[4]) != nil
    }

    static func readHeader(_ buf: UnsafeRawBufferPointer) throws -> VXCFile.Header {
        try visit(buf, expected: nil, known: nil, verify: true) { _, _, _, _, _ in }
    }

    static func decode(_ buf: UnsafeRawBufferPointer, owner: Data?, expected: FourCC?, known: Set<FourCC>?, verify: Bool, lazy: Set<FourCC>) throws -> VXCFile {
        var records: [VXCRecord] = []
        let header = try visit(buf, expected: expected, known: known, verify: verify) { type, codec, rawLength, payload, payloadCRC in
            if lazy.contains(type), codec != .none, let rawLength {
                records.append(VXCRecord(type, critical: true, codec: codec, stored: StoredPayload(bytes: VXCFile.view(payload, in: buf, owner: owner), rawLength: rawLength, crc: payloadCRC)))
                return
            }
            let data: Data
            if let rawLength { data = try Codec.decompress(payload, rawCount: rawLength, codec: codec) }
            else if codec == .none { data = lazy.contains(type) ? VXCFile.view(payload, in: buf, owner: owner) : Data(payload) }
            else { data = try Codec.inflateMetadata(payload) }
            var record = VXCRecord(type, critical: true, codec: codec, payload: data)
            record.storedLength = payload.count
            records.append(record)
        }
        return VXCFile(kind: header.kind, generation: 0, records: records)
    }

    private static func visit(_ buf: UnsafeRawBufferPointer, expected: FourCC?, known: Set<FourCC>?, verify: Bool,
                              body: (FourCC, CodecID, Int?, UnsafeRawBufferPointer, UInt32) throws -> Void) throws -> VXCFile.Header {
        guard let kind = kind(buf[4]) else { throw VXFormatError.badMagic }
        if let expected, expected != kind { throw VXFormatError.wrongKind(expected: expected.description, found: kind.description) }
        var reader = ByteReader(buf, offset: 4)
        var count = 0
        while true {
            let start = reader.offset
            let tag = try reader.u8()
            let code = Int(tag & 7)
            guard Self.kind(tag) == kind, code < types.count else { throw VXFormatError.unsupported("compact record \(tag)") }
            let type = types[code]
            let more = tag & 0x20 != 0
            guard let codec = CodecID(rawValue: (tag >> 3) & 3), codec != .zstd else { throw VXFormatError.unsupported("compact codec") }
            let storedLength = more ? try reader.length() : nil
            let implicitLength = code == 1 && !more
            let rawLength = codec != .none && !implicitLength ? try reader.length() : nil
            let size = storedLength ?? (reader.remaining - 4)
            let headerEnd = reader.offset
            guard size <= Codec.maxDecodedRecordBytes else { throw VXFormatError.malformed("oversized compact record") }
            let payload = try reader.slice(size, "compact payload")
            let crc = try reader.u32("compact checksum")
            let payloadCRC = CRC32C.checksum(payload)
            if verify && CRC32C.checksum(UnsafeRawBufferPointer(rebasing: buf[start..<headerEnd]), seed: payloadCRC) != crc {
                throw VXFormatError.recordChecksum(type.description)
            }
            if code == 0 {
                guard count == 0, !more, codec == .none, size == 0, kind == "OSNP" else { throw VXFormatError.malformed("empty file") }
            } else {
                if let known, !known.contains(type) { throw VXFormatError.unknownCriticalRecord(type.description) }
                guard codec == .none || rawLength != nil || codec == .lzfse else { throw VXFormatError.malformed("compact compression length") }
                try body(type, codec, rawLength, payload, payloadCRC)
                count += 1
            }
            if !more { break }
        }
        return VXCFile.Header(kind: kind, major: VXCFile.majorVersion, minor: VXCFile.minorVersion, flags: 0, generation: 0, recordCount: count)
    }
}

private extension ByteWriter {
    mutating func length(_ value: Int) {
        var n = value
        while n >= 128 { u8(UInt8(truncatingIfNeeded: n) | 128); n >>= 7 }
        u8(UInt8(n))
    }
}

private extension ByteReader {
    mutating func length() throws -> Int {
        var n = 0
        for shift in stride(from: 0, through: 28, by: 7) {
            let byte = try u8("record length")
            n |= Int(byte & 127) << shift
            if byte < 128 {
                guard n <= Codec.maxDecodedRecordBytes else { throw VXFormatError.malformed("oversized compact record") }
                return n
            }
        }
        throw VXFormatError.malformed("invalid compact length")
    }
}
