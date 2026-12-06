import Foundation

public struct SnapshotRegion: Equatable, Sendable {
    public var min: SIMD3<Int>
    public var max: SIMD3<Int>
    public var flat: Bool

    public init(min: SIMD3<Int>, max: SIMD3<Int>, flat: Bool) {
        self.min = min
        self.max = max
        self.flat = flat
    }
}

public struct SnapshotStats: Equatable, Sendable {
    public var count: Int
    public var selectedCount: Int
    public var min: SIMD4<Int>
    public var max: SIMD4<Int>
    public var extentMin: SIMD4<Int>
    public var extentMax: SIMD4<Int>
    public var selectedMin: SIMD4<Int>
    public var selectedMax: SIMD4<Int>
    public var extentOrder: Int
    public var extentRegion: SnapshotRegion?
    public var positionSum: SIMD3<Int64>?
    public var extentCount: Int?
    public var selectedPositionSum: SIMD3<Int64>?

    public init(count: Int, selectedCount: Int, min: SIMD4<Int>, max: SIMD4<Int>, extentMin: SIMD4<Int>, extentMax: SIMD4<Int>,
                selectedMin: SIMD4<Int>, selectedMax: SIMD4<Int>, extentOrder: Int, extentRegion: SnapshotRegion?,
                positionSum: SIMD3<Int64>?, extentCount: Int?, selectedPositionSum: SIMD3<Int64>?) {
        self.count = count
        self.selectedCount = selectedCount
        self.min = min
        self.max = max
        self.extentMin = extentMin
        self.extentMax = extentMax
        self.selectedMin = selectedMin
        self.selectedMax = selectedMax
        self.extentOrder = extentOrder
        self.extentRegion = extentRegion
        self.positionSum = positionSum
        self.extentCount = extentCount
        self.selectedPositionSum = selectedPositionSum
    }
}

extension SnapshotStats {
    private static func split(_ w: Int) -> SIMD4<Int> { SIMD4(w & 4681, w & 9362, w & 18724, w) }

    func append(to out: inout ByteWriter) {
        var flags: UInt16 = 0
        if extentMin != min { flags |= 1 }
        if extentMax != max { flags |= 2 }
        if extentRegion != nil { flags |= 4 }
        if positionSum != nil { flags |= 8 }
        if extentCount != nil { flags |= 16 }
        if selectedPositionSum != nil { flags |= 32 }
        if extentRegion?.flat == true { flags |= 64 }
        var vectors = [min, max, selectedMin, selectedMax]
        if extentMin != min { vectors.append(extentMin) }
        if extentMax != max { vectors.append(extentMax) }
        for (i, v) in vectors.enumerated() where v != Self.split(v.w) { flags |= UInt16(1 << (8 + i)) }
        out.u16(flags)
        out.signed(Int64(count))
        out.signed(Int64(selectedCount))
        out.signed(Int64(extentOrder))
        for (i, v) in vectors.enumerated() {
            out.signed(Int64(v.w))
            if flags & UInt16(1 << (8 + i)) != 0 {
                out.signed(Int64(v.x))
                out.signed(Int64(v.y))
                out.signed(Int64(v.z))
            }
        }
        if let region = extentRegion {
            for axis in 0..<3 { out.signed(Int64(region.min[axis])); out.signed(Int64(region.max[axis])) }
        }
        if let p = positionSum { out.signed(p.x); out.signed(p.y); out.signed(p.z) }
        if let extentCount { out.signed(Int64(extentCount)) }
        if let p = selectedPositionSum { out.signed(p.x); out.signed(p.y); out.signed(p.z) }
    }

    init(reading input: inout ByteReader) throws {
        let flags = try input.u16()
        let n = 4 + (flags & 1 != 0 ? 1 : 0) + (flags & 2 != 0 ? 1 : 0)
        guard flags & 128 == 0, flags >> (8+n) == 0, flags & 64 == 0 || flags & 4 != 0 else {
            throw VXFormatError.malformed("snapshot statistics flags")
        }
        count = try Int(input.signed())
        selectedCount = try Int(input.signed())
        extentOrder = try Int(input.signed())
        func vector(_ ordinal: Int, _ r: inout ByteReader) throws -> SIMD4<Int> {
            let w = try Int(r.signed())
            if flags & UInt16(1 << (8 + ordinal)) == 0 { return Self.split(w) }
            return try SIMD4(Int(r.signed()), Int(r.signed()), Int(r.signed()), w)
        }
        min = try vector(0, &input)
        max = try vector(1, &input)
        selectedMin = try vector(2, &input)
        selectedMax = try vector(3, &input)
        extentMin = flags & 1 != 0 ? try vector(4, &input) : min
        extentMax = flags & 2 != 0 ? try vector(n - 1, &input) : max
        if flags & 4 != 0 {
            var low = SIMD3<Int>.zero, high = SIMD3<Int>.zero
            for axis in 0..<3 {
                low[axis] = try Int(input.signed())
                high[axis] = try Int(input.signed())
            }
            extentRegion = SnapshotRegion(min: low, max: high, flat: flags & 64 != 0)
        }
        if flags & 8 != 0 { positionSum = try SIMD3(input.signed(), input.signed(), input.signed()) }
        if flags & 16 != 0 { extentCount = try Int(input.signed()) }
        if flags & 32 != 0 { selectedPositionSum = try SIMD3(input.signed(), input.signed(), input.signed()) }
    }
}

private extension ByteWriter {
    mutating func signed(_ v: Int64) {
        var u = UInt64(bitPattern: (v &<< 1) ^ (v >> 63))
        while u >= 128 {
            u8(UInt8(truncatingIfNeeded: u) | 128)
            u >>= 7
        }
        u8(UInt8(u))
    }
}

private extension ByteReader {
    mutating func signed() throws -> Int64 {
        var u: UInt64 = 0
        for shift in stride(from: 0, through: 63, by: 7) {
            let b = try u8()
            guard shift < 63 || b <= 1 else { throw VXFormatError.malformed("snapshot statistic overflow") }
            u |= UInt64(b & 127) << shift
            if b < 128 { return Int64(bitPattern: u >> 1) ^ -Int64(u & 1) }
        }
        throw VXFormatError.malformed("unterminated snapshot statistic")
    }
}
