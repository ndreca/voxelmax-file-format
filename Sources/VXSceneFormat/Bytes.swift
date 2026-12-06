import Foundation

public enum VXFormatError: Error, CustomStringConvertible, Equatable {
    case truncated(String)
    case badMagic
    case newerMajorVersion(Int)
    case headerChecksum
    case recordChecksum(String)
    case chunkChecksum(Int)
    case unknownCriticalRecord(String)
    case missingRecord(String)
    case wrongKind(expected: String, found: String)
    case codec(String)
    case cbor(String)
    case malformed(String)
    case unsupported(String)
    case io(String)

    public var description: String {
        switch self {
        case .truncated(let s): return "truncated data: \(s)"
        case .badMagic: return "not a Voxel Max container (bad magic)"
        case .newerMajorVersion(let v): return "made with a newer Voxel Max (format major version \(v))"
        case .headerChecksum: return "container header CRC-32C mismatch"
        case .recordChecksum(let t): return "record \(t) CRC-32C mismatch"
        case .chunkChecksum(let id): return "chunk \(id) CRC-32C mismatch"
        case .unknownCriticalRecord(let t): return "unknown critical record \(t)"
        case .missingRecord(let t): return "missing record \(t)"
        case .wrongKind(let e, let f): return "expected container kind \(e), found \(f)"
        case .codec(let s): return "codec error: \(s)"
        case .cbor(let s): return "CBOR error: \(s)"
        case .malformed(let s): return "malformed: \(s)"
        case .unsupported(let s): return "unsupported: \(s)"
        case .io(let s): return "I/O error: \(s)"
        }
    }
}

public struct ByteWriter {
    public private(set) var bytes: [UInt8] = []

    public init(capacity: Int = 0) {
        bytes.reserveCapacity(capacity)
    }

    public var count: Int { bytes.count }

    public mutating func u8(_ v: UInt8) { bytes.append(v) }

    public mutating func u16(_ v: UInt16) {
        bytes.append(UInt8(truncatingIfNeeded: v))
        bytes.append(UInt8(truncatingIfNeeded: v >> 8))
    }

    public mutating func u32(_ v: UInt32) {
        for i in 0..<4 { bytes.append(UInt8(truncatingIfNeeded: v >> (8 * UInt32(i)))) }
    }

    public mutating func u64(_ v: UInt64) {
        for i in 0..<8 { bytes.append(UInt8(truncatingIfNeeded: v >> (8 * UInt64(i)))) }
    }

    public mutating func append(_ data: Data) { bytes.append(contentsOf: data) }

    public mutating func append(_ b: [UInt8]) { bytes.append(contentsOf: b) }

    public mutating func append(_ b: UnsafeRawBufferPointer) { bytes.append(contentsOf: b) }

    public mutating func pad(to multiple: Int) {
        let r = bytes.count % multiple
        if r != 0 { bytes.append(contentsOf: repeatElement(0, count: multiple - r)) }
    }

    public mutating func patchU32(at offset: Int, _ v: UInt32) {
        for i in 0..<4 { bytes[offset + i] = UInt8(truncatingIfNeeded: v >> (8 * UInt32(i))) }
    }

    public var data: Data { Data(bytes) }
}

public struct ByteReader {
    public let base: UnsafeRawBufferPointer
    public var offset: Int

    public init(_ base: UnsafeRawBufferPointer, offset: Int = 0) {
        self.base = base
        self.offset = offset
    }

    public var remaining: Int { base.count - offset }

    mutating func need(_ n: Int, _ what: String) throws {
        if n < 0 || offset < 0 || offset > base.count || n > base.count - offset { throw VXFormatError.truncated(what) }
    }

    public mutating func u8(_ what: String = "u8") throws -> UInt8 {
        try need(1, what)
        defer { offset += 1 }
        return base[offset]
    }

    public mutating func u16(_ what: String = "u16") throws -> UInt16 {
        try need(2, what)
        defer { offset += 2 }
        return base.loadUnaligned(fromByteOffset: offset, as: UInt16.self).littleEndian
    }

    public mutating func u32(_ what: String = "u32") throws -> UInt32 {
        try need(4, what)
        defer { offset += 4 }
        return base.loadUnaligned(fromByteOffset: offset, as: UInt32.self).littleEndian
    }

    public mutating func u64(_ what: String = "u64") throws -> UInt64 {
        try need(8, what)
        defer { offset += 8 }
        return base.loadUnaligned(fromByteOffset: offset, as: UInt64.self).littleEndian
    }

    public mutating func slice(_ n: Int, _ what: String) throws -> UnsafeRawBufferPointer {
        try need(n, what)
        defer { offset += n }
        return UnsafeRawBufferPointer(rebasing: base[offset..<(offset + n)])
    }
}

public struct FourCC: Hashable, Sendable, CustomStringConvertible, ExpressibleByStringLiteral, Comparable {
    public let rawValue: UInt32

    public init(rawValue: UInt32) { self.rawValue = rawValue }

    public init(_ s: String) {
        let b = Array(s.utf8)
        precondition(b.count == 4, "FourCC needs four ASCII bytes")
        rawValue = UInt32(b[0]) | UInt32(b[1]) << 8 | UInt32(b[2]) << 16 | UInt32(b[3]) << 24
    }

    public init(stringLiteral value: String) { self.init(value) }

    public var description: String {
        let b = (0..<4).map { UInt8(truncatingIfNeeded: rawValue >> (8 * UInt32($0))) }
        if b.allSatisfy({ $0 >= 0x20 && $0 < 0x7F }) { return String(decoding: b, as: UTF8.self) }
        return String(format: "0x%08x", rawValue)
    }

    public static func < (a: FourCC, b: FourCC) -> Bool { a.description < b.description }
}
