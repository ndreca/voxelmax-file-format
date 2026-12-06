import Foundation

struct DynamicKey: CodingKey {
    var stringValue: String
    var intValue: Int? { nil }
    init(_ s: String) { stringValue = s }
    init?(stringValue: String) { self.stringValue = stringValue }
    init?(intValue: Int) { nil }
}

public indirect enum PlistValue: Encodable, Equatable, Sendable {
    case int(Int64)
    case uint(UInt64)
    case float(Float)
    case double(Double)
    case bool(Bool)
    case string(String)
    case data(Data)
    case date(Date)
    case array([PlistValue])
    case dict([(String, PlistValue)])

    public static func == (a: PlistValue, b: PlistValue) -> Bool {
        switch (a, b) {
        case let (.int(x), .int(y)): return x == y
        case let (.uint(x), .uint(y)): return x == y
        case let (.float(x), .float(y)): return x.bitPattern == y.bitPattern
        case let (.double(x), .double(y)): return x.bitPattern == y.bitPattern
        case let (.bool(x), .bool(y)): return x == y
        case let (.string(x), .string(y)): return x == y
        case let (.data(x), .data(y)): return x == y
        case let (.date(x), .date(y)): return x == y
        case let (.array(x), .array(y)): return x == y
        case let (.dict(x), .dict(y)): return x.count == y.count && zip(x, y).allSatisfy { $0.0 == $1.0 && $0.1 == $1.1 }
        default: return false
        }
    }

    public func encode(to encoder: Encoder) throws {
        switch self {
        case .array(let a):
            var c = encoder.unkeyedContainer()
            for v in a { try c.encode(v) }
        case .dict(let pairs):
            var c = encoder.container(keyedBy: DynamicKey.self)
            for (k, v) in pairs { try c.encode(v, forKey: DynamicKey(k)) }
        default:
            var c = encoder.singleValueContainer()
            switch self {
            case .int(let v): try c.encode(v)
            case .uint(let v): try c.encode(v)
            case .float(let v): try c.encode(v)
            case .double(let v): try c.encode(v)
            case .bool(let v): try c.encode(v)
            case .string(let v): try c.encode(v)
            case .data(let v): try c.encode(v)
            case .date(let v): try c.encode(v)
            default: break
            }
        }
    }

    public subscript(key: String) -> PlistValue? {
        if case .dict(let p) = self { return p.first { $0.0 == key }?.1 }
        return nil
    }

    static func objectBytes(_ metadata: [String: Any], snapshots: [PlistValue]) throws -> Data {
        var fields = metadata
        fields["snapshots"] = PlistValue.array(snapshots)
        return try binary(ordered(fields))
    }

    private static func ordered(_ value: Any) throws -> PlistValue {
        switch value {
        case let v as PlistValue: return v
        case let n as NSNumber:
            if CFGetTypeID(n) == CFBooleanGetTypeID() { return .bool(n.boolValue) }
            if CFNumberIsFloatType(n) {
                return String(cString: n.objCType) == "f" ? .float(n.floatValue) : .double(n.doubleValue)
            }
            if n.compare(NSNumber(value: Int64.max)) == .orderedDescending { return .uint(n.uint64Value) }
            return .int(n.int64Value)
        case let string as String: return .string(string)
        case let data as Data: return .data(data)
        case let date as Date: return .date(date)
        case let items as [Any]: return .array(try items.map(ordered))
        case let fields as [String: Any]:
            return .dict(try fields.keys.sorted().map { key in (key, try ordered(fields[key]!)) })
        default: throw VXFormatError.malformed("unsupported property list value")
        }
    }

    public static func binary(_ v: PlistValue) throws -> Data {
        let e = PropertyListEncoder()
        e.outputFormat = .binary
        return try e.encode(v)
    }
}

public enum V1Values {
    public typealias FloatPolicy = (_ key: String?) -> Bool

    public static let appFloatKeys: Set<String> = [
        "aq", "o", "t_p", "t_r", "t_s", "t_po", "t_prp", "e_c", "e_mi", "e_ma", "e_cm", "ikb", "sic", "mc", "rc",
    ]

    public static let appFloats: FloatPolicy = { k in k.map { appFloatKeys.contains($0) } ?? false }

    static func isFloat32Exact(_ d: Double) -> Bool { d.isNaN || Double(Float(d)) == d }

    public static func plist(_ c: CBOR, key: String? = nil, floats: FloatPolicy = appFloats, order: [String: [String]] = [:]) -> PlistValue {
        switch c {
        case .unsigned(let u): return u <= UInt64(Int64.max) ? .int(Int64(u)) : .uint(u)
        case .negative(let n): return n <= UInt64(Int64.max) ? .int(-1 - Int64(n)) : .double(-1 - Double(n))
        case .bytes(let d): return .data(d)
        case .text(let s): return .string(s)
        case .bool(let b): return .bool(b)
        case .float(let d): return floats(key) && isFloat32Exact(d) ? .float(Float(d)) : .double(d)
        case .tagged(1, let v): return .date(Date(timeIntervalSince1970: v.doubleValue ?? 0))
        case .tagged(_, let v): return plist(v, key: key, floats: floats, order: order)
        case .array(let a): return .array(a.map { plist($0, key: key, floats: floats, order: order) })
        case .map(let m):
            var pairs: [(String, PlistValue)] = []
            for (k, v) in m {
                let name = k.stringValue ?? k.diagnostic()
                pairs.append((name, plist(v, key: name, floats: floats, order: order)))
            }
            let rank = key.flatMap { order[$0] }
            pairs.sort { a, b in
                let ia = rank?.firstIndex(of: a.0) ?? Int.max, ib = rank?.firstIndex(of: b.0) ?? Int.max
                return ia != ib ? ia < ib : a.0 < b.0
            }
            return .dict(pairs)
        case .null, .undefined: return .string("")
        case .simple(let s): return .int(Int64(s))
        }
    }

}

extension CBOR {
    public static func from(plist value: Any) -> CBOR {
        switch value {
        case let n as NSNumber:
            if CFGetTypeID(n) == CFBooleanGetTypeID() { return .bool(n.boolValue) }
            if n is NSDecimalNumber { return .float(n.doubleValue) }
            if CFNumberIsFloatType(n) { return .float(n.doubleValue) }
            let i = n.int64Value
            if i < 0 { return .negative(UInt64(-1 - i)) }
            return .unsigned(n.uint64Value)
        case let s as String:
            return .text(s)
        case let d as Data:
            return .bytes(d)
        case let d as Date:
            return .tagged(1, .float(d.timeIntervalSince1970))
        case let a as [Any]:
            return .array(a.map { from(plist: $0) })
        case let m as [String: Any]:
            var out: [CBOR: CBOR] = [:]
            for (k, v) in m { out[.text(k)] = from(plist: v) }
            return .map(out)
        case is NSNull:
            return .null
        default:
            return .text("\(value)")
        }
    }

}
