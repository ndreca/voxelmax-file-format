import Foundation

extension PlistValue {
    public func decoder(userInfo: [CodingUserInfoKey: any Sendable] = [:]) -> any Decoder {
        ObjectMetadataDecoder(value: self, codingPath: [], userInfo: userInfo)
    }

    public var foundationValue: Any {
        switch self {
        case let .int(value): return value
        case let .uint(value): return value
        case let .float(value): return value
        case let .double(value): return value
        case let .bool(value): return value
        case let .string(value): return value
        case let .data(value): return value
        case let .date(value): return value
        case let .array(values): return values.map(\.foundationValue)
        case let .dict(pairs):
            return Dictionary(pairs.map { ($0.0, $0.1.foundationValue) }, uniquingKeysWith: { _, last in last })
        }
    }
}

private struct ObjectMetadataDecoder: Decoder, SingleValueDecodingContainer {
    let value: PlistValue
    let codingPath: [any CodingKey]
    let userInfo: [CodingUserInfoKey: Any]

    func container<Key: CodingKey>(keyedBy type: Key.Type) throws -> KeyedDecodingContainer<Key> {
        guard case let .dict(pairs) = value else { throw mismatch([String: PlistValue].self) }
        return KeyedDecodingContainer(ObjectMetadataKeyed<Key>(
            decoder: self,
            values: Dictionary(pairs, uniquingKeysWith: { _, last in last })
        ))
    }

    func unkeyedContainer() throws -> any UnkeyedDecodingContainer {
        guard case let .array(values) = value else { throw mismatch([PlistValue].self) }
        return ObjectMetadataUnkeyed(decoder: self, values: values)
    }

    func singleValueContainer() throws -> any SingleValueDecodingContainer { self }

    func child(_ value: PlistValue, at key: any CodingKey) -> Self {
        Self(value: value, codingPath: codingPath + [key], userInfo: userInfo)
    }

    func mismatch(_ type: Any.Type) -> DecodingError {
        .typeMismatch(type, .init(codingPath: codingPath, debugDescription: "Unexpected object metadata value"))
    }

    func decodeNil() -> Bool {
        if case .string("$null") = value { return true }
        return false
    }

    func decode(_ type: Bool.Type) throws -> Bool {
        guard case let .bool(result) = value else { throw mismatch(type) }
        return result
    }

    func decode(_ type: String.Type) throws -> String {
        guard case let .string(result) = value else { throw mismatch(type) }
        return result
    }

    func decode(_ type: Double.Type) throws -> Double {
        switch value {
        case let .int(number): return Double(number)
        case let .uint(number): return Double(number)
        case let .float(number): return Double(number)
        case let .double(number): return number
        default: throw mismatch(type)
        }
    }

    func decode(_ type: Float.Type) throws -> Float { Float(try decode(Double.self)) }

    private func integer<T: FixedWidthInteger>(_ type: T.Type) throws -> T {
        let result: T?
        switch value {
        case let .int(number): result = T(exactly: number)
        case let .uint(number): result = T(exactly: number)
        default: result = nil
        }
        guard let result else { throw mismatch(type) }
        return result
    }

    func decode(_ type: Int.Type) throws -> Int { try integer(type) }
    func decode(_ type: Int8.Type) throws -> Int8 { try integer(type) }
    func decode(_ type: Int16.Type) throws -> Int16 { try integer(type) }
    func decode(_ type: Int32.Type) throws -> Int32 { try integer(type) }
    func decode(_ type: Int64.Type) throws -> Int64 { try integer(type) }
    func decode(_ type: UInt.Type) throws -> UInt { try integer(type) }
    func decode(_ type: UInt8.Type) throws -> UInt8 { try integer(type) }
    func decode(_ type: UInt16.Type) throws -> UInt16 { try integer(type) }
    func decode(_ type: UInt32.Type) throws -> UInt32 { try integer(type) }
    func decode(_ type: UInt64.Type) throws -> UInt64 { try integer(type) }

    func decode<T: Decodable>(_ type: T.Type) throws -> T {
        if type == Data.self {
            guard case let .data(data) = value, let result = data as? T else { throw mismatch(type) }
            return result
        }
        if type == Date.self {
            guard case let .date(date) = value, let result = date as? T else { throw mismatch(type) }
            return result
        }
        return try T(from: self)
    }
}

private struct ObjectMetadataKeyed<Key: CodingKey>: KeyedDecodingContainerProtocol {
    let decoder: ObjectMetadataDecoder
    let values: [String: PlistValue]

    var codingPath: [any CodingKey] { decoder.codingPath }
    var allKeys: [Key] { values.keys.compactMap { Key(stringValue: $0) } }

    func contains(_ key: Key) -> Bool { values[key.stringValue] != nil }

    private func child(_ key: any CodingKey) throws -> ObjectMetadataDecoder {
        guard let value = values[key.stringValue] else {
            throw DecodingError.keyNotFound(key, .init(codingPath: codingPath, debugDescription: "Missing object metadata"))
        }
        return decoder.child(value, at: key)
    }

    func decodeNil(forKey key: Key) throws -> Bool { try child(key).decodeNil() }

    func decode<T: Decodable>(_ type: T.Type, forKey key: Key) throws -> T { try child(key).decode(type) }

    func nestedContainer<NestedKey: CodingKey>(keyedBy type: NestedKey.Type, forKey key: Key) throws -> KeyedDecodingContainer<NestedKey> {
        try child(key).container(keyedBy: type)
    }

    func nestedUnkeyedContainer(forKey key: Key) throws -> any UnkeyedDecodingContainer {
        try child(key).unkeyedContainer()
    }

    func superDecoder() throws -> any Decoder { try child(DynamicKey("super")) }
    func superDecoder(forKey key: Key) throws -> any Decoder { try child(key) }
}

private struct ObjectMetadataUnkeyed: UnkeyedDecodingContainer {
    struct Index: CodingKey {
        let intValue: Int?
        var stringValue: String { "Index \(intValue ?? 0)" }

        init(intValue: Int) { self.intValue = intValue }
        init?(stringValue: String) { return nil }
    }

    let decoder: ObjectMetadataDecoder
    let values: [PlistValue]
    var currentIndex = 0

    var codingPath: [any CodingKey] { decoder.codingPath }
    var count: Int? { values.count }
    var isAtEnd: Bool { currentIndex >= values.count }

    private func child() throws -> ObjectMetadataDecoder {
        guard !isAtEnd else {
            throw DecodingError.valueNotFound(PlistValue.self, .init(codingPath: codingPath, debugDescription: "End of object metadata array"))
        }
        return decoder.child(values[currentIndex], at: Index(intValue: currentIndex))
    }

    mutating func decodeNil() throws -> Bool {
        guard try child().decodeNil() else { return false }
        currentIndex += 1
        return true
    }

    mutating func decode<T: Decodable>(_ type: T.Type) throws -> T {
        let result = try child().decode(type)
        currentIndex += 1
        return result
    }

    mutating func nestedContainer<Key: CodingKey>(keyedBy type: Key.Type) throws -> KeyedDecodingContainer<Key> {
        let result = try child().container(keyedBy: type)
        currentIndex += 1
        return result
    }

    mutating func nestedUnkeyedContainer() throws -> any UnkeyedDecodingContainer {
        let result = try child().unkeyedContainer()
        currentIndex += 1
        return result
    }

    mutating func superDecoder() throws -> any Decoder {
        let result = try child()
        currentIndex += 1
        return result
    }
}
