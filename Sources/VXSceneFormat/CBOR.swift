import Foundation

public indirect enum CBOR: Hashable, Sendable {
    case unsigned(UInt64)
    case negative(UInt64)
    case bytes(Data)
    case text(String)
    case array([CBOR])
    case map([CBOR: CBOR])
    case tagged(UInt64, CBOR)
    case simple(UInt8)
    case bool(Bool)
    case null
    case undefined
    case float(Double)

    public static func int(_ v: Int) -> CBOR {
        v >= 0 ? .unsigned(UInt64(v)) : .negative(UInt64(-1 - v))
    }

    public static func uint(_ v: UInt64) -> CBOR { .unsigned(v) }

    public static func floats(_ v: [Float]) -> CBOR { .array(v.map { .float(Double($0)) }) }

    public static func ints(_ v: [Int]) -> CBOR { .array(v.map { .int($0) }) }

    public static func object(_ pairs: [String: CBOR]) -> CBOR {
        var m: [CBOR: CBOR] = [:]
        for (k, v) in pairs { m[.text(k)] = v }
        return .map(m)
    }

    public var intValue: Int? {
        switch self {
        case .unsigned(let u): return u <= UInt64(Int.max) ? Int(u) : nil
        case .negative(let n): return n <= UInt64(Int.max) ? -1 - Int(n) : nil
        case .float(let d): return d.rounded() == d && abs(d) < 9.0e15 ? Int(d) : nil
        default: return nil
        }
    }

    public var uint64Value: UInt64? {
        if case .unsigned(let u) = self { return u }
        return nil
    }

    public var doubleValue: Double? {
        switch self {
        case .float(let d): return d
        case .unsigned(let u): return Double(u)
        case .negative(let n): return -1 - Double(n)
        default: return nil
        }
    }

    public var stringValue: String? {
        if case .text(let s) = self { return s }
        return nil
    }

    public var bytesValue: Data? {
        if case .bytes(let d) = self { return d }
        return nil
    }

    public var arrayValue: [CBOR]? {
        if case .array(let a) = self { return a }
        return nil
    }

    public var mapValue: [CBOR: CBOR]? {
        if case .map(let m) = self { return m }
        return nil
    }

    public var boolValue: Bool? {
        if case .bool(let b) = self { return b }
        return nil
    }

    public var isNull: Bool {
        if case .null = self { return true }
        return false
    }

    public subscript(key: String) -> CBOR? {
        mapValue?[.text(key)]
    }

    public var floatArray: [Float]? {
        arrayValue?.compactMap { $0.doubleValue.map { Float($0) } }
    }

    public var intArray: [Int]? {
        guard let a = arrayValue else { return nil }
        let r = a.compactMap { $0.intValue }
        return r.count == a.count ? r : nil
    }

    public func setting(_ key: String, _ value: CBOR?) -> CBOR {
        var m = mapValue ?? [:]
        m[.text(key)] = value
        return .map(m)
    }

    public var encoded: Data { CBOREncoder.encode(self) }
}

public enum CBOREncoder {
    public static func encode(_ value: CBOR) -> Data {
        var out: [UInt8] = []
        out.reserveCapacity(256)
        encode(value, into: &out)
        return Data(out)
    }

    public static func encodeBytes(_ value: CBOR) -> [UInt8] {
        var out: [UInt8] = []
        encode(value, into: &out)
        return out
    }

    static func head(_ major: UInt8, _ arg: UInt64, _ out: inout [UInt8]) {
        let m = major << 5
        if arg < 24 {
            out.append(m | UInt8(arg))
        } else if arg <= 0xFF {
            out.append(m | 24)
            out.append(UInt8(arg))
        } else if arg <= 0xFFFF {
            out.append(m | 25)
            out.append(UInt8(arg >> 8))
            out.append(UInt8(truncatingIfNeeded: arg))
        } else if arg <= 0xFFFF_FFFF {
            out.append(m | 26)
            for s in stride(from: 24, through: 0, by: -8) { out.append(UInt8(truncatingIfNeeded: arg >> UInt64(s))) }
        } else {
            out.append(m | 27)
            for s in stride(from: 56, through: 0, by: -8) { out.append(UInt8(truncatingIfNeeded: arg >> UInt64(s))) }
        }
    }

    public static func encode(_ value: CBOR, into out: inout [UInt8]) {
        switch value {
        case .unsigned(let u):
            head(0, u, &out)
        case .negative(let n):
            head(1, n, &out)
        case .bytes(let d):
            head(2, UInt64(d.count), &out)
            out.append(contentsOf: d)
        case .text(let s):
            let u = Array(s.utf8)
            head(3, UInt64(u.count), &out)
            out.append(contentsOf: u)
        case .array(let a):
            head(4, UInt64(a.count), &out)
            for x in a { encode(x, into: &out) }
        case .map(let m):
            var pairs: [([UInt8], CBOR)] = []
            pairs.reserveCapacity(m.count)
            for (k, v) in m { pairs.append((encodeBytes(k), v)) }
            pairs.sort { $0.0.lexicographicallyPrecedes($1.0) }
            head(5, UInt64(pairs.count), &out)
            for (k, v) in pairs {
                out.append(contentsOf: k)
                encode(v, into: &out)
            }
        case .tagged(let t, let v):
            head(6, t, &out)
            encode(v, into: &out)
        case .simple(let s):
            if s < 24 {
                out.append(0xE0 | s)
            } else {
                out.append(0xF8)
                out.append(s)
            }
        case .bool(let b):
            out.append(b ? 0xF5 : 0xF4)
        case .null:
            out.append(0xF6)
        case .undefined:
            out.append(0xF7)
        case .float(let d):
            encodeFloat(d, into: &out)
        }
    }

    static func encodeFloat(_ d: Double, into out: inout [UInt8]) {
        if d.isNaN {
            out.append(contentsOf: [0xF9, 0x7E, 0x00])
            return
        }
        if let h = halfBits(exactly: d) {
            out.append(0xF9)
            out.append(UInt8(h >> 8))
            out.append(UInt8(truncatingIfNeeded: h))
            return
        }
        let f = Float(d)
        if Double(f) == d {
            let b = f.bitPattern
            out.append(0xFA)
            for s in stride(from: 24, through: 0, by: -8) { out.append(UInt8(truncatingIfNeeded: b >> UInt32(s))) }
            return
        }
        let b = d.bitPattern
        out.append(0xFB)
        for s in stride(from: 56, through: 0, by: -8) { out.append(UInt8(truncatingIfNeeded: b >> UInt64(s))) }
    }

    static func halfBits(exactly d: Double) -> UInt16? {
        let f = Float(d)
        guard Double(f) == d else { return nil }
        let bits = f.bitPattern
        let sign = UInt16((bits >> 16) & 0x8000)
        let exp = Int((bits >> 23) & 0xFF)
        let mant = bits & 0x7F_FFFF
        if exp == 0xFF { return mant == 0 ? sign | 0x7C00 : nil }
        if exp == 0 { return mant == 0 ? sign : nil }
        let e = exp - 127
        if e > 15 { return nil }
        if e >= -14 {
            if mant & 0x1FFF != 0 { return nil }
            return sign | UInt16(e + 15) << 10 | UInt16(mant >> 13)
        }
        if e < -24 { return nil }
        let full = mant | 0x80_0000
        let shift = UInt32(-(e + 1))
        if full & ((1 << shift) - 1) != 0 { return nil }
        return sign | UInt16(full >> shift)
    }
}

public enum CBORDecoder {
    static let maxDepth = 512

    public static func decode(_ data: Data) throws -> CBOR {
        try data.withUnsafeBytes { try decode($0) }
    }

    public static func decode(_ buffer: UnsafeRawBufferPointer) throws -> CBOR {
        var r = ByteReader(buffer)
        let v = try item(&r, depth: 0)
        if r.remaining != 0 { throw VXFormatError.cbor("\(r.remaining) trailing bytes") }
        return v
    }

    static func be(_ r: inout ByteReader, _ n: Int) throws -> UInt64 {
        let s = try r.slice(n, "CBOR argument")
        var v: UInt64 = 0
        for b in s { v = v << 8 | UInt64(b) }
        return v
    }

    static func argument(_ r: inout ByteReader, _ info: UInt8) throws -> UInt64? {
        switch info {
        case 0..<24: return UInt64(info)
        case 24: return try be(&r, 1)
        case 25: return try be(&r, 2)
        case 26: return try be(&r, 4)
        case 27: return try be(&r, 8)
        case 31: return nil
        default: throw VXFormatError.cbor("reserved additional info \(info)")
        }
    }

    static func length(_ v: UInt64, _ r: ByteReader) throws -> Int {
        guard v <= UInt64(r.remaining) else { throw VXFormatError.cbor("length \(v) exceeds data") }
        return Int(v)
    }

    static func isBreak(_ r: ByteReader) -> Bool {
        r.remaining > 0 && r.base[r.offset] == 0xFF
    }

    static func item(_ r: inout ByteReader, depth: Int) throws -> CBOR {
        if depth > maxDepth { throw VXFormatError.cbor("nesting too deep") }
        let ib = try r.u8("CBOR head")
        let major = ib >> 5
        let info = ib & 0x1F
        switch major {
        case 0:
            guard let a = try argument(&r, info) else { throw VXFormatError.cbor("indefinite integer") }
            return .unsigned(a)
        case 1:
            guard let a = try argument(&r, info) else { throw VXFormatError.cbor("indefinite integer") }
            return .negative(a)
        case 2, 3:
            var bytes = Data()
            if let a = try argument(&r, info) {
                let n = try length(a, r)
                bytes = Data(try r.slice(n, "CBOR string"))
            } else {
                while !isBreak(r) {
                    let part = try item(&r, depth: depth + 1)
                    switch (major, part) {
                    case (2, .bytes(let d)): bytes.append(d)
                    case (3, .text(let s)): bytes.append(Data(s.utf8))
                    default: throw VXFormatError.cbor("bad indefinite string chunk")
                    }
                }
                _ = try r.u8()
            }
            if major == 2 { return .bytes(bytes) }
            guard let s = String(data: bytes, encoding: .utf8) else { throw VXFormatError.cbor("invalid UTF-8") }
            return .text(s)
        case 4:
            var a: [CBOR] = []
            if let n = try argument(&r, info) {
                let count = try length(n, r)
                a.reserveCapacity(count)
                for _ in 0..<count { a.append(try item(&r, depth: depth + 1)) }
            } else {
                while !isBreak(r) { a.append(try item(&r, depth: depth + 1)) }
                _ = try r.u8()
            }
            return .array(a)
        case 5:
            var m: [CBOR: CBOR] = [:]
            func pair() throws {
                let k = try item(&r, depth: depth + 1)
                let v = try item(&r, depth: depth + 1)
                if m.updateValue(v, forKey: k) != nil { throw VXFormatError.cbor("duplicate map key") }
            }
            if let n = try argument(&r, info) {
                let count = try length(n, r)
                m.reserveCapacity(count)
                for _ in 0..<count { try pair() }
            } else {
                while !isBreak(r) { try pair() }
                _ = try r.u8()
            }
            return .map(m)
        case 6:
            guard let t = try argument(&r, info) else { throw VXFormatError.cbor("indefinite tag") }
            return .tagged(t, try item(&r, depth: depth + 1))
        default:
            switch info {
            case 20: return .bool(false)
            case 21: return .bool(true)
            case 22: return .null
            case 23: return .undefined
            case 24: return .simple(UInt8(try be(&r, 1)))
            case 25: return .float(halfToDouble(UInt16(try be(&r, 2))))
            case 26: return .float(Double(Float(bitPattern: UInt32(try be(&r, 4)))))
            case 27: return .float(Double(bitPattern: try be(&r, 8)))
            case 31: throw VXFormatError.cbor("unexpected break")
            case 0..<20: return .simple(info)
            default: throw VXFormatError.cbor("reserved simple value \(info)")
            }
        }
    }

    static func halfToDouble(_ h: UInt16) -> Double {
        let sign: Double = (h & 0x8000) != 0 ? -1 : 1
        let exp = Int((h >> 10) & 0x1F)
        let mant = Double(h & 0x3FF)
        if exp == 0 { return sign * scalbn(mant, -24) }
        if exp == 31 { return mant == 0 ? sign * .infinity : .nan }
        return sign * scalbn(1 + mant / 1024, exp - 15)
    }
}

extension CBOR {
    public func diagnostic(maxItems: Int = 8, depth: Int = 0, maxDepth: Int = 6) -> String {
        if depth > maxDepth { return "…" }
        switch self {
        case .unsigned(let u): return "\(u)"
        case .negative(let n): return n == UInt64.max ? "-18446744073709551616" : "-\(n + 1)"
        case .bytes(let d): return "h'\(d.count) bytes'"
        case .text(let s): return "\"\(s.count > 80 ? String(s.prefix(80)) + "…" : s)\""
        case .array(let a):
            let items = a.prefix(maxItems).map { $0.diagnostic(maxItems: maxItems, depth: depth + 1, maxDepth: maxDepth) }
            return "[" + items.joined(separator: ", ") + (a.count > maxItems ? ", … (\(a.count))" : "") + "]"
        case .map(let m):
            let keys = m.keys.sorted { CBOREncoder.encodeBytes($0).lexicographicallyPrecedes(CBOREncoder.encodeBytes($1)) }
            let items = keys.prefix(maxItems * 4).map { k in
                "\(k.diagnostic(maxItems: maxItems, depth: depth + 1, maxDepth: maxDepth)): \(m[k]!.diagnostic(maxItems: maxItems, depth: depth + 1, maxDepth: maxDepth))"
            }
            return "{" + items.joined(separator: ", ") + (m.count > maxItems * 4 ? ", … (\(m.count))" : "") + "}"
        case .tagged(let t, let v): return "\(t)(\(v.diagnostic(maxItems: maxItems, depth: depth + 1, maxDepth: maxDepth)))"
        case .simple(let s): return "simple(\(s))"
        case .bool(let b): return b ? "true" : "false"
        case .null: return "null"
        case .undefined: return "undefined"
        case .float(let d): return "\(d)"
        }
    }
}
