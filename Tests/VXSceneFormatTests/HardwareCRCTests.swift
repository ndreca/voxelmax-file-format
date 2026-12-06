import Foundation
import XCTest

@testable import VXSceneFormat

final class HardwareCRCTests: XCTestCase {
    func withTable<T>(_ body: () throws -> T) rethrows -> T {
        let was = CRC32C.usesHardware
        CRC32C.usesHardware = false
        defer { CRC32C.usesHardware = was }
        return try body()
    }

    func bytes(_ count: Int, seed: UInt64) -> [UInt8] {
        var x = seed &* 0x9E37_79B9_7F4A_7C15 | 1
        return (0..<count).map { _ in
            x ^= x << 13
            x ^= x >> 7
            x ^= x << 17
            return UInt8(truncatingIfNeeded: x)
        }
    }

    func testKnownVectorsOnBothPaths() {
        let vectors: [([UInt8], UInt32)] = [
            (Array("123456789".utf8), 0xE306_9283),
            ([UInt8](repeating: 0, count: 32), 0x8A91_36AA),
            ([UInt8](repeating: 0xFF, count: 32), 0x62A8_AB43),
            ((0..<32).map { UInt8($0) }, 0x46DD_794E),
            ((0..<32).map { UInt8(31 - $0) }, 0x113F_DB5C),
            (Array("a".utf8), 0xC1D0_4330)
        ]
        for (input, expected) in vectors {
            XCTAssertEqual(CRC32C.checksum(input), expected, "RED: the instruction path gives another CRC for \(input.count) bytes")
            XCTAssertEqual(withTable { CRC32C.checksum(input) }, expected, "the table gives another CRC for \(input.count) bytes")
        }
    }

    func testAnEmptyBufferReturnsTheSeed() {
        for seed: UInt32 in [0, 1, 0xE306_9283, .max] {
            XCTAssertEqual(CRC32C.checksum([UInt8](), seed: seed), seed)
            XCTAssertEqual(withTable { CRC32C.checksum([UInt8](), seed: seed) }, seed)
            XCTAssertEqual(CRC32C.checksum(Data(), seed: seed), seed)
        }
    }

    func testTheInstructionGivesTheTablesCRCForEveryLengthOffsetAndSeed() {
        let data = bytes(4096 + 64, seed: 7)
        let lengths = Array(0...130) + [255, 256, 257, 511, 1000, 4095, 4096]
        data.withUnsafeBytes { all in
            for offset in 0..<8 {
                for length in lengths where offset + length <= all.count {
                    let slice = UnsafeRawBufferPointer(rebasing: all[offset..<(offset + length)])
                    for seed: UInt32 in [0, 0xFFFF_FFFF, 0x1234_5678] {
                        let fast = CRC32C.checksum(slice, seed: seed)
                        let table = withTable { CRC32C.checksum(slice, seed: seed) }
                        XCTAssertEqual(fast, table, "RED: offset \(offset), length \(length), seed \(seed)")
                    }
                }
            }
        }
        let big = bytes((1 << 20) + 3, seed: 11)
        XCTAssertEqual(CRC32C.checksum(big), withTable { CRC32C.checksum(big) }, "RED: 1 MiB + 3")
    }

    func testAChecksumChainsThroughItsSeed() {
        let a = bytes(1001, seed: 3), b = bytes(77, seed: 5)
        let whole = withTable { CRC32C.checksum(a + b) }
        XCTAssertEqual(CRC32C.checksum(b, seed: CRC32C.checksum(a)), whole, "RED: a chained instruction CRC differs")
        XCTAssertEqual(withTable { CRC32C.checksum(b, seed: CRC32C.checksum(a)) }, whole)
        XCTAssertEqual(CRC32C.checksum(b, seed: withTable { CRC32C.checksum(a) }), whole, "RED: the two paths do not chain into each other")
    }

}
