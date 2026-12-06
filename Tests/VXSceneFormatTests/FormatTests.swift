import Foundation
import XCTest

@testable import VXSceneFormat

final class FormatTests: XCTestCase {
    func hex(_ d: Data) -> String { d.map { String(format: "%02x", $0) }.joined() }

    func testCRC32CKnownVectors() {
        XCTAssertEqual(CRC32C.checksum(Data("123456789".utf8)), 0xE306_9283)
        XCTAssertEqual(CRC32C.checksum(Data(repeating: 0, count: 32)), 0x8A91_36AA)
        XCTAssertEqual(CRC32C.checksum(Data(repeating: 0xFF, count: 32)), 0x62A8_AB43)
        XCTAssertEqual(CRC32C.checksum(Data((0..<32).map { UInt8($0) })), 0x46DD_794E)
        let a = Data("hello ".utf8), b = Data("world".utf8)
        XCTAssertEqual(CRC32C.checksum(b, seed: CRC32C.checksum(a)), CRC32C.checksum(a + b))
    }

    func testCBORVectorsFromRFC8949() throws {
        let cases: [(CBOR, String)] = [
            (.unsigned(0), "00"), (.unsigned(23), "17"), (.unsigned(24), "1818"), (.unsigned(100), "1864"),
            (.unsigned(1000), "1903e8"), (.unsigned(1_000_000), "1a000f4240"), (.unsigned(1_000_000_000_000), "1b000000e8d4a51000"),
            (.negative(0), "20"), (.negative(9), "29"), (.negative(99), "3863"), (.negative(999), "3903e7"),
            (.float(0.0), "f90000"), (.float(-0.0), "f98000"), (.float(1.0), "f93c00"), (.float(1.1), "fb3ff199999999999a"),
            (.float(1.5), "f93e00"), (.float(65504.0), "f97bff"), (.float(100000.0), "fa47c35000"),
            (.float(3.4028234663852886e+38), "fa7f7fffff"), (.float(1.0e+300), "fb7e37e43c8800759c"),
            (.float(5.960464477539063e-8), "f90001"), (.float(0.00006103515625), "f90400"), (.float(-4.0), "f9c400"),
            (.float(-4.1), "fbc010666666666666"), (.float(.infinity), "f97c00"), (.float(-.infinity), "f9fc00"),
            (.bool(false), "f4"), (.bool(true), "f5"), (.null, "f6"), (.undefined, "f7"), (.simple(16), "f0"), (.simple(255), "f8ff"),
            (.bytes(Data()), "40"), (.bytes(Data([1, 2, 3, 4])), "4401020304"), (.text(""), "60"), (.text("a"), "6161"),
            (.text("IETF"), "6449455446"), (.text("\u{00fc}"), "62c3bc"), (.text("\u{6c34}"), "63e6b0b4"),
            (.array([]), "80"), (.ints([1, 2, 3]), "83010203"),
            (.array([.int(1), .ints([2, 3]), .ints([4, 5])]), "8301820203820405"),
            (.map([:]), "a0"), (.map([.int(1): .int(2), .int(3): .int(4)]), "a201020304"),
            (.object(["a": .int(1), "b": .ints([2, 3])]), "a26161016162820203"),
            (.tagged(1, .unsigned(1_363_896_240)), "c11a514b67b0"),
        ]
        for (v, h) in cases {
            XCTAssertEqual(hex(v.encoded), h, "encode \(v)")
            XCTAssertEqual(try CBORDecoder.decode(v.encoded), v, "decode \(h)")
        }
        XCTAssertTrue(try CBORDecoder.decode(Data([0xF9, 0x7E, 0x00])).doubleValue!.isNaN)
        XCTAssertEqual(try CBORDecoder.decode(Data([0x5F, 0x42, 0x01, 0x02, 0x43, 0x03, 0x04, 0x05, 0xFF])), .bytes(Data([1, 2, 3, 4, 5])))
        XCTAssertEqual(try CBORDecoder.decode(Data([0x9F, 0x01, 0x82, 0x02, 0x03, 0xFF])), .array([.int(1), .ints([2, 3])]))
        XCTAssertEqual(try CBORDecoder.decode(Data([0xBF, 0x61, 0x61, 0x01, 0xFF])), .object(["a": .int(1)]))
    }

    func testCBORDeterministicKeyOrderAndRejections() throws {
        let m = CBOR.map([.text("bb"): .int(1), .text("a"): .int(2), .int(10): .int(3), .int(-1): .int(4), .text("b"): .int(5)])
        XCTAssertEqual(hex(m.encoded), "a50a0320046161026162056262620" + "1")
        XCTAssertThrowsError(try CBORDecoder.decode(Data([0xA2, 0x61, 0x61, 0x01, 0x61, 0x61, 0x02])))
        XCTAssertThrowsError(try CBORDecoder.decode(Data([0x62, 0xC3, 0x28])))
        XCTAssertThrowsError(try CBORDecoder.decode(Data([0x01, 0x02])))
        XCTAssertThrowsError(try CBORDecoder.decode(Data([0x5A, 0xFF, 0xFF, 0xFF, 0xFF])))
        for f: Float in [0.1, 1e-7, 123.456, -0.333333, Float(bitPattern: 21409), 65505] {
            let back = try CBORDecoder.decode(CBOR.float(Double(f)).encoded)
            XCTAssertEqual(back.doubleValue.map(Float.init), f)
            XCTAssertLessThanOrEqual(CBOR.float(Double(f)).encoded.count, 5)
        }
    }

    func testCodecsRoundTrip() throws {
        var raw = Data(count: 50_000)
        for i in 0..<raw.count { raw[i] = UInt8((i / 7) % 13) }
        for c in [CodecID.lz4, .lzfse] {
            let packed = try XCTUnwrap(Codec.compress(raw, codec: c))
            XCTAssertLessThan(packed.count, raw.count)
            XCTAssertEqual(try Codec.decompress(packed, rawCount: raw.count, codec: c), raw)
            XCTAssertThrowsError(try Codec.decompress(packed, rawCount: raw.count + 1, codec: c))
        }
        XCTAssertThrowsError(try Codec.decompress(raw, rawCount: raw.count, codec: .zstd))
    }


    func testARecordDeclaringAnImplausibleDecodedSizeIsRefusedBeforeDecoding() throws {
        let payload = Data(repeating: 7, count: 4096)
        let compressed = try XCTUnwrap(Codec.compress(payload, codec: .lzfse))
        for declared in [(1 << 30) + 1, (1 << 40) - 1] {
            XCTAssertThrowsError(try Codec.decompress(compressed, rawCount: declared, codec: .lzfse)) { error in
                XCTAssertEqual(error as? VXFormatError, .codec("declared raw length \(declared) exceeds \(1 << 30) bytes"))
            }
            let record = VXCRecord("ZZZZ", critical: false, codec: .lzfse, stored: StoredPayload(bytes: compressed, rawLength: declared, crc: CRC32C.checksum(compressed)))
            let file = VXCFile(kind: "TEST", generation: 1, records: [record])
            XCTAssertThrowsError(try VXCFile.decode(file.encoded())) { error in
                XCTAssertEqual(error as? VXFormatError, .codec("declared raw length \(declared) exceeds \(1 << 30) bytes"))
            }
        }
        var large = Data(count: 20 << 20)
        large.withUnsafeMutableBytes { bytes in
            for i in stride(from: 0, to: bytes.count, by: 4096) { bytes[i] = UInt8(truncatingIfNeeded: i >> 12) }
        }
        let sealed = VXCRecord("ZZZZ", critical: false, codec: .lzfse, payload: large).sealed()
        XCTAssertNotNil(sealed.stored)
        let decoded = try VXCFile.decode(VXCFile(kind: "TEST", generation: 1, records: [sealed]).encoded())
        XCTAssertEqual(decoded.records.first?.payload, large)
    }

    func testVersionAndCriticalRules() throws {
        var f = VXCFile(kind: "TEST", generation: 3, records: [
            VXCRecord(FourCC("META"), critical: true, cbor: .object(["colors": .bytes(Data([1, 2, 3, 4]))])),
            VXCRecord("ZZZZ", critical: false, payload: Data("later".utf8)),
        ])
        let decoded = try VXCFile.decode(f.encoded(), known: [FourCC("META")])
        XCTAssertEqual(decoded.records, f.records)
        XCTAssertEqual(decoded.encoded(), f.encoded())
        f.records.append(VXCRecord("NEWC", critical: true, payload: Data([9])))
        XCTAssertThrowsError(try VXCFile.decode(f.encoded(), known: [FourCC("META")])) {
            XCTAssertEqual($0 as? VXFormatError, .unknownCriticalRecord("NEWC"))
        }
        var newer = VXCFile(kind: "TEST", generation: 1, records: [])
        newer.major = 3
        XCTAssertThrowsError(try VXCFile.decode(newer.encoded())) { XCTAssertEqual($0 as? VXFormatError, .newerMajorVersion(3)) }
        var minor = VXCFile(kind: "TEST", generation: 1, records: [VXCRecord(FourCC("META"), critical: true, cbor: .map([:]))])
        minor.minor = 7
        XCTAssertEqual(try VXCFile.decode(minor.encoded()).minor, 7)
    }

    func testRecordCompressionRoundTrip() throws {
        let big = CBOR.array((0..<2000).map { .object(["path": .text("objects/abc/v-0-0-\($0).1.vxc"), "size": .int($0)]) })
        let f = VXCFile(kind: "OBJC", generation: 1, records: [VXCRecord("FILE", critical: true, codec: .lzfse, cbor: big)])
        let data = f.encoded()
        XCTAssertLessThan(data.count, big.encoded.count / 3)
        let back = try VXCFile.decode(data)
        XCTAssertEqual(try back.records[0].cbor(), big)
        XCTAssertEqual(back.records[0].codec, .lzfse)
    }

    func testANegativeIntegerBeyondInt64BridgesWithoutTrapping() throws {
        let value = try CBORDecoder.decode(Data([0x3B, 0x80, 0, 0, 0, 0, 0, 0, 0]))
        XCTAssertEqual(value, .negative(1 << 63))
        XCTAssertEqual(V1Values.plist(value), .double(-1 - Double(UInt64(1) << 63)))
        XCTAssertEqual(V1Values.plist(.negative(UInt64(Int64.max))), .int(Int64.min))
        XCTAssertEqual(V1Values.plist(.negative(UInt64.max)), .double(-1 - Double(UInt64.max)))
    }

    func testAContainerWhoseHeaderClaimsMoreRecordsThanItHoldsIsRefused() throws {
        var bytes = [UInt8](VXCFile(kind: "TEST", generation: 1, records: [VXCRecord("ZZZZ", critical: false, payload: Data("x".utf8))]).encoded())
        for count: UInt32 in [2, 1 << 20, .max] {
            for i in 0..<4 { bytes[24 + i] = UInt8(truncatingIfNeeded: count >> (8 * UInt32(i))) }
            let crc = CRC32C.checksum(Data(bytes[0..<28]))
            for i in 0..<4 { bytes[28 + i] = UInt8(truncatingIfNeeded: crc >> (8 * UInt32(i))) }
            XCTAssertThrowsError(try VXCFile.decode(Data(bytes))) { error in
                XCTAssertEqual(error as? VXFormatError, .truncated("record count \(count) exceeds data"), "\(count)")
            }
        }
    }
}
