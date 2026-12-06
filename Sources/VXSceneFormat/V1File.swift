import Foundation

enum V1File {
    static let plistMagic = Data("bplist00".utf8)

    static func plist(_ data: Data) throws -> Data {
        if data.starts(with: plistMagic) { return data }
        guard let bytes = Codec.streamDecode(data), bytes.starts(with: plistMagic) else { throw VXFormatError.malformed("expected binary plist") }
        return bytes
    }

    static func lzfse(_ data: Data) throws -> Data {
        guard let bytes = Codec.streamEncode(data) else { throw VXFormatError.codec("LZFSE encode failed") }
        return bytes
    }
}
