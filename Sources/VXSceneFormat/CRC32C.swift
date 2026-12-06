import Foundation
import VXSceneBytes

public enum CRC32C {
    nonisolated(unsafe) public static var usesHardware = true

    static let polynomial: UInt32 = 0x82F6_3B78

    static let table: [UInt32] = {
        var t = [UInt32](repeating: 0, count: 8 * 256)
        for i in 0..<256 {
            var c = UInt32(i)
            for _ in 0..<8 {
                c = (c & 1) != 0 ? (c >> 1) ^ polynomial : c >> 1
            }
            t[i] = c
        }
        for k in 1..<8 {
            for i in 0..<256 {
                let prev = t[(k - 1) * 256 + i]
                t[k * 256 + i] = (prev >> 8) ^ t[Int(prev & 0xFF)]
            }
        }
        return t
    }()

    public static func checksum(_ data: Data, seed: UInt32 = 0) -> UInt32 {
        data.withUnsafeBytes { checksum($0, seed: seed) }
    }

    public static func checksum(_ bytes: [UInt8], seed: UInt32 = 0) -> UInt32 {
        bytes.withUnsafeBytes { checksum($0, seed: seed) }
    }

    public static func checksum(_ buffer: UnsafeRawBufferPointer, seed: UInt32 = 0) -> UInt32 {
        var crc = ~seed
        guard let base = buffer.baseAddress, buffer.count > 0 else { return seed }
        #if arch(arm64)
        if usesHardware { return ~hardware(base, buffer.count, crc) }
        #endif
        var p = base
        var n = buffer.count
        table.withUnsafeBufferPointer { tb in
            let t = tb.baseAddress!
            while n >= 8 {
                let one = p.loadUnaligned(as: UInt32.self).littleEndian ^ crc
                let two = p.loadUnaligned(fromByteOffset: 4, as: UInt32.self).littleEndian
                crc = t[7 * 256 + Int(one & 0xFF)]
                    ^ t[6 * 256 + Int((one >> 8) & 0xFF)]
                    ^ t[5 * 256 + Int((one >> 16) & 0xFF)]
                    ^ t[4 * 256 + Int(one >> 24)]
                    ^ t[3 * 256 + Int(two & 0xFF)]
                    ^ t[2 * 256 + Int((two >> 8) & 0xFF)]
                    ^ t[1 * 256 + Int((two >> 16) & 0xFF)]
                    ^ t[Int(two >> 24)]
                p += 8
                n -= 8
            }
            while n > 0 {
                let b = p.load(as: UInt8.self)
                crc = t[Int((crc ^ UInt32(b)) & 0xFF)] ^ (crc >> 8)
                p += 1
                n -= 1
            }
        }
        return ~crc
    }

    #if arch(arm64)
    static func hardware(_ base: UnsafeRawPointer, _ count: Int, _ start: UInt32) -> UInt32 {
        vx_crc32c_hardware(base.assumingMemoryBound(to: UInt8.self), count, start)
    }
    #endif
}
