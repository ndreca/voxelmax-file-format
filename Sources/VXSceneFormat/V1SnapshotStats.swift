import Foundation

extension SnapshotStats {
    init(plist: [String: Any]) throws {
        func integer(_ value: Any?) throws -> Int {
            guard let n = value as? NSNumber, let v = Int(exactly: n) else { throw VXFormatError.malformed("snapshot statistic integer") }
            return v
        }
        func vector<T: SIMD>(_ value: Any?, _: T.Type) throws -> T where T.Scalar: FixedWidthInteger {
            guard let a = value as? [NSNumber], a.count == T.scalarCount else { throw VXFormatError.malformed("snapshot statistic vector") }
            var v = T(repeating: 0)
            for i in 0..<a.count {
                guard let number = try T.Scalar(exactly: integer(a[i])) else { throw VXFormatError.malformed("snapshot statistic component") }
                v[i] = number
            }
            return v
        }
        count = try integer(plist["count"])
        selectedCount = try integer(plist["scount"])
        min = try vector(plist["min"], SIMD4<Int>.self)
        max = try vector(plist["max"], SIMD4<Int>.self)
        selectedMin = try vector(plist["smin"], SIMD4<Int>.self)
        selectedMax = try vector(plist["smax"], SIMD4<Int>.self)
        extentMin = try plist["emin"].map { try vector($0, SIMD4<Int>.self) } ?? min
        extentMax = try plist["emax"].map { try vector($0, SIMD4<Int>.self) } ?? max
        guard let extent = plist["extent"] as? [String: Any] else { throw VXFormatError.malformed("snapshot extent") }
        extentOrder = try integer(extent["o"])
        if let value = extent["r"] {
            guard let region = value as? [String: Any], region["f"] == nil || region["f"] is Bool else { throw VXFormatError.malformed("snapshot region") }
            extentRegion = try SnapshotRegion(min: vector(region["min"], SIMD3<Int>.self), max: vector(region["max"], SIMD3<Int>.self), flat: region["f"] as? Bool ?? false)
        }
        positionSum = try plist["psum"].map { try vector($0, SIMD3<Int64>.self) }
        extentCount = try plist["ecnt"].map(integer)
        selectedPositionSum = try plist["spsum"].map { try vector($0, SIMD3<Int64>.self) }
    }

    var plist: [String: Any] {
        func values<T: SIMD>(_ v: T) -> [Int64] where T.Scalar: FixedWidthInteger { (0..<T.scalarCount).map { Int64(v[$0]) } }
        var extent: [String: Any] = ["o": extentOrder]
        if let region = extentRegion {
            var r: [String: Any] = ["min": values(region.min), "max": values(region.max)]
            if region.flat { r["f"] = true }
            extent["r"] = r
        }
        var result: [String: Any] = ["count": count, "scount": selectedCount, "min": values(min), "max": values(max),
                                    "smin": values(selectedMin), "smax": values(selectedMax), "extent": extent]
        if extentMin != min { result["emin"] = values(extentMin) }
        if extentMax != max { result["emax"] = values(extentMax) }
        result["psum"] = positionSum.map(values)
        result["ecnt"] = extentCount
        result["spsum"] = selectedPositionSum.map(values)
        return result
    }
}
