import Compression
import Foundation
import VXSceneBytes

public enum CodecID: UInt8, Sendable, CaseIterable, CustomStringConvertible {
    case none = 0
    case lz4 = 1
    case lzfse = 2
    case zstd = 3

    public var description: String {
        switch self {
        case .none: return "none"
        case .lz4: return "lz4"
        case .lzfse: return "lzfse"
        case .zstd: return "zstd"
        }
    }

    public init?(name: String) {
        guard let c = CodecID.allCases.first(where: { $0.description == name }) else { return nil }
        self = c
    }

    var algorithm: compression_algorithm? {
        switch self {
        case .none, .zstd: return nil
        case .lz4: return COMPRESSION_LZ4_RAW
        case .lzfse: return COMPRESSION_LZFSE
        }
    }
}

final class RecordCompressor {
    private let scratch: UnsafeMutableRawPointer
    private let destination: UnsafeMutablePointer<UInt8>
    private let capacity: Int
    private let streamLZFSE: Bool

    init(maxInput: Int, streamLZFSE: Bool) {
        self.streamLZFSE = streamLZFSE
        capacity = maxInput
        destination = .allocate(capacity: capacity)
        let size = max(compression_encode_scratch_buffer_size(COMPRESSION_LZ4_RAW),
                       streamLZFSE ? 0 : compression_encode_scratch_buffer_size(COMPRESSION_LZFSE))
        scratch = .allocate(byteCount: max(1, size), alignment: 16)
    }

    deinit {
        destination.deallocate()
        scratch.deallocate()
    }

    func withSealed(_ record: VXCRecord, _ body: (VXCRecord) throws -> Void) rethrows {
        guard record.stored == nil, let algorithm = record.codec.algorithm, !record.payload.isEmpty,
              record.payload.count <= capacity else { return try body(record.sealed()) }
        try record.payload.withUnsafeBytes { raw in
            let input = raw.bindMemory(to: UInt8.self).baseAddress!
            let count: Int
            if record.codec == .lzfse && streamLZFSE {
                var stream = compression_stream(dst_ptr: destination, dst_size: 0, src_ptr: input, src_size: 0, state: nil)
                guard compression_stream_init(&stream, COMPRESSION_STREAM_ENCODE, algorithm) == COMPRESSION_STATUS_OK else {
                    return try body(record.sealed())
                }
                defer { compression_stream_destroy(&stream) }
                stream.src_ptr = input
                stream.src_size = raw.count
                stream.dst_ptr = destination
                stream.dst_size = capacity
                let status = compression_stream_process(&stream, Int32(COMPRESSION_STREAM_FINALIZE.rawValue))
                count = status == COMPRESSION_STATUS_END ? capacity - stream.dst_size : 0
            } else {
                count = compression_encode_buffer(destination, capacity, input, raw.count, scratch, algorithm)
            }
            guard count > 0, count < raw.count else { return try body(VXCRecord(record.type, critical: record.critical, payload: record.payload)) }
            let view = Data(bytesNoCopy: destination, count: count, deallocator: .none)
            let stored = StoredPayload(bytes: view, rawLength: raw.count, crc: CRC32C.checksum(view))
            try withExtendedLifetime(self) {
                try body(VXCRecord(record.type, critical: record.critical, codec: record.codec, stored: stored))
            }
        }
    }
}

public enum Codec {
    public static func compress(_ src: UnsafeRawBufferPointer, codec: CodecID) -> Data? {
        guard let algorithm = codec.algorithm, let base = src.baseAddress, src.count > 0 else { return nil }
        let capacity = src.count + 1024
        let dst = UnsafeMutablePointer<UInt8>.allocate(capacity: capacity)
        defer { dst.deallocate() }
        let scratchSize = compression_encode_scratch_buffer_size(algorithm)
        let scratch = UnsafeMutableRawPointer.allocate(byteCount: max(scratchSize, 1), alignment: 16)
        defer { scratch.deallocate() }
        let n = compression_encode_buffer(dst, capacity, base.assumingMemoryBound(to: UInt8.self), src.count, scratch, algorithm)
        guard n > 0 else { return nil }
        return Data(bytes: dst, count: n)
    }

    public static func compress(_ data: Data, codec: CodecID) -> Data? {
        data.withUnsafeBytes { compress($0, codec: codec) }
    }

    public static let maxDecodedRecordBytes = 1 << 30

    public static func decompress(_ src: UnsafeRawBufferPointer, rawCount: Int, codec: CodecID) throws -> Data {
        guard rawCount >= 0, rawCount <= maxDecodedRecordBytes else {
            throw VXFormatError.codec("declared raw length \(rawCount) exceeds \(maxDecodedRecordBytes) bytes")
        }
        if codec == .none {
            guard src.count == rawCount else { throw VXFormatError.codec("stored length \(src.count) != raw length \(rawCount)") }
            return Data(src)
        }
        guard let algorithm = codec.algorithm else { throw VXFormatError.unsupported("codec \(codec)") }
        if rawCount == 0 { return Data() }
        if codec == .lzfse {
            let out = try lzfse(src, limit: rawCount, reserve: rawCount + Int(VX_LZFSE_SLACK)).data
            guard out.count == rawCount else { throw VXFormatError.codec("lzfse decoded \(out.count) bytes, expected \(rawCount)") }
            return out
        }
        guard let base = src.baseAddress else { throw VXFormatError.codec("empty input") }
        var out = Data(count: rawCount + 64)
        let scratchSize = compression_decode_scratch_buffer_size(algorithm)
        let scratch = UnsafeMutableRawPointer.allocate(byteCount: max(scratchSize, 1), alignment: 16)
        defer { scratch.deallocate() }
        let n = out.withUnsafeMutableBytes { dst in
            compression_decode_buffer(
                dst.baseAddress!.assumingMemoryBound(to: UInt8.self), rawCount + 64,
                base.assumingMemoryBound(to: UInt8.self), src.count, scratch, algorithm)
        }
        guard n == rawCount else { throw VXFormatError.codec("\(codec) decoded \(n) bytes, expected \(rawCount)") }
        out.count = rawCount
        return out
    }

    public static func decompress(_ data: Data, rawCount: Int, codec: CodecID) throws -> Data {
        try data.withUnsafeBytes { try decompress($0, rawCount: rawCount, codec: codec) }
    }

    static func compressMetadata(_ data: Data, allocation: inout UnsafeMutableRawPointer, capacity: inout Int) throws -> Int {
        try data.withUnsafeBytes { raw in
            let source = raw.bindMemory(to: UInt8.self).baseAddress!
            var stream = compression_stream(dst_ptr: allocation.assumingMemoryBound(to: UInt8.self), dst_size: 0, src_ptr: source, src_size: 0, state: nil)
            guard compression_stream_init(&stream, COMPRESSION_STREAM_ENCODE, COMPRESSION_LZFSE) == COMPRESSION_STATUS_OK else {
                throw VXFormatError.codec("metadata stream initialization")
            }
            defer { compression_stream_destroy(&stream) }
            stream.src_ptr = source
            stream.src_size = raw.count
            var used = 0
            let limit = data.count + 1024
            while true {
                if used == capacity {
                    guard capacity < limit else { return 0 }
                    capacity = min(2 * capacity, limit)
                    guard let larger = realloc(allocation, capacity + 9) else { throw VXFormatError.codec("metadata allocation") }
                    allocation = larger
                }
                let window = min(1 << 20, capacity - used)
                stream.dst_ptr = allocation.assumingMemoryBound(to: UInt8.self) + 5 + used
                stream.dst_size = window
                let status = compression_stream_process(&stream, Int32(COMPRESSION_STREAM_FINALIZE.rawValue))
                used += window - stream.dst_size
                if status == COMPRESSION_STATUS_END { return used }
                guard status == COMPRESSION_STATUS_OK, stream.dst_size == 0 else { throw VXFormatError.codec("metadata LZFSE encode") }
            }
        }
    }

    static func lzfse(_ src: UnsafeRawBufferPointer, limit: Int, reserve: Int = 0) throws -> (data: Data, end: Int) {
        var buffer = reserve > 0 ? malloc(reserve)?.assumingMemoryBound(to: UInt8.self) : nil
        var capacity = buffer == nil ? 0 : reserve
        var produced = 0, end = 0
        let error = vx_lzfse_decode(src.baseAddress?.assumingMemoryBound(to: UInt8.self), src.count, limit, &buffer, &capacity, &produced, &end)
        guard error == nil, let buffer else {
            free(buffer)
            if let error { throw VXFormatError.codec(String(cString: error)) }
            return (Data(), end)
        }
        return (Data(bytesNoCopy: buffer, count: produced, deallocator: .free), end)
    }

    static func inflateMetadata(_ bytes: UnsafeRawBufferPointer) throws -> Data {
        guard bytes.count >= 8 else { throw VXFormatError.codec("short metadata stream") }
        let (data, end) = try lzfse(bytes, limit: maxDecodedRecordBytes)
        guard end == bytes.count else { throw VXFormatError.codec("metadata stream length") }
        return data
    }

    public static func streamDecode(_ data: Data, algorithm: compression_algorithm = COMPRESSION_LZFSE) -> Data? {
        if algorithm == COMPRESSION_LZFSE { return data.withUnsafeBytes { try? lzfse($0, limit: maxDecodedRecordBytes).data } }
        return streamProcess(data, operation: COMPRESSION_STREAM_DECODE, algorithm: algorithm)
    }

    public static func streamEncode(_ data: Data, algorithm: compression_algorithm = COMPRESSION_LZFSE) -> Data? {
        streamProcess(data, operation: COMPRESSION_STREAM_ENCODE, algorithm: algorithm)
    }

    static func streamProcess(_ data: Data, operation: compression_stream_operation, algorithm: compression_algorithm) -> Data? {
        var out = Data()
        let bufSize = 1 << 20
        var stream = compression_stream(
            dst_ptr: UnsafeMutablePointer<UInt8>(bitPattern: 1)!, dst_size: 0,
            src_ptr: UnsafePointer<UInt8>(bitPattern: 1)!, src_size: 0, state: nil)
        guard compression_stream_init(&stream, operation, algorithm) == COMPRESSION_STATUS_OK else { return nil }
        defer { compression_stream_destroy(&stream) }
        let dst = UnsafeMutablePointer<UInt8>.allocate(capacity: bufSize)
        defer { dst.deallocate() }
        return data.withUnsafeBytes { (src: UnsafeRawBufferPointer) -> Data? in
            stream.src_ptr = src.baseAddress?.assumingMemoryBound(to: UInt8.self) ?? UnsafePointer<UInt8>(bitPattern: 1)!
            stream.src_size = data.count
            while true {
                stream.dst_ptr = dst
                stream.dst_size = bufSize
                let st = compression_stream_process(&stream, Int32(COMPRESSION_STREAM_FINALIZE.rawValue))
                out.append(dst, count: bufSize - stream.dst_size)
                if st == COMPRESSION_STATUS_END { return out }
                if st != COMPRESSION_STATUS_OK { return nil }
            }
        }
    }
}
